#include "MAVLinkProtocol.h"

#include <QtCore/QApplicationStatic>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QMetaType>
#include <QtCore/QSettings>
#include <QtCore/QStandardPaths>
#include <QtCore/QTimer>
#include <cstring>

#include "AppMessages.h"
#include "AppSettings.h"
#include "AuthController.h"
#include "FlightEventLogger.h"
#include "LinkManager.h"
#include "MAVLinkLib.h"
#include "LinkInterface.h"
#include "MAVLinkSigning.h"
#include "SigningController.h"
#include "MavlinkSettings.h"
#include "MultiVehicleManager.h"
#include "QGCFileHelper.h"
#include "QGCLoggingCategory.h"
#include "QmlObjectListModel.h"
#include "SettingsManager.h"
#include "Crypto/CryptoCodec.h"
#include "Crypto/CryptoController.h"
#include "Crypto/CryptoHeartbeatExt.h"
#include "Crypto/CryptoLinkLogger.h"

QGC_LOGGING_CATEGORY(MAVLinkProtocolLog, "Comms.MAVLinkProtocol")

Q_APPLICATION_STATIC(MAVLinkProtocol, _mavlinkProtocolInstance);

MAVLinkProtocol::MAVLinkProtocol(QObject* parent) : QObject(parent), _tempLogFile(new QFile(this))
{
    // 收帧统计定时落盘（2026-11-24）：10 秒一行，进飞行事件日志。
    // 摘要本身在没收到过任何数据报时返回空串 ⇒ 不连链路时不会刷屏。
    _rxStatsTimer = new QTimer(this);
    _rxStatsTimer->setInterval(10000);
    _rxStatsTimer->setTimerType(Qt::CoarseTimer);
    (void)connect(_rxStatsTimer, &QTimer::timeout, this, &MAVLinkProtocol::_logRxStats);
    _rxStatsTimer->start();

    qCDebug(MAVLinkProtocolLog) << this;
}

void MAVLinkProtocol::_logRxStats()
{
    const QString line = _rxStats.summary();
    if (!line.isEmpty()) {
        FlightEventLogger::instance()->logLinkEvent(line);
    }
}

MAVLinkProtocol::~MAVLinkProtocol()
{
    _closeLogFile();

    qCDebug(MAVLinkProtocolLog) << this;
}

MAVLinkProtocol* MAVLinkProtocol::instance()
{
    return _mavlinkProtocolInstance();
}

void MAVLinkProtocol::init()
{
    if (_initialized) {
        return;
    }

    (void)connect(MultiVehicleManager::instance(), &MultiVehicleManager::vehicleRemoved, this,
                  &MAVLinkProtocol::_vehicleCountChanged);

    _initialized = true;
}

void MAVLinkProtocol::resetMetadataForLink(LinkInterface* link)
{
    const uint8_t channel = link->mavlinkChannel();
    _totalReceiveCounter[channel] = 0;
    _totalLossCounter[channel] = 0;
    _runningLossPercent[channel] = 0.f;

    link->setDecodedFirstMavlinkPacket(false);
}

void MAVLinkProtocol::resetSequenceTracking(LinkInterface* link)
{
    // Clear per-(sysid,compid) sequence state so next packet isn't counted as a gap.
    const uint8_t channel = link->mavlinkChannel();
    _firstMessageSeen[channel].clear();
    std::memset(_lastIndex[channel], 0, sizeof(_lastIndex[channel]));
}

void MAVLinkProtocol::logSentBytes(const LinkInterface* link, const QByteArray& data)
{
    Q_UNUSED(link);

    // 收帧统计：上行数据报计数（对本问题它回答「QGC 自己这一侧还活着吗」——
    // 云端 `downlink diag` 的 qgcAge 与这里互为佐证）。
    _rxStats.noteUplinkFrame();

    if (_logSuspendError || _logSuspendReplay || !_tempLogFile->isOpen()) {
        return;
    }

    const quint64 time = static_cast<quint64>(QDateTime::currentMSecsSinceEpoch() * 1000);
    uint8_t bytes_time[sizeof(quint64)]{};
    qToBigEndian(time, bytes_time);

    QByteArray logData = data;
    QByteArray timeData = QByteArray::fromRawData(reinterpret_cast<const char*>(bytes_time), sizeof(bytes_time));
    (void)logData.prepend(timeData);
    if (_tempLogFile->write(logData) != logData.length()) {
        const QString message = QStringLiteral("MAVLink Logging failed. Could not write to file %1, logging disabled.")
                                    .arg(_tempLogFile->fileName());
        QGC::showAppMessage(message, getName());
        _stopLogging();
        _logSuspendError = true;
    }
}

void MAVLinkProtocol::receiveBytes(LinkInterface* link, const QByteArray& data)
{
    // 收帧统计（2026-11-24）：一次调用 = 一个数据报（UDPLink 每读一个 datagram 发一次
    // bytesReceived）。放在 linkPtr 判空之前——「链路已释放但字节到了」同样是链路层证据。
    // 链路配置在拆除期可能已置空，取名字要防一手。
    const SharedLinkConfigurationPtr linkConfig = link ? link->linkConfiguration() : nullptr;
    _rxStats.noteDatagram(linkConfig ? linkConfig->name() : QString(), data.size());

    const SharedLinkInterfacePtr linkPtr = LinkManager::instance()->sharedLinkInterfacePointerForLink(link);
    if (!linkPtr) {
        qCDebug(MAVLinkProtocolLog) << "receiveBytes: link gone!" << data.size() << "bytes arrived too late";
        return;
    }

    // 加密链路：先重组/解密/还原标准帧，再走常规解析。
    if (MAVLinkCrypto::CryptoController::instance()->cryptoEnabled()) {
        _receiveEncryptedBytes(link, linkPtr, data);
        return;
    }

    for (uint8_t byte : data) {
        const uint8_t mavlinkChannel = link->mavlinkChannel();
        mavlink_message_t message{};
        mavlink_status_t status{};

        const uint8_t framing = mavlink_parse_char(mavlinkChannel, byte, &message, &status);
        if (framing == MAVLINK_FRAMING_OK || framing == MAVLINK_FRAMING_BAD_SIGNATURE) {
            if (SigningController* const sigCtrl = link->signing()) {
                // Auto-detected key: reset sequence tracking so the key-install gap isn't counted as loss.
                if (sigCtrl->processFrame(framing == MAVLINK_FRAMING_OK, message)) {
                    resetSequenceTracking(link);
                }
            }
        }
        if (framing != MAVLINK_FRAMING_OK) {
            continue;
        }

        // v1/v2 share per-(sysid,compid) sequence counters; counting v1 makes every v2 appear lost. Skip v1 non-heartbeats.
        // RADIO_STATUS is exempt: SiK radios always frame it as v1, so it is processed and never triggers the v1 warning.
        const bool isV1 = (status.flags & MAVLINK_STATUS_FLAG_IN_MAVLINK1);
        if (isV1 && (message.msgid != MAVLINK_MSG_ID_HEARTBEAT) && (message.msgid != MAVLINK_MSG_ID_RADIO_STATUS)) {
            link->reportMavlinkV1Traffic();
            continue;
        }

        if (!isV1) {
            link->reportMavlinkV2Traffic();
            _updateCounters(mavlinkChannel, message);
        }
        if (!linkPtr->linkConfiguration()->isForwarding()) {
            _forward(message);
            _forwardSupport(message);
        }
        _logData(link, message);

        // 联调日志：非加密接收路径（cryptoEnabled=false）也记录收到的帧，
        // 使 QGC 侧日志包含双方信息（与 PX4 mavlink_trace 双向记录对应）。
        // 加密路径（_receiveEncryptedBytes）已在各分支记录 incoming，此处不重复。
        uint8_t logFrame[MAVLINK_MAX_PACKET_LEN];
        const int logFrameLen = mavlink_msg_to_send_buffer(logFrame, &message);
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            message.msgid, MAVLinkCrypto::fromMessage(message), false,
            reinterpret_cast<const char*>(logFrame), logFrameLen, nullptr, 0, true);

        if (!_updateStatus(link, linkPtr, mavlinkChannel, message)) {
            break;
        }
    }
}

void MAVLinkProtocol::_receiveEncryptedBytes(LinkInterface* link, const SharedLinkInterfacePtr& linkPtr,
                                             const QByteArray& data)
{
    const uint8_t channel = link->mavlinkChannel();
    QByteArray& buffer = _cryptoRxBuffer[channel];
    buffer.append(data);

    // 流式重组完整加密帧：magic(0xFD) + len + 10 字节头 + payload block + CRC。
    while (buffer.size() >= static_cast<int>(MAVLinkCrypto::kV2HeaderLen)) {
        if (static_cast<uint8_t>(buffer[0]) != 0xFD) {
            buffer.remove(0, 1); // 丢弃非 magic 字节，重新同步
            continue;
        }
        const int payloadBlockLen = static_cast<uint8_t>(buffer[1]);
        const int totalLen = static_cast<int>(MAVLinkCrypto::kV2HeaderLen) + payloadBlockLen +
                             static_cast<int>(MAVLinkCrypto::kCrcLen);
        if (buffer.size() < totalLen) {
            break; // 不完整帧，等待更多字节
        }

        const QByteArray frame = buffer.left(totalLen);
        buffer.remove(0, totalLen);

        const uint8_t* const frameData = reinterpret_cast<const uint8_t*>(frame.constData());
        const uint32_t msgid = MAVLinkCrypto::msgidFromFrame(frameData);
        // 明文待命心跳判定：msgID=0 且 payload block < 28（counter+deviceID+tag 最小块）。
        // 加密帧 header 的 msgid 也是明文，建链后的加密 HEARTBEAT（msgID=0、payload≥28）
        // 必须走解密，否则密文会被标准解析器按 HEARTBEAT 字段解析成垃圾值（绕过 GCM 认证）。
        const bool isPlaintextHeartbeat =
            (msgid == MAVLINK_MSG_ID_HEARTBEAT) &&
            (payloadBlockLen < static_cast<int>(MAVLinkCrypto::kCounterSize + MAVLinkCrypto::kDeviceIDSize +
                                               MAVLinkCrypto::kTagSize));
        if (isPlaintextHeartbeat) {
            // 明文特例：待命心跳（msgID=0）不加密、无 counter/tag（规范 §2.2）。
            // 学习 deviceID↔sysid 映射后走标准解析器，识别在线/待命。
            const MAVLinkCrypto::DeviceID deviceID = MAVLinkCrypto::deviceIDFromFrame(frameData);
            // 权限前置闸（2026-11-10 用户裁定）：报文被处理的前提是 deviceID 在本端权限范围内。
            // ‼️ 必须**先于任何状态写入**——未授权设备的帧不 learn/note/取密钥/建链/喂解析器，
            //    否则任务完成时清掉的状态会被残余帧逐帧重建。
            // ⚠️ 这里是 while 逐帧循环：用 `continue` 而不是 `return`（`return` 会丢掉同一缓冲区里
            //    本帧之后的所有帧，本帧已从 buffer 移除、不会被重新处理）。
            if (!MAVLinkCrypto::CryptoController::instance()->isDeviceAuthorized(deviceID)) {
                qCDebug(MAVLinkProtocolLog) << "unauthorized device heartbeat dropped" << deviceID;
                continue;
            }
            MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
                0, deviceID, false, reinterpret_cast<const char*>(frameData), frame.size(), nullptr, 0, true);
            MAVLinkCrypto::CryptoController::instance()->learnDeviceSystemMapping(
                deviceID, MAVLinkCrypto::systemID(deviceID));
            // 收帧时间戳（§3.6.1）：本分支覆盖「未建链」阶段。
            // ⚠️ 两处收帧点必须都记——只记心跳会让判据在接引成功那一刻起永久失效。
            MAVLinkCrypto::CryptoController::instance()->noteDeviceFrame(deviceID);
            // 上行心跳节拍：明文待命心跳是「PX4 已回到待命、链路要重建」的唯一信号。
            // 装载 bootstrap 的条件（本端是否为该机的引入方）由 CryptoController 内部判定。
            // ⚠️ 必须在下面那处自动建链之前——建链不会重置这里装填的状态（只补建空条目）。
            MAVLinkCrypto::CryptoController::instance()->noteStandbyHeartbeat(deviceID);

            // 被动取密钥时机（规范 §2.7.2 e）：收到明文待命心跳但本地无该密钥、且它在清单内 ⇒ 拉 1 个。
            //
            // ⚠️ 位置必须在下面那个建链闸**之前**：闸的两个合取项之一就是 `hasKey(deviceID)`，
            //    而整个 §2.7.2 的存在前提就是"本地起初没有密钥"——把触发放在闸后面，
            //    这一帧只会因为"没密钥"而被闸拒之门外，然后什么都不发生，永远等不到密钥。
            //    （`CryptoController.cc` 自动建链路径上那个 `else { fetchKey(...) }` 同理不可达。）
            //
            // ⚠️ 边界是「清单外的一律不拉」：清单 = 登录用户所属站点/航线名册对应的设备，
            //    由 `CryptoController::isInManifest` 单点持有口径
            //    （`_monitorListActive ? _monitorDevices : _linkedDevices`）。
            //    这里**不**再写一遍判据，避免第二套会漂移的清单定义。
            //
            // ⚠️ `!hasKey` 不是冗余：已缓存的设备再收到心跳是常态（每架在飞飞机 1 Hz），
            //    少了它就是对同一架飞机每秒一次 HTTP。
            //
            // ⚠️ 加密帧支**不设**同样的触发，这是刻意的：无密钥时 `_processEncryptedFrame`
            //    在 `keyForDevice` 那句 `if` 里就打了日志并 `return`（本文件搜 `no key for device`），
            //    根本走不到它自己的闸；
            //    而对端在收到 QGC 的加密回应之前只发明文待命心跳（规范 §3.1）
            //    ⇒ 把被动触发挂在解密失败处永远等不到。所以被动落点**只有**本分支。
            // ⚠️ 单独开一个作用域而不是复用下面那个 `crypto`：下面几行才声明同名变量，
            //    这里若再声明一次就是 shadow（本仓 `-Wshadow -Werror`，编译直接失败）；
            //    而把那句声明挪上来又是对既有行的改动——建链闸附近**一个字都不许动**。
            {
                MAVLinkCrypto::CryptoController* const crypto = MAVLinkCrypto::CryptoController::instance();
                if (!crypto->deviceKeyManager()->hasKey(deviceID) && crypto->isInManifest(deviceID)) {
                    crypto->deviceKeyManager()->fetchKeys({ deviceID });
                }
            }

            // 自动建链（C2 修正）：待命心跳声明 PX4 在线，且本地已缓存该 deviceID 的密钥 → 自动建链。
            // 否则 QGC 初始连接状态机发出的 COMMAND_LONG 等命令在 Standby 下全被 LinkInterface 丢弃，
            // PX4 永远收不到任何请求 → 初始连接死锁（航线 UI 又依赖连接完成，形成鸡生蛋）。
            // 只对「本地已注入密钥」的设备自动建链：cryptoKeySource=0 本地联调 / 已缓存密钥的设备安全可控；
            // 无密钥设备维持原语义（用户发航线时手动 beginLinkingForSystemID）。
            MAVLinkCrypto::CryptoController* const crypto = MAVLinkCrypto::CryptoController::instance();
            if (crypto->state() == MAVLinkCrypto::CryptoController::State::Standby &&
                crypto->deviceKeyManager()->hasKey(deviceID)) {
                crypto->beginLinking(deviceID);
            }

            // 联网运营模式且未登录：本机尚未从 gcs_server 取得任何 deviceID/密钥，不认任何飞机。
            // ⚠️ 上面 learnDeviceSystemMapping / noteDeviceFrame 必须**照常执行** —— 失联判据依赖它们；
            //    本判据只截断"喂标准解析器"这一步，不改动任何收帧记账。
            // ⚠️ 必须同时带 backendLoggedIn()：standaloneMode 的定义是「!loggedIn && cryptoKeySource == 0」，
            //    网络版（cryptoKeySource=1）**登录之后它仍为 false**，单写 !standaloneModeEnabled()
            //    会把"网络版登录后"一并封死。单机版两项短路为真，行为与改动前完全一致。
            // ⚠️ 只能条件化调用、**不能 return**：本函数外层是 while 逐帧循环，return 会丢掉同一
            //    缓冲区里后续所有帧（本帧已在上面从 buffer 移除，不会被重新处理）。
            // 不截断的后果（2026-09-26 实测）：凭空建出 Vehicle → InitialConnectStateMachine 启动 →
            //    其命令在 Standby 下全被 LinkInterface 丢弃 → RequestMission 重试耗尽 →
            //    弹「任务传输失败。错误：任务请求列表失败,超过了最大重试次数。」
            // 引入权闸（2026-11-10 用户复现后补）：**非引入方不拿明文待命心跳建 Vehicle**。
            // 与上面那条"未登录不认飞机"同源——都是"凭空建出 Vehicle"的截断，只是判据不同：
            //   · 未登录：本机根本没有任何授权证据；
            //   · 非引入方（已登录但该机不在本端引入名单）：PX4 此刻处于待命、链路由别人建着，
            //     本端建出 Vehicle 只会启动 InitialConnectStateMachine，自动发起
            //     任务/围栏/集结点下载 → 全部被 Standby 丢弃 → 重试耗尽 → 三连报错
            //     （2026-09-26 已实测过一次，当时只挡了"未登录"这一档）。
            // ‼️ 只截断这一支：飞行中 PX4 停发明文心跳、改发加密遥测，走 `_processEncryptedFrame`，
            //    监控员/降落站照常靠加密帧建 Vehicle、照常看遥测。待命中的 PX4 本来就不是它们
            //    该接引的对象（引入权只有起飞档）。
            // ⚠️ 上面的 learnDeviceSystemMapping / noteDeviceFrame / noteStandbyHeartbeat /
            //    取密钥**照常执行**——失联判据与让位逻辑都依赖它们，截断只针对"喂标准解析器"。
            // ⚠️ 单机模式 / 名单未推送时 `isIntroducerFor` fail-open 为 true，行为不变。
            if ((AuthController::standaloneModeEnabled() || AuthController::backendLoggedIn()) &&
                crypto->isIntroducerFor(deviceID)) {
                // 还原帧头 compid 归一化的**第二处落点**（第一处在 CryptoCodec::decryptFrame）。
                // 本分支不经 decryptFrame —— 明文待命心跳无 counter/tag（规范 §2.2），
                // 原始帧直接交给标准解析器，帧头 compid 就是 deviceID 的低字节。
                // 不归一化则低字节 != 1 的飞机在**建链前**就建不出 Vehicle（连心跳都被丢弃），
                // 详见 DeviceID.h 的 kNormalizedComponentID。
                // 不改 frame 本身：下面 learnDeviceSystemMapping / 日志记账吃的都是原始帧。
                QByteArray normalized(frame);
                normalized[6] = static_cast<char>(MAVLinkCrypto::kNormalizedComponentID);
                _feedStandardFrame(link, linkPtr, channel,
                                   reinterpret_cast<const uint8_t*>(normalized.constData()), normalized.size(),
                                   deviceID);
            }
        } else {
            _processEncryptedFrame(link, linkPtr, channel, frame);
        }
    }
}

void MAVLinkProtocol::_processEncryptedFrame(LinkInterface* link, const SharedLinkInterfacePtr& linkPtr,
                                             uint8_t channel, const QByteArray& encFrame)
{
    MAVLinkCrypto::CryptoController* const crypto = MAVLinkCrypto::CryptoController::instance();
    // 收帧统计：一条完整加密帧进入处理链（之后的每个 return 分支都记一次结果）。
    _rxStats.noteEncryptedFrame();
    const uint8_t* const encData = reinterpret_cast<const uint8_t*>(encFrame.constData());
    const int encLen = encFrame.size();

    // 帧头重组 deviceID、读 msgid（帧头 10 字节恒完整，payload 再短也可读）
    const MAVLinkCrypto::DeviceID deviceID = MAVLinkCrypto::deviceIDFromFrame(encData);
    const uint32_t msgid = MAVLinkCrypto::msgidFromFrame(encData);

    // 权限前置闸（2026-11-10 用户裁定）：报文被处理的前提是 deviceID 在本端权限范围内。
    // ‼️ 必须先于任何状态写入——下面的 learnDeviceSystemMapping / noteDeviceFrame /
    //    防重放判定 / 取密钥 / 解密全部让位于本闸。未授权帧直接丢弃，不留设备状态。
    if (!crypto->isDeviceAuthorized(deviceID)) {
        qCDebug(MAVLinkProtocolLog) << "unauthorized device frame dropped" << deviceID << "msgid" << msgid;
        _rxStats.noteOutcome(LinkRxStats::Outcome::Unauthorized);
        return;
    }

    // 长度检查（规范 §2.6 第 0 步）：payload block >= counter(8) + deviceID(4) + tag(16) = 28
    const int payloadBlockLen = MAVLinkCrypto::frameLength(encData);
    if (payloadBlockLen < static_cast<int>(MAVLinkCrypto::kCounterSize + MAVLinkCrypto::kDeviceIDSize +
                                           MAVLinkCrypto::kTagSize)) {
        // 短帧：可能是明文短消息（对端未加密）或损坏帧，打日志便于排查「在线但无遥测」。
        qCWarning(MAVLinkProtocolLog) << "short frame on crypto link, len" << payloadBlockLen
                                      << "msgid" << msgid
                                      << "deviceID" << deviceID;
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
            QStringLiteral("畸形短帧"));
        // 事件日志：下面五个丢弃分支以前只进控制台（默认不可见），
        // 「帧到了但解不开」因此完全查不到。按设备记状态迁移，恢复时也会留下一行。
        FlightEventLogger::instance()->logDeviceState(
            static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("畸形短帧"),
            QStringLiteral("msgid=%1 长度=%2").arg(msgid).arg(payloadBlockLen));
        _rxStats.noteOutcome(LinkRxStats::Outcome::MalformedFrame);
        return; // 畸形帧
    }

    // 读 counter（payload block 明文前 8 字节）
    const uint64_t counter = MAVLinkCrypto::counterFromFrame(encData);

    // 学习 deviceID ↔ systemID 映射（供上层按 vehicle->id() 触发建链）。
    // 明文帧头即可重组，无需密钥——但这**不是**一条自我授权的通道：本行只在上面
    // `isDeviceAuthorized` 放行之后执行，授权证据来自名册或已缓存的密钥（两者都由
    // HTTP 侧下发/注入），不来自报文本身。因此"未登录/名册未到⇒不处理帧"是权限边界，
    // 不存在"无密钥→无法解密→学不到映射→死锁"这个环。
    crypto->learnDeviceSystemMapping(deviceID, MAVLinkCrypto::systemID(deviceID));
    // 收帧时间戳（§3.6.1）：本分支覆盖「已建链」阶段——建链后 PX4 停发明文心跳、
    // 改发加密遥测，只记心跳分支的实现在这里会漏掉全部在飞飞机。
    // ⚠️ 放在防重放检查**之前**是有意的：重放帧、重复帧同样是"mavp2p 在转给我"的证据。
    crypto->noteDeviceFrame(deviceID);

    // 防重放「判定」（规范 §2.6 第 3 步：仅判定，不更新 lastNonce，
    // 更新须待解密 + tag 认证通过后，见下方 commitIncoming）。
    // ‼️ 判定与处置分离：非心跳的被拒帧直接丢（无需解密）；**加密心跳**被拒时可能是
    //    PX4 重启后的新会话（counter 不保证单调），必须解密后按 EXT GPS UTC 判会话边界，
    //    不能在这里就丢掉（2026-11-10 用户裁定，见解密后的分支）。
    const bool replayAcceptable = crypto->isIncomingAcceptable(deviceID, counter);
    if (!replayAcceptable && (msgid != MAVLINK_MSG_ID_HEARTBEAT)) {
        qCDebug(MAVLinkProtocolLog) << "encrypted frame replay dropped" << deviceID << counter;
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
            QStringLiteral("防重放拒绝"));
        FlightEventLogger::instance()->logDeviceState(
            static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("防重放拒绝"),
            QStringLiteral("msgid=%1 counter=%2").arg(msgid).arg(counter));
        _rxStats.noteOutcome(LinkRxStats::Outcome::ReplayRejected);
        return;
    }

    // 取密钥（规范 §2.6 第 5 步）
    MAVLinkCrypto::Key key;
    if (!crypto->deviceKeyManager()->keyForDevice(deviceID, key)) {
        qCWarning(MAVLinkProtocolLog) << "no key for device" << deviceID << ", dropping encrypted frame";
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
            QStringLiteral("无密钥"));
        FlightEventLogger::instance()->logDeviceState(
            static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("无密钥"),
            QStringLiteral("msgid=%1").arg(msgid));
        _rxStats.noteOutcome(LinkRxStats::Outcome::NoKey);
        return; // 未登记设备
    }

    // crc_extra（从帧头 msgid 查）
    const mavlink_msg_entry_t* const entry = mavlink_get_msg_entry(msgid);
    if (entry == nullptr) {
        qCWarning(MAVLinkProtocolLog) << "unknown msgid" << msgid << "for device" << deviceID << ", dropping";
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
            QStringLiteral("未知msgid"));
        FlightEventLogger::instance()->logDeviceState(
            static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("未知msgid"),
            QStringLiteral("msgid=%1").arg(msgid));
        _rxStats.noteOutcome(LinkRxStats::Outcome::UnknownMessage);
        return; // 未知 msgid，无法验证 CRC
    }
    const uint8_t crcExtra = entry->crc_extra;

    // 解密 + 密钥绑定 + 还原标准帧（规范 §2.6 第 6-8 步）
    uint8_t plainFrame[MAVLINK_MAX_PACKET_LEN];
    MAVLinkCrypto::DeviceID boundDeviceID;
    uint64_t boundCounter;
    int plainLen = 0;
    if (!MAVLinkCrypto::decryptFrame(encData, encLen, crcExtra, key, &boundDeviceID, &boundCounter, plainFrame,
                                     &plainLen)) {
        qCWarning(MAVLinkProtocolLog) << "decryptFrame failed for device" << deviceID << "msgid" << msgid;
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
            QStringLiteral("解密失败"));
        FlightEventLogger::instance()->logDeviceState(
            static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("解密失败"),
            QStringLiteral("msgid=%1").arg(msgid));
        _rxStats.noteOutcome(LinkRxStats::Outcome::DecryptFailed);
        return; // 解密失败 / tag 校验失败 / 密钥绑定失败
    }

    if (!replayAcceptable) {
        // 加密心跳被水位拦下 ⇒ 可能是 PX4 重启后的新会话（counter 从新的随机起点出发，
        // 不保证高于旧会话水位）。会话边界判据（2026-11-10 用户裁定）：
        //   ① 帧已通过 GCM 认证（能走到这里即满足——明文 counter 伪造不出 tag）；
        //   ② 解出的 EXT 带 GPS UTC（60825.0 段，len ≥ 63）且非 0；
        //   ③ 该 UTC 与本地时间相差 ≤ 5 s。
        // 三条同时成立 ⇒ 这是一条「此刻活着的 PX4 发出的新会话帧」：接受本帧，水位随之压到
        // 本帧 counter（见下方为何不调 `resetReplay`）。
        // 缺任何一条 ⇒ 仍按重放丢弃，且**不** commit（否则旧帧会把水位推得更高）。
        // 为什么旧会话的帧骗不过它：旧心跳带的是旧时间戳，超过 5 s 即被拒；
        // 为什么伪造者骗不过它：没有密钥就过不了 GCM，而有密钥本来就等同 PX4。
        MAVLinkCrypto::HeartbeatExt ext;
        constexpr qint64 kSessionBoundaryUtcToleranceMs = 5000;
        bool gpsUtcFresh = MAVLinkCrypto::parseHeartbeatExtFromFrame(msgid, plainFrame, plainLen, &ext);
        gpsUtcFresh = gpsUtcFresh && ext.hasGpsUtc && (ext.gpsUtcUs != 0);
        if (gpsUtcFresh) {
            const qint64 gpsUtcMs = static_cast<qint64>(ext.gpsUtcUs / 1000ull);
            gpsUtcFresh = qAbs(gpsUtcMs - QDateTime::currentMSecsSinceEpoch()) <= kSessionBoundaryUtcToleranceMs;
        }
        if (!gpsUtcFresh) {
            qCDebug(MAVLinkProtocolLog) << "encrypted heartbeat rejected by replay watermark (GPS UTC not fresh)"
                                        << deviceID << counter;
            MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
                msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
                QStringLiteral("防重放拒绝"));
            FlightEventLogger::instance()->logDeviceState(
                static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("防重放拒绝"),
                QStringLiteral("msgid=%1 counter=%2（心跳，无可用的新鲜 GPS UTC）").arg(msgid).arg(counter));
            _rxStats.noteOutcome(LinkRxStats::Outcome::ReplayRejected);
            return;
        }
        // ‼️ 这里**不**调 `resetReplay`：下面的 `commitIncoming` 已经把下行水位压到本帧
        //    counter（`ReplayGuard::commit` 是无条件 insert，不要求 counter 更大），
        //    这就是「清除本机水位」的效果；后续新会话帧（counter 更大）自然放行。
        //    而 `resetReplay` 会连**上行**水位一起清，此刻密钥并没有更换（重启前后同一 key），
        //    上行 counter 若从新会话的小值重新起算，就会与旧会话用过的 counter 重合
        //    ⇒ GCM nonce 复用。会话边界只该动下行。
        qCWarning(MAVLinkProtocolLog) << "replay watermark lowered: new-session encrypted heartbeat with fresh GPS UTC,"
                                      << "device" << deviceID << "counter" << counter << "utcUs" << ext.gpsUtcUs;
        FlightEventLogger::instance()->logLinkEvent(
            tr("会话边界：新会话加密心跳（UTC 新鲜），本机下行防重放水位已对齐本帧"));
    }

    // 防重放「提交」（规范 §2.6 第 9 步）：认证通过后才更新 lastNonce，
    // 防止未认证的伪造帧（明文 counter 可伪造）污染重放窗口。
    crypto->commitIncoming(deviceID, counter);

    // 解密认证通过 ⇒ 记「正常」。只在状态变化时落一行（上一行可能是「无密钥」「解密失败」），
    // 所以 2 Hz 遥测不会刷屏；而「什么时候恢复的」正是排查「过几分钟又好了」时要看的。
    FlightEventLogger::instance()->logDeviceState(
        static_cast<quint32>(deviceID), QStringLiteral("解密"), QStringLiteral("正常"),
        QStringLiteral("msgid=%1").arg(msgid));

    // 上行心跳节拍：首条「认证通过的加密下行心跳」= 加密链路真的双向通了。
    // ‼️ 必须放在下面自动建链**之前**：非引入方（降落站/监控员）靠这条记录证明「链路是
    //    别人建好的」才获准 beginLinking（引入权闸的通行证，见 `CryptoController::beginLinking`）。
    // 空 payload 退化帧不承载心跳信息，不计（判据与下面的退化帧分支同形，先在此处跳过）。
    _rxStats.noteOutcome(LinkRxStats::Outcome::DecryptOk);
    if (msgid == MAVLINK_MSG_ID_HEARTBEAT && plainFrame[1] != 0) {
        crypto->noteDownlinkHeartbeat(deviceID);
        // 与状态栏红绿灯同源的那条心跳：摘要里的「下行心跳距今」就是它的年龄。
        _rxStats.noteDownlinkHeartbeat();
    }

    // 自动建链（加密心跳也触发，不依赖明文待命心跳）：
    // 若 PX4 已建链（发加密心跳）而未发明文待命心跳，QGC 的明文分支自动建链
    // 不会触发 → QGC 保持 Standby、不发加密帧 → 命令/参数请求无法发出 → 初始连接死锁。
    // 收到解密认证通过的加密帧且本地有该设备密钥时，直接建链。
    if (crypto->state() == MAVLinkCrypto::CryptoController::State::Standby &&
        crypto->deviceKeyManager()->hasKey(deviceID)) {
        crypto->beginLinking(deviceID);
    }

    // 空 payload 退化帧（规范 §2.3 超限退化）→ 丢弃消息（帧本身已通过认证）
    if (plainFrame[1] == 0) {
        qCDebug(MAVLinkProtocolLog) << "dropped empty-payload degraded frame for device" << deviceID << "msgid" << msgid;
        MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
            msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, true);
        return;
    }

    // 解密成功：记录收到（明文内容=解密后的可读字段）+ 还原的标准帧喂给标准解析器。
    MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
        msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen,
        reinterpret_cast<const char*>(plainFrame), plainLen, true);

    // 先喂标准帧（加密心跳内嵌的标准 HEARTBEAT：Vehicle 学 defaultComponentId + 更新模式/武装），
    // 再注入 EXT 遥测（协议 60822.0）：PX4 精简 GCS 链路独立遥测后，加密心跳是遥测唯一来源，
    // 明文 HEARTBEAT payload > 9 → 解析 EXT(37B) 构造标准遥测消息，替代原独立遥测流。
    _feedStandardFrame(link, linkPtr, channel, plainFrame, plainLen, deviceID);
    // payload > 9 说明含 EXT。解析失败（PX4 版本漂移 / EXT 长度变更）会丢全部遥测——
    // 必须告警 + 日志，避免"在线但无遥测"静默（遥测唯一来源失效）。
    if (msgid == MAVLINK_MSG_ID_HEARTBEAT && plainFrame[1] > 9) {
        MAVLinkCrypto::HeartbeatExt ext;
        if (MAVLinkCrypto::parseHeartbeatExtFromFrame(msgid, plainFrame, plainLen, &ext)) {
            _injectHeartbeatExt(link, linkPtr, channel, plainFrame, ext, deviceID);
        } else {
            qCWarning(MAVLinkProtocolLog) << "encrypted heartbeat EXT parse failed: device" << deviceID
                                          << "payloadLen" << static_cast<int>(plainFrame[1]);
            MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
                msgid, deviceID, true, reinterpret_cast<const char*>(encData), encLen, nullptr, 0, false,
                QStringLiteral("EXT解析失败"));
            // EXT 是加密链路下遥测的唯一来源：解析失败等于「在线但无遥测」，必须留痕。
            FlightEventLogger::instance()->logDeviceState(
                static_cast<quint32>(deviceID), QStringLiteral("EXT解析"), QStringLiteral("失败"),
                QStringLiteral("payloadLen=%1").arg(static_cast<int>(plainFrame[1])));
        }
    }
}

void MAVLinkProtocol::_feedStandardFrame(LinkInterface* link, const SharedLinkInterfacePtr& linkPtr, uint8_t channel,
                                         const uint8_t* bytes, int len, MAVLinkCrypto::DeviceID deviceID)
{
    for (int i = 0; i < len; ++i) {
        mavlink_message_t message{};
        mavlink_status_t status{};
        const uint8_t framing = mavlink_parse_char(channel, bytes[i], &message, &status);
        if (framing != MAVLINK_FRAMING_OK) {
            // 这里是**逐字节**喂解析器：一帧 121 字节里有 120 个字节返回 INCOMPLETE，
            // 那是正常中间状态，不是失败。只把 CRC/签名不符算作解析失败——否则计数
            // 恒等于字节数，2026-11-24 首轮实测就是每窗口 5000+ 的假告警。
            if (framing == MAVLINK_FRAMING_BAD_CRC || framing == MAVLINK_FRAMING_BAD_SIGNATURE) {
                _rxStats.noteParseError();
            }
            continue;
        }

        const bool isV1 = (status.flags & MAVLINK_STATUS_FLAG_IN_MAVLINK1);
        if (isV1 && (message.msgid != MAVLINK_MSG_ID_HEARTBEAT) && (message.msgid != MAVLINK_MSG_ID_RADIO_STATUS)) {
            link->reportMavlinkV1Traffic();
            continue;
        }

        if (!isV1) {
            link->reportMavlinkV2Traffic();
            _updateCounters(channel, message);
        }
        if (!linkPtr->linkConfiguration()->isForwarding()) {
            _forward(message);
            _forwardSupport(message);
        }
        _logData(link, message, deviceID);

        if (!_updateStatus(link, linkPtr, channel, message, deviceID)) {
            return;
        }
    }
}

void MAVLinkProtocol::_injectHeartbeatExt(LinkInterface* link, const SharedLinkInterfacePtr& linkPtr, uint8_t channel,
                                          const uint8_t* plainFrame, const MAVLinkCrypto::HeartbeatExt& ext,
                                          MAVLinkCrypto::DeviceID deviceID)
{
    Q_UNUSED(linkPtr)
    Q_UNUSED(channel)

    // 位置有效性留痕：EXT 的 lat/lon/alt 为哨兵时**不注入** GLOBAL_POSITION_INT
    // （门控在 CryptoHeartbeatExt.cc:118）⇒ Vehicle 建出来了、坐标却是空的 ⇒
    // `visible: _pos !== null` 判假 ⇒ 地图上一个 marker 都不画。
    // 这是「启动后看不到飞机、一会儿又自己好了」最常见且完全不可见的成因，故按状态变化记。
    {
        const bool positionValid = ext.hasPosition() && ext.hasAltitude();
        const QString detail =
            positionValid
                ? QStringLiteral("纬度=%1 经度=%2 高度=%3m")
                      .arg(QString::number(ext.lat / 10000000.0, 'f', 7))
                      .arg(QString::number(ext.lon / 10000000.0, 'f', 7))
                      .arg(QString::number(ext.alt / 1000.0, 'f', 1))
                : QStringLiteral("lat/lon/alt 为哨兵 ⇒ 未注入 GLOBAL_POSITION_INT ⇒ 地图不画该机");
        FlightEventLogger::instance()->logDeviceState(
            static_cast<quint32>(deviceID), QStringLiteral("EXT位置"),
            positionValid ? QStringLiteral("有效") : QStringLiteral("无效"), detail);
    }

    // 打包逻辑（门控/哨兵/字段映射）提取在 CryptoHeartbeatExt::buildHeartbeatExtTelemetry（可单测）。
    // 此处只遍历 emit，经 telemetryInjected 走 Vehicle 消费（绕过 seq/丢包统计，避免合成消息污染 _messagesLost）。
    const QList<mavlink_message_t> msgs = MAVLinkCrypto::buildHeartbeatExtTelemetry(plainFrame, ext);
    for (const mavlink_message_t& msg : msgs) {
        emit telemetryInjected(link, msg, deviceID);
    }
}

void MAVLinkProtocol::_updateCounters(uint8_t mavlinkChannel, const mavlink_message_t& message)
{
    _totalReceiveCounter[mavlinkChannel]++;

    uint8_t& lastSeq = _lastIndex[mavlinkChannel][message.sysid][message.compid];

    const QPair<uint8_t, uint8_t> key(message.sysid, message.compid);
    uint8_t expectedSeq;
    if (!_firstMessageSeen[mavlinkChannel].contains(key)) {
        _firstMessageSeen[mavlinkChannel].insert(key);
        expectedSeq = message.seq;
    } else if (message.seq == lastSeq) {
        // v1/v2 of the same message share sequence numbers — duplicate seq isn't loss.
        return;
    } else {
        expectedSeq = lastSeq + 1;
    }

    uint64_t lostMessages;
    if (message.seq >= expectedSeq) {
        lostMessages = message.seq - expectedSeq;
    } else {
        lostMessages = static_cast<uint64_t>(message.seq) + 256ULL - expectedSeq;
    }
    _totalLossCounter[mavlinkChannel] += lostMessages;

    lastSeq = message.seq;

    const uint64_t totalSent = _totalReceiveCounter[mavlinkChannel] + _totalLossCounter[mavlinkChannel];
    const float currentLossPercent = (static_cast<double>(_totalLossCounter[mavlinkChannel]) / totalSent) * 100.0f;
    _runningLossPercent[mavlinkChannel] = (currentLossPercent + _runningLossPercent[mavlinkChannel]) * 0.5f;
}

void MAVLinkProtocol::_forward(const mavlink_message_t& message)
{
    if (message.msgid == MAVLINK_MSG_ID_SETUP_SIGNING) {
        return;
    }

    if (!SettingsManager::instance()->mavlinkSettings()->forwardMavlink()->rawValue().toBool()) {
        return;
    }

    SharedLinkInterfacePtr forwardingLink = LinkManager::instance()->mavlinkForwardingLink();
    if (!forwardingLink) {
        return;
    }

    // Strip signature on forward: foreign key would BAD_SIGNATURE on downstream signing-aware parsers.
    const QByteArray bytes = MAVLinkSigning::serializeUnsignedCopy(message);
    (void)forwardingLink->writeBytesThreadSafe(bytes.constData(), bytes.size());
}

void MAVLinkProtocol::_forwardSupport(const mavlink_message_t& message)
{
    if (message.msgid == MAVLINK_MSG_ID_SETUP_SIGNING) {
        return;
    }

    if (!LinkManager::instance()->mavlinkSupportForwardingEnabled()) {
        return;
    }

    SharedLinkInterfacePtr forwardingSupportLink = LinkManager::instance()->mavlinkForwardingSupportLink();
    if (!forwardingSupportLink) {
        return;
    }

    const QByteArray bytes = MAVLinkSigning::serializeUnsignedCopy(message);
    (void)forwardingSupportLink->writeBytesThreadSafe(bytes.constData(), bytes.size());
}

void MAVLinkProtocol::_logData(LinkInterface* link, const mavlink_message_t& message,
                               MAVLinkCrypto::DeviceID deviceID)
{
    // 飞行事件日志：**刻意放在下面那个 _tempLogFile 闸之外**。原始帧日志会因为一次写盘失败
    // 被 _logSuspendError 永久停掉，而那一时刻恰恰是最需要事件日志的时候。
    // SETUP_SIGNING 携带密钥材料（MAVLink spec §Logging 要求剔除），进任何日志都不行。
    if (message.msgid != MAVLINK_MSG_ID_SETUP_SIGNING) {
        // 带上 deviceID：多机时「这帧是哪架发的」是排障的第一判据，
        // 而 _logData 是已知 deviceID 的唯一收帧点。
        FlightEventLogger::instance()->logFrame(FlightEventLogger::Direction::FromVehicle, message,
                                                static_cast<quint32>(deviceID));
    }

    if (!_logSuspendError && !_logSuspendReplay && _tempLogFile->isOpen()) {
        // MAVLink spec §Logging: omit SETUP_SIGNING (contains secret key)
        if (message.msgid != MAVLINK_MSG_ID_SETUP_SIGNING) {
            // MAVLink spec §Logging: strip signature block from logged packets.
            const QByteArray msgBytes = MAVLinkSigning::serializeUnsignedCopy(message);
            const quint64 timestamp = static_cast<quint64>(QDateTime::currentMSecsSinceEpoch() * 1000);
            QByteArray log_data;
            log_data.resize(static_cast<qsizetype>(sizeof(timestamp)) + msgBytes.size());
            qToBigEndian(timestamp, reinterpret_cast<uint8_t*>(log_data.data()));
            std::memcpy(log_data.data() + sizeof(timestamp), msgBytes.constData(), msgBytes.size());
            if (_tempLogFile->write(log_data) != log_data.size()) {
                const QString logErrorMessage =
                    QStringLiteral("MAVLink Logging failed. Could not write to file %1, logging disabled.")
                        .arg(_tempLogFile->fileName());
                QGC::showAppMessage(logErrorMessage, getName());
                _stopLogging();
                _logSuspendError = true;
            }
        }

        if ((message.msgid == MAVLINK_MSG_ID_HEARTBEAT) && !_vehicleWasArmed) {
            if (mavlink_msg_heartbeat_get_base_mode(&message) & MAV_MODE_FLAG_DECODE_POSITION_SAFETY) {
                _vehicleWasArmed = true;
            }
        }
    }

    switch (message.msgid) {
        case MAVLINK_MSG_ID_HEARTBEAT: {
            _startLogging();
            mavlink_heartbeat_t heartbeat{};
            mavlink_msg_heartbeat_decode(&message, &heartbeat);
            emit vehicleHeartbeatInfo(link, message.sysid, message.compid, heartbeat.autopilot, heartbeat.type,
                                      deviceID);
            break;
        }
        case MAVLINK_MSG_ID_HIGH_LATENCY: {
            _startLogging();
            mavlink_high_latency_t highLatency{};
            mavlink_msg_high_latency_decode(&message, &highLatency);
            // HIGH_LATENCY does not provide autopilot or type information, generic is our safest bet
            emit vehicleHeartbeatInfo(link, message.sysid, message.compid, MAV_AUTOPILOT_GENERIC, MAV_TYPE_GENERIC,
                                      deviceID);
            break;
        }
        case MAVLINK_MSG_ID_HIGH_LATENCY2: {
            _startLogging();
            mavlink_high_latency2_t highLatency2{};
            mavlink_msg_high_latency2_decode(&message, &highLatency2);
            emit vehicleHeartbeatInfo(link, message.sysid, message.compid, highLatency2.autopilot, highLatency2.type,
                                      deviceID);
            break;
        }
        default:
            break;
    }
}

bool MAVLinkProtocol::_updateStatus(LinkInterface* link, const SharedLinkInterfacePtr linkPtr, uint8_t mavlinkChannel,
                                    const mavlink_message_t& message, MAVLinkCrypto::DeviceID deviceID)
{
    if ((_totalReceiveCounter[mavlinkChannel] % 31) == 0) {
        const uint64_t totalSent = _totalReceiveCounter[mavlinkChannel] + _totalLossCounter[mavlinkChannel];
        emit mavlinkMessageStatus(message.sysid, totalSent, _totalReceiveCounter[mavlinkChannel],
                                  _totalLossCounter[mavlinkChannel], _runningLossPercent[mavlinkChannel]);
    }

    emit messageReceived(link, message, deviceID);

    if (linkPtr.use_count() == 1) {
        return false;
    }

    return true;
}

bool MAVLinkProtocol::_closeLogFile()
{
    if (!_tempLogFile->isOpen()) {
        return false;
    }

    if (_tempLogFile->size() == 0) {
        (void)_tempLogFile->remove();
        return false;
    }

    (void)_tempLogFile->flush();
    _tempLogFile->close();
    return true;
}

void MAVLinkProtocol::_startLogging()
{
    if (QGC::runningUnitTests()) {
        return;
    }

    AppSettings* const appSettings = SettingsManager::instance()->appSettings();
    if (appSettings->disableAllPersistence()->rawValue().toBool()) {
        return;
    }

#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    if (!SettingsManager::instance()->mavlinkSettings()->telemetrySave()->rawValue().toBool()) {
        return;
    }
#endif

    if (_tempLogFile->isOpen()) {
        return;
    }

    if (_logSuspendReplay) {
        return;
    }

    // Generate unique temp file path for this logging session
    const QString logPath =
        QGCFileHelper::uniqueTempPath(QStringLiteral("%1.%2").arg(_tempLogFileTemplate, _logFileExtension));
    if (logPath.isEmpty()) {
        qCWarning(MAVLinkProtocolLog) << "Failed to generate temp log path";
        _logSuspendError = true;
        return;
    }

    _tempLogFile->setFileName(logPath);
    if (!_tempLogFile->open(QIODevice::WriteOnly)) {
        const QString message = QStringLiteral(
                                    "Opening Flight Data file for writing failed. "
                                    "Unable to write to %1. Please choose a different file location.")
                                    .arg(_tempLogFile->fileName());
        QGC::showAppMessage(message, getName());
        _closeLogFile();
        _logSuspendError = true;
        return;
    }

    qCDebug(MAVLinkProtocolLog) << "Temp log" << _tempLogFile->fileName();
    (void)_checkTelemetrySavePath();

    _logSuspendError = false;
}

void MAVLinkProtocol::_stopLogging()
{
    if (_tempLogFile->isOpen() && _closeLogFile()) {
        auto appSettings = SettingsManager::instance()->appSettings();
        auto mavlinkSettings = SettingsManager::instance()->mavlinkSettings();
        if ((_vehicleWasArmed || mavlinkSettings->telemetrySaveNotArmed()->rawValue().toBool()) &&
            mavlinkSettings->telemetrySave()->rawValue().toBool() &&
            !appSettings->disableAllPersistence()->rawValue().toBool()) {
            _saveTelemetryLog(_tempLogFile->fileName());
        } else {
            (void)QFile::remove(_tempLogFile->fileName());
        }
    }

    _vehicleWasArmed = false;
}

void MAVLinkProtocol::checkForLostLogFiles()
{
    static const QDir tempDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    static const QString filter(QStringLiteral("*.%1").arg(_logFileExtension));
    static const QStringList filterList(filter);

    const QFileInfoList fileInfoList = tempDir.entryInfoList(filterList, QDir::Files);
    qCDebug(MAVLinkProtocolLog) << "Orphaned log file count" << fileInfoList.count();

    for (const QFileInfo& fileInfo : fileInfoList) {
        qCDebug(MAVLinkProtocolLog) << "Orphaned log file" << fileInfo.filePath();
        if (fileInfo.size() == 0) {
            (void)QFile::remove(fileInfo.filePath());
            continue;
        }
        _saveTelemetryLog(fileInfo.filePath());
    }
}

void MAVLinkProtocol::deleteTempLogFiles()
{
    static const QDir tempDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
    static const QString filter(QStringLiteral("*.%1").arg(_logFileExtension));

    const QFileInfoList fileInfoList = tempDir.entryInfoList(QStringList(filter), QDir::Files);
    qCDebug(MAVLinkProtocolLog) << "Temp log file count" << fileInfoList.count();

    for (const QFileInfo& fileInfo : fileInfoList) {
        qCDebug(MAVLinkProtocolLog) << "Temp log file" << fileInfo.filePath();
        (void)QFile::remove(fileInfo.filePath());
    }
}

void MAVLinkProtocol::_saveTelemetryLog(const QString& tempLogfile)
{
    if (_checkTelemetrySavePath()) {
        const QString saveDirPath = SettingsManager::instance()->appSettings()->telemetrySavePath();
        const QDir saveDir(saveDirPath);

        const QString nameFormat("%1%2.%3");
        const QString dtFormat("yyyy-MM-dd hh-mm-ss");

        int tryIndex = 1;
        QString saveFileName = nameFormat.arg(QDateTime::currentDateTime().toString(dtFormat), QString(),
                                              AppSettings::telemetryFileExtension);
        while (saveDir.exists(saveFileName)) {
            saveFileName = nameFormat.arg(QDateTime::currentDateTime().toString(dtFormat),
                                          QStringLiteral(".%1").arg(tryIndex++), AppSettings::telemetryFileExtension);
        }

        const QString saveFilePath = saveDir.absoluteFilePath(saveFileName);

        QFile in(tempLogfile);
        if (!in.open(QIODevice::ReadOnly)) {
            const QString error =
                tr("Unable to save telemetry log. Error opening source '%1': '%2'.").arg(tempLogfile, in.errorString());
            QGC::showAppMessage(error);
            (void)QFile::remove(tempLogfile);
            return;
        }

        QSaveFile out(saveFilePath);
        out.setDirectWriteFallback(true);  // allows non-atomic fallback where rename isn’t possible

        if (!out.open(QIODevice::WriteOnly)) {
            const QString error = tr("Unable to save telemetry log. Error opening destination '%1': '%2'.")
                                      .arg(saveFilePath, out.errorString());
            QGC::showAppMessage(error);
            (void)QFile::remove(tempLogfile);
            return;
        }

        // Stream copy to avoid large allocations.
        QByteArray buffer;
        constexpr int bufferSize = 256 * 1024;  // 256 KiB
        buffer.resize(bufferSize);
        while (true) {
            const qint64 n = in.read(buffer.data(), buffer.size());
            if (n == 0) {
                break;
            }
            if (n < 0) {
                const QString error = tr("Unable to save telemetry log. Error reading source '%1': '%2'.")
                                          .arg(tempLogfile, in.errorString());
                QGC::showAppMessage(error);
                out.cancelWriting();
                (void)QFile::remove(tempLogfile);
                return;
            }
            if (out.write(buffer.constData(), n) != n) {
                const QString error = tr("Unable to save telemetry log. Error writing destination '%1': '%2'.")
                                          .arg(saveFilePath, out.errorString());
                QGC::showAppMessage(error);
                out.cancelWriting();
                (void)QFile::remove(tempLogfile);
                return;
            }
        }

        if (!out.commit()) {
            const QString error =
                tr("Unable to finalize telemetry log '%1': '%2'.").arg(saveFilePath, out.errorString());
            QGC::showAppMessage(error);
            (void)QFile::remove(tempLogfile);
            return;
        }

        constexpr QFileDevice::Permissions perms =
            QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther;
        (void)out.setPermissions(perms);
    }

    (void)QFile::remove(tempLogfile);
}

bool MAVLinkProtocol::_checkTelemetrySavePath()
{
    const QString saveDirPath = SettingsManager::instance()->appSettings()->telemetrySavePath();
    if (saveDirPath.isEmpty()) {
        const QString error = tr("Unable to save telemetry log. Application save directory is not set.");
        QGC::showAppMessage(error);
        return false;
    }

    const QDir saveDir(saveDirPath);
    if (!saveDir.exists()) {
        const QString error =
            tr("Unable to save telemetry log. Telemetry save directory \"%1\" does not exist.").arg(saveDirPath);
        QGC::showAppMessage(error);
        return false;
    }

    return true;
}

void MAVLinkProtocol::_vehicleCountChanged()
{
    if (MultiVehicleManager::instance()->vehicles()->count() == 0) {
        _stopLogging();
    }
}

int MAVLinkProtocol::getSystemId() const
{
    return SettingsManager::instance()->mavlinkSettings()->gcsMavlinkSystemID()->rawValue().toInt();
}
