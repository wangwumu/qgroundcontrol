#include "CryptoTest.h"

#include "Crypto/CryptoCodec.h"
#include "Crypto/CryptoController.h"
#include "Crypto/CryptoHeartbeatExt.h"
#include "Crypto/CryptoLinkLogger.h"
#include "Crypto/DeviceID.h"
#include "Crypto/DeviceKeyManager.h"
#include "Crypto/MAVLinkCrypto.h"
#include "Crypto/ReplayGuard.h"
#include "MAVLinkLib.h"
#include "Extensions/VTOLSafetyMessages.h"
#include "development/mavlink_msg_gnss_integrity.h"
#include "SettingsManager.h"
#include "MavlinkSettings.h"

#include <checksum.h>   // crc_init/crc_accumulate*：测试侧自算帧尾 CRC（见 frameCrc）

#include <QDateTime>
#include <QtTest/QtTest>

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryFile>
#include <QVariantList>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <cstring>

namespace {

using namespace MAVLinkCrypto;

/// 固定测试密钥（32 字节递增模式）。
Key testKey()
{
    Key key{};
    for (size_t i = 0; i < key.size(); ++i) {
        key[i] = static_cast<uint8_t>(i);
    }
    return key;
}

/// 构造一个标准 MAVLink HEARTBEAT 帧字节（含 CRC）。
QByteArray makeHeartbeatFrame(uint8_t sysid, uint8_t compid)
{
    mavlink_message_t msg{};
    (void) mavlink_msg_heartbeat_pack(sysid, compid, &msg, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_GENERIC, 0, 0, 0);

    uint8_t buffer[MAVLINK_MAX_PACKET_LEN];
    const int len = mavlink_msg_to_send_buffer(buffer, &msg);
    return QByteArray(reinterpret_cast<const char*>(buffer), len);
}

/// HEARTBEAT 消息的真实 CRC_EXTRA。
uint8_t heartbeatCrcExtra()
{
    const mavlink_msg_entry_t* const entry = mavlink_get_msg_entry(MAVLINK_MSG_ID_HEARTBEAT);
    return entry ? entry->crc_extra : 0;
}

/// 按 MAVLink v2 规则重算整帧 CRC：crc(帧头第 1..kV2HeaderLen-1 字节) → crc(payload) → crc(crc_extra)。
/// 首字节（magic 0xFD）与帧尾 2 字节 CRC 本身不参与计算。
///
/// 用途：独立地算出「这一帧的 CRC 应该是多少」，用来验证 decryptFrame 还原出的帧
/// **与自身内容自洽** —— 归一化改了 compid，CRC 必须跟着重算，照抄原文的 CRC 会被标准解析器拒收。
uint16_t frameCrc(const QByteArray& frame, uint8_t crcExtra)
{
    const int payloadLen = static_cast<uint8_t>(frame.at(1));
    Q_ASSERT(frame.size() == static_cast<int>(kV2HeaderLen + kCrcLen) + payloadLen);

    uint16_t crc = 0;
    crc_init(&crc);
    for (int i = 1; i < static_cast<int>(kV2HeaderLen); ++i) {
        crc_accumulate(static_cast<uint8_t>(frame.at(i)), &crc);
    }
    crc_accumulate_buffer(&crc, frame.constData() + kV2HeaderLen, static_cast<uint16_t>(payloadLen));
    crc_accumulate(crcExtra, &crc);
    return crc;
}

/// 构造一个 incompat_flags 字节为指定值的合法 HEARTBEAT 帧（重算 CRC）。
/// 用于验证 parser 对 deviceID 高字节复用 incompat_flags（bit1~7）的放行（规范 §1.4/§1.5）。
QByteArray makeFrameWithIncompat(uint8_t incompat)
{
    mavlink_message_t msg{};
    (void) mavlink_msg_heartbeat_pack(0x0C, 0x0D, &msg, MAV_TYPE_QUADROTOR, MAV_AUTOPILOT_GENERIC, 0, 0, 0);

    uint8_t buf[MAVLINK_MAX_PACKET_LEN];
    int pos = 0;
    buf[pos++] = 0xFD;
    buf[pos++] = msg.len;
    buf[pos++] = incompat;
    buf[pos++] = msg.compat_flags;
    buf[pos++] = msg.seq;
    buf[pos++] = msg.sysid;
    buf[pos++] = msg.compid;
    buf[pos++] = static_cast<uint8_t>(msg.msgid & 0xFFu);
    buf[pos++] = static_cast<uint8_t>((msg.msgid >> 8) & 0xFFu);
    buf[pos++] = static_cast<uint8_t>((msg.msgid >> 16) & 0xFFu);

    // CRC 覆盖 len..msgid + payload + crc_extra（与 mavlink_finalize_message_buffer 一致）
    uint16_t checksum;
    crc_init(&checksum);
    for (int i = 1; i < pos; ++i) {
        crc_accumulate(buf[i], &checksum);
    }
    for (int i = 0; i < msg.len; ++i) {
        crc_accumulate(static_cast<uint8_t>(_MAV_PAYLOAD(&msg)[i]), &checksum);
    }
    crc_accumulate(heartbeatCrcExtra(), &checksum);

    for (int i = 0; i < msg.len; ++i) {
        buf[pos++] = static_cast<uint8_t>(_MAV_PAYLOAD(&msg)[i]);
    }
    buf[pos++] = static_cast<uint8_t>(checksum & 0xFFu);
    buf[pos++] = static_cast<uint8_t>(checksum >> 8);

    return QByteArray(reinterpret_cast<const char*>(buf), pos);
}

/// 用本地 parser 状态逐字节解析一帧（自包含，不读写全局通道状态）。
/// 返回最后一字节的 framing；解析过程中填充 message 与 outStatus。
uint8_t parseFrame(const QByteArray& frame, mavlink_message_t& message, mavlink_status_t& outStatus)
{
    mavlink_message_t rxmsg{};
    mavlink_status_t status{};
    uint8_t framing = MAVLINK_FRAMING_INCOMPLETE;
    for (int i = 0; i < frame.size(); ++i) {
        framing = mavlink_frame_char_buffer(&rxmsg, &status, static_cast<uint8_t>(frame.at(i)),
                                            &message, &outStatus);
    }
    return framing;
}

/// 构造 EXT 84B（小端序，协议 61013.0 §4）。前 37B = 60822.0 基段，37–54 = 60824.0 段，
/// 55–83 = 60825.0 段（gps_utc/健康位/负载/GNSS/振动/保留区）。
/// 新字段参数默认值 = 「本段存在但值未知/健康」，供只用基段的用例复用；
/// 模拟旧协议帧请显式 `left(55)` / `left(37)` 截断。
QByteArray makeExtBytes(int32_t lat, int32_t lon, int32_t alt, int16_t vx, int16_t vy, int16_t vz,
                        uint8_t fix, uint8_t sat, uint16_t volt, int8_t rem, uint8_t nav, uint8_t arm,
                        uint32_t bootMs = 0, int32_t relAlt = HeartbeatExt::kInvalidInt32,
                        int16_t airspeed = HeartbeatExt::kInvalidInt16, uint8_t airsrc = HeartbeatExt::kAirspeedSourceDisabled,
                        uint8_t vtol = 0, uint8_t land = 0,
                        int16_t curr = HeartbeatExt::kInvalidInt16, int16_t temp = HeartbeatExt::kInvalidInt16,
                        uint8_t fail = 0,
                        uint64_t gpsUtcUs = 0, uint32_t health = 0x7FFFFFFFu, uint8_t load = 255,
                        uint8_t gnssErrors = 0, uint8_t gnssStates = 0,
                        uint8_t vibXy = 0, uint8_t vibZFlags = 0, uint8_t resv0 = 0, uint8_t resv1 = 0)
{
    QByteArray b(HeartbeatExt::kExtSize, 0);
    const auto putI32 = [&b](int off, int32_t v) {
        b[off] = static_cast<char>(v & 0xFF);
        b[off + 1] = static_cast<char>((v >> 8) & 0xFF);
        b[off + 2] = static_cast<char>((v >> 16) & 0xFF);
        b[off + 3] = static_cast<char>((v >> 24) & 0xFF);
    };
    const auto putU32 = [&b](int off, uint32_t v) {
        b[off] = static_cast<char>(v & 0xFF);
        b[off + 1] = static_cast<char>((v >> 8) & 0xFF);
        b[off + 2] = static_cast<char>((v >> 16) & 0xFF);
        b[off + 3] = static_cast<char>((v >> 24) & 0xFF);
    };
    const auto putI16 = [&b](int off, int16_t v) {
        b[off] = static_cast<char>(v & 0xFF);
        b[off + 1] = static_cast<char>((v >> 8) & 0xFF);
    };
    const auto putF32 = [&putI32](int off, float v) {
        uint32_t u = 0;
        std::memcpy(&u, &v, sizeof(u));
        putI32(off, static_cast<int32_t>(u));
    };
    putI32(0, lat);
    putI32(4, lon);
    putI32(8, alt);
    putI16(12, vx);
    putI16(14, vy);
    putI16(16, vz);
    putF32(18, 0.1f);
    putF32(22, -0.2f);
    putF32(26, 0.3f);
    b[30] = static_cast<char>(fix);
    b[31] = static_cast<char>(sat);
    putI16(32, static_cast<int16_t>(volt));
    b[34] = static_cast<char>(rem);
    b[35] = static_cast<char>(nav);
    b[36] = static_cast<char>(arm);
    // 60824.0 新增字段（offset 37-54）
    putU32(37, bootMs);
    putI32(41, relAlt);
    putI16(45, airspeed);
    b[47] = static_cast<char>(airsrc);
    b[48] = static_cast<char>(vtol);
    b[49] = static_cast<char>(land);
    putI16(50, curr);
    putI16(52, temp);
    b[54] = static_cast<char>(fail);
    // 60825.0（offset 55-83）
    const auto putU64 = [&b](int off, uint64_t v) {
        for (int i = 0; i < 8; i++) {
            b[off + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
        }
    };
    putU64(55, gpsUtcUs);
    putU32(63, health);
    b[67] = static_cast<char>(load);
    b[68] = static_cast<char>(gnssErrors);
    b[69] = static_cast<char>(gnssStates);
    b[70] = static_cast<char>(vibXy);
    b[71] = static_cast<char>(vibZFlags);
    b[72] = static_cast<char>(resv0);   // 保留区版本号（0 = 未启用）
    b[73] = static_cast<char>(resv1);   // 保留区 v1：推力指令（%）
    return b;
}

/// 组装加密心跳标准帧：header(10) + 给定 payload（HEARTBEAT 9B + EXT）+ CRC。
QByteArray makeHeartbeatExtFrameFromPayload(const QByteArray& payload)
{
    QByteArray frame;
    frame.append(static_cast<char>(0xFD));                 // magic
    frame.append(static_cast<char>(payload.size()));       // len
    frame.append(static_cast<char>(0));                    // incompat_flags
    frame.append(static_cast<char>(0));                    // compat_flags
    frame.append(static_cast<char>(0));                    // seq
    frame.append(static_cast<char>(0x0C));                 // sysid
    frame.append(static_cast<char>(0x0D));                 // compid
    frame.append(static_cast<char>(0));                    // msgid=0 (HEARTBEAT)
    frame.append(static_cast<char>(0));
    frame.append(static_cast<char>(0));
    frame.append(payload);
    // CRC：从 len 字段起覆盖 header 余部 + payload + crc_extra（与 makeFrameWithIncompat 一致）
    uint16_t crc = 0;
    crc_init(&crc);
    for (int i = 1; i < frame.size(); ++i) {
        crc_accumulate(static_cast<uint8_t>(frame.at(i)), &crc);
    }
    crc_accumulate(heartbeatCrcExtra(), &crc);
    frame.append(static_cast<char>(crc & 0xFF));
    frame.append(static_cast<char>(crc >> 8));
    return frame;
}

/// 组装加密心跳标准帧：HEARTBEAT payload(9B) + EXT(84B)，payload len=93。
QByteArray makeExtFrame(int32_t lat, int32_t lon, int32_t alt, int16_t vx, int16_t vy, int16_t vz,
                        uint8_t fix, uint8_t sat, uint16_t volt, int8_t rem, uint8_t nav, uint8_t arm,
                        uint32_t bootMs = 0, int32_t relAlt = HeartbeatExt::kInvalidInt32,
                        int16_t airspeed = HeartbeatExt::kInvalidInt16, uint8_t airsrc = HeartbeatExt::kAirspeedSourceDisabled,
                        uint8_t vtol = 0, uint8_t land = 0,
                        int16_t curr = HeartbeatExt::kInvalidInt16, int16_t temp = HeartbeatExt::kInvalidInt16,
                        uint8_t fail = 0,
                        uint64_t gpsUtcUs = 0, uint32_t health = 0x7FFFFFFFu, uint8_t load = 255,
                        uint8_t gnssErrors = 0, uint8_t gnssStates = 0,
                        uint8_t vibXy = 0, uint8_t vibZFlags = 0, uint8_t resv0 = 0, uint8_t resv1 = 0)
{
    const QByteArray hbPayload = makeHeartbeatFrame(0x0C, 0x0D).mid(10, 9); // 标准 HEARTBEAT payload
    // 9B HEARTBEAT + 84B EXT = 93
    const QByteArray payload = hbPayload
        + makeExtBytes(lat, lon, alt, vx, vy, vz, fix, sat, volt, rem, nav, arm,
                       bootMs, relAlt, airspeed, airsrc, vtol, land, curr, temp, fail,
                       gpsUtcUs, health, load, gnssErrors, gnssStates, vibXy, vibZFlags, resv0, resv1);
    return makeHeartbeatExtFrameFromPayload(payload);
}

/// 84B EXT 帧：基段取「位置/电池全有效」，60824/60825 段用默认，**保留区**版本号与推力由参数给。
/// 保留区 v1 用例与「版本号未识别」用例只差这两个实参。
QByteArray makeThrustExtFrame(uint8_t resv0, uint8_t resv1)
{
    return makeExtFrame(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                        0, HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt16,
                        HeartbeatExt::kAirspeedSourceDisabled, 0, 0,
                        HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16, 0,
                        0, 0x7FFFFFFFu, 255, 0, 0, 0, 0, resv0, resv1);
}

/// 对给定加密心跳标准帧做 encrypt→decrypt，返回解密后的标准帧与解析出的 EXT。
/// 便捷封装：供往返与注入层测试复用。
struct ExtRoundTrip {
    QByteArray encFrame;         // 加密帧（不含 CRC 读取用；原始完整）
    QByteArray decFrame;         // 解密后的标准帧（10B 头 + 9B HEARTBEAT + EXT + 2B CRC）
    HeartbeatExt ext;            // 解析出的 EXT
    DeviceID boundDeviceID = 0;
    uint64_t boundCounter = 0;
};
ExtRoundTrip roundTripExt(const QByteArray& extFrame, const Key& key, DeviceID deviceID, uint64_t counter)
{
    ExtRoundTrip rt;
    const uint8_t crcExtra = heartbeatCrcExtra();
    uint8_t enc[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    if (!encryptFrame(reinterpret_cast<const uint8_t*>(extFrame.constData()), extFrame.size(), crcExtra,
                      deviceID, counter, key, enc, &encLen)) {
        return rt;
    }
    rt.encFrame = QByteArray(reinterpret_cast<const char*>(enc), encLen);
    uint8_t plain[MAVLINK_MAX_PACKET_LEN];
    int plainLen = 0;
    if (!decryptFrame(enc, encLen, crcExtra, key, &rt.boundDeviceID, &rt.boundCounter, plain, &plainLen)) {
        return rt;
    }
    rt.decFrame = QByteArray(reinterpret_cast<const char*>(plain), plainLen);
    (void) parseHeartbeatExtFromFrame(0, plain, plainLen, &rt.ext);
    return rt;
}

/// 把 `n` 次批量取密钥留下的 HTTP 副作用在**当前用例内**消化掉。
///
/// 为什么必须做：`DeviceKeyManager` 的 `QNetworkAccessManager` 挂在单例 `CryptoController` 的
/// 值成员上，**进程内不析构** ⇒ 不做的话，那些 reply 会落在**下一个**用例的事件循环里，
/// 以"未预期日志"把别人判红（strict mode）。本函数只等 `finished` 信号，不解析结果。
///
/// ⚠️ 必须在**首次转事件循环之前**调用：`QSignalSpy` 只记它创建**之后**发出的信号，而本文件
///    这些用例的断言全是同步的（`QCOMPARE`/`QVERIFY` 不转事件循环）⇒ 只要还在同一个函数体里
///    就来得及。若哪天在中间插了会转事件循环的东西，这里会**少收到**信号从而由下面那个 QTRY
///    超时——失败得很响，不会静默变绿。
/// ⚠️ 用 `QTRY_COMPARE_WITH_TIMEOUT`（条件式等待）而**不是** `QTest::qWait(<毫秒>)`：
///    本仓 Golden Rule 禁止固定延时。
void absorbPendingKeyFetches(CryptoController* crypto, int n)
{
    QNetworkAccessManager* nam = crypto->deviceKeyManager()->findChild<QNetworkAccessManager*>();
    QVERIFY2(nam != nullptr, "DeviceKeyManager 必须持有一个以自身为 parent 的 QNAM");
    QSignalSpy finishedSpy(nam, &QNetworkAccessManager::finished);

    // ① 本用例那 n 次请求必须真的落地（正面判据：证明这套 HTTP 观测不是死的）。
    //    ⚠️ 用 `>=` 而**不是** `==`：更早的用例若因断言失败中途 return，它的 reply 会残留到
    //       本次的事件循环里，`==` 会把**别人**的红记到这一格上、掩盖真正的失败点。实测过：
    //       变异 B 下这一格报 `finishedSpy.count() = 3` 而期望 2，多出来那条属于上一个用例
    //       （前一个断言刚失败、还没来得及走本函数）。判"到底发了几次请求"是上面
    //       `QCOMPARE(requested, …)` 的职责，不是这里的。
    QTRY_VERIFY_WITH_TIMEOUT(finishedSpy.count() >= n, 5000);

    // ② 再把网络层**彻底**排空，确保什么都不漂给下一个用例。`QNAM` 就是 reply 的 parent
    //    （`nam->get()` 的返回值），没有挂着的子 reply 即已排空——这比数数更耐用：
    //    无论上一个用例漏了几条，这里都替它收干净。
    QTRY_VERIFY_WITH_TIMEOUT(nam->findChildren<QNetworkReply*>().isEmpty(), 5000);
}

} // namespace

void CryptoTest::init()
{
    UnitTest::init();
    // CryptoController 是单例（Q_APPLICATION_STATIC，跨用例共享），而测试进程没有登录
    // 会话 ⇒ 责任方标志的缺省值（false，fail-closed）会让本文件里全部 14 处 beginLinking
    // 停在 Standby。除专门验证该闸的用例外，一律先标为责任方。
    // ‼️ 「14」是**数出来的**（`command grep -cE "^[[:space:]]*crypto->beginLinking\(" test/MAVLink/CryptoTest.cc`，
    //    2026-10-04 实测）；此前写 8 是过时值——`_testReleaseDevice` 的让位/切目标两段与
    //    `_testAsyncLinkingConfirm` 又各添了调用，把它顶了上去。
    //    ⚠️ **必须带行首锚**：不加锚的 `grep -c` 会把本段注释里提到的函数名一起数进来
    //    （实测过程中出现过「数得 9、真值 8」）——判据命令的作用范围含同名文本时，先标定再采信。
    //    本文件再增删 beginLinking 调用时请重新数，别信这个数字。
    // 放这里而不是逐个用例加：新增用例时漏写会红在"state 不是 Active"上，红得晚且理由不直观。
    auto* const crypto = MAVLinkCrypto::CryptoController::instance();
    crypto->setResponsibleParty(true);
    // 两维名单与测试时钟的复位：`_testIntroducerGate` 会把引入名单推成**有效空集**
    // （fail-closed）。不在这里打回「从未推送」，它之后的每个用例都会变成「非引入方」
    // ⇒ `beginLinking` 与上行心跳全被拒，红在莫名其妙的地方。
    crypto->resetIntroducerScopeForTest();
    crypto->setNowMsForTest(-1);
}

void CryptoTest::_testDeviceIDEncodeDecode()
{
    const DeviceID id = makeDeviceID(0x12, 0x34, 0x56, 0x78);
    QCOMPARE(id, static_cast<DeviceID>(0x12345678));

    QCOMPARE(incompatFlag(id), static_cast<uint8_t>(0x12));
    QCOMPARE(compatFlag(id), static_cast<uint8_t>(0x34));
    QCOMPARE(systemID(id), static_cast<uint8_t>(0x56));
    QCOMPARE(componentID(id), static_cast<uint8_t>(0x78));
}

void CryptoTest::_testDeviceIDSignatureBit()
{
    // incompatFlag 最高字节 bit0 必须为 0，否则 MAVLink 解析器误判签名
    QVERIFY(hasValidSignatureBit(0x00000000u));
    QVERIFY(hasValidSignatureBit(0x12000000u)); // bit24=0（0x12 的 bit0=0）
    QVERIFY(!hasValidSignatureBit(0x01000000u)); // bit24=1
    QVERIFY(!hasValidSignatureBit(0x13000000u)); // 0x13 的 bit0=1
}

void CryptoTest::_testDeviceIDMessageRoundTrip()
{
    mavlink_message_t msg{};
    msg.incompat_flags = 0x12;
    msg.compat_flags = 0x34;
    msg.sysid = 0x56;
    msg.compid = 0x78;

    const DeviceID id = fromMessage(msg);
    QCOMPARE(id, static_cast<DeviceID>(0x12345678));

    mavlink_message_t msg2{};
    toMessage(id, msg2);
    QCOMPARE(msg2.incompat_flags, static_cast<uint8_t>(0x12));
    QCOMPARE(msg2.compat_flags, static_cast<uint8_t>(0x34));
    QCOMPARE(msg2.sysid, static_cast<uint8_t>(0x56));
    QCOMPARE(msg2.compid, static_cast<uint8_t>(0x78));
}

void CryptoTest::_testCryptoRoundTrip()
{
    const Key key = testKey();
    const DeviceID deviceID = 0x12345678u;
    const uint64_t counter = 1;

    const uint8_t plaintext[] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE};
    const size_t plaintextLen = sizeof(plaintext);

    uint8_t ciphertext[sizeof(plaintext) + kDeviceIDSize];
    uint8_t tag[kTagSize];
    QVERIFY(encrypt(key, counter, deviceID, plaintext, plaintextLen, ciphertext, tag));

    // 密文长度 = 明文长度 + deviceID 前缀（4 字节）
    const size_t ciphertextLen = plaintextLen + kDeviceIDSize;

    uint8_t decrypted[sizeof(plaintext) + kDeviceIDSize];
    QVERIFY(decrypt(key, counter, deviceID, ciphertext, ciphertextLen, tag, decrypted));

    // 解密输出 = deviceID(4B) + 原始明文
    const DeviceID embeddedDeviceID = (static_cast<DeviceID>(decrypted[0]) << 24) |
                                      (static_cast<DeviceID>(decrypted[1]) << 16) |
                                      (static_cast<DeviceID>(decrypted[2]) << 8) |
                                      static_cast<DeviceID>(decrypted[3]);
    QCOMPARE(embeddedDeviceID, deviceID);
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(decrypted + kDeviceIDSize), static_cast<int>(plaintextLen)),
             QByteArray(reinterpret_cast<const char*>(plaintext), static_cast<int>(plaintextLen)));
}

void CryptoTest::_testCryptoWrongKey()
{
    const Key key = testKey();
    Key wrongKey = testKey();
    wrongKey[0] ^= 0xFF; // 翻转一字节

    const DeviceID deviceID = 0x12345678u;
    const uint64_t counter = 1;

    const uint8_t plaintext[] = {0x01, 0x02, 0x03};
    uint8_t ciphertext[sizeof(plaintext) + kDeviceIDSize];
    uint8_t tag[kTagSize];
    QVERIFY(encrypt(key, counter, deviceID, plaintext, sizeof(plaintext), ciphertext, tag));

    uint8_t decrypted[sizeof(plaintext) + kDeviceIDSize];
    QVERIFY(!decrypt(wrongKey, counter, deviceID, ciphertext, sizeof(plaintext) + kDeviceIDSize, tag, decrypted));
}

void CryptoTest::_testReplayGuard()
{
    ReplayGuard guard;
    const DeviceID deviceID = 0x11223344u;

    // 首帧接受
    QVERIFY(guard.accept(deviceID, 100));
    // 严格递增接受
    QVERIFY(guard.accept(deviceID, 101));
    // 重放拒绝（等于 last）
    QVERIFY(!guard.accept(deviceID, 101));
    // 乱序拒绝（小于 last）
    QVERIFY(!guard.accept(deviceID, 50));

    // 不同 deviceID 独立
    const DeviceID otherDevice = 0x55667788u;
    QVERIFY(guard.accept(otherDevice, 1));
    QVERIFY(guard.accept(otherDevice, 2));

    // peekUpLastNonce
    uint64_t last = 0;
    QVERIFY(guard.peekUpLastNonce(deviceID, last));
    QCOMPARE(last, static_cast<uint64_t>(101));

    // reset
    guard.reset(deviceID);
    QVERIFY(guard.accept(deviceID, 5));
}

void CryptoTest::_testCodecRoundTrip()
{
    const Key key = testKey();
    const DeviceID gcsDeviceID = 0x0A0B0C0Du; // bit24=0，满足 signature bit 约束
    const uint64_t counter = 3;                // QGC 奇数

    // 标准 HEARTBEAT 帧
    const QByteArray plainFrame = makeHeartbeatFrame(0x0C, 0x0D);
    QVERIFY(plainFrame.size() > static_cast<int>(kV2HeaderLen));

    // 加密
    uint8_t encFrame[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    const uint8_t crcExtra = heartbeatCrcExtra();
    QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(plainFrame.constData()), plainFrame.size(), crcExtra,
                         gcsDeviceID, counter, key, encFrame, &encLen));

    // 加密帧头 deviceID 校验
    QCOMPARE(deviceIDFromFrame(encFrame), gcsDeviceID);
    QCOMPARE(counterFromFrame(encFrame), counter);
    QCOMPARE(msgidFromFrame(encFrame), static_cast<uint32_t>(MAVLINK_MSG_ID_HEARTBEAT));

    // 解密还原
    uint8_t decryptedFrame[MAVLINK_MAX_PACKET_LEN];
    DeviceID boundDeviceID = 0;
    uint64_t boundCounter = 0;
    int decLen = 0;
    QVERIFY(decryptFrame(encFrame, encLen, crcExtra, key, &boundDeviceID, &boundCounter, decryptedFrame, &decLen));

    QCOMPARE(boundDeviceID, gcsDeviceID);
    QCOMPARE(boundCounter, counter);
    QCOMPARE(decLen, plainFrame.size());

    // 还原帧与原文**只应差两处**（P0-1 归一化 compid 的必然结果）：
    //   ① 帧头 compid（偏移 6）—— 归一化，理由见 DeviceID.h 的 kNormalizedComponentID；
    //   ② 帧尾 2 字节 CRC —— CRC 是帧内容的函数，compid 一变它必变，decryptFrame 会重算。
    // 「逐字节等于原文」是 P0-1 之前的契约；留着它就等于要求 deviceID 低字节继续透传 ——
    // 而那正是「低字节 ≠ 1 的飞机建不出 Vehicle」的病根。
    const QByteArray restored(reinterpret_cast<const char*>(decryptedFrame), decLen);

    // 前提自检：本用例的 compid 必须**不是**归一化值，否则「差两处」退化成「只差 CRC」，
    // 归一化那半条被删掉也照样全绿（改一下 makeHeartbeatFrame 的入参就会静默失效）。
    QVERIFY2(plainFrame.at(6) != static_cast<char>(kNormalizedComponentID),
             "用例前提失效：makeHeartbeatFrame 的 compid 已是归一化值，本组断言将恒真");

    // 差处 ①：compid 归一化；帧头其余字节（magic/len/incompat/compat/seq/sysid）与 payload
    // 必须逐字节不变 —— 归一化只许动这一个字节。
    const int payloadStart = static_cast<int>(kV2HeaderLen);
    const int payloadLen = plainFrame.size() - payloadStart - static_cast<int>(kCrcLen);
    QCOMPARE(restored.at(6), static_cast<char>(kNormalizedComponentID));
    QCOMPARE(restored.left(6), plainFrame.left(6));
    QCOMPARE(restored.mid(payloadStart, payloadLen), plainFrame.mid(payloadStart, payloadLen));

    // 差处 ②：帧尾 CRC 必须是**还原后内容**的 CRC，而不是照抄原文的 —— 照抄的话
    // 标准解析器会按 CRC 失配丢帧。这里独立重算一遍，不复用 decryptFrame 的任何中间量。
    const uint16_t crc = frameCrc(restored, heartbeatCrcExtra());
    QByteArray expectedCrc(static_cast<int>(kCrcLen), '\0');
    expectedCrc[0] = static_cast<char>(crc & 0xFFu);
    expectedCrc[1] = static_cast<char>(static_cast<uint8_t>(crc >> 8));
    QCOMPARE(restored.right(static_cast<int>(kCrcLen)), expectedCrc);
    // 且它确实**变了**：若与原文 CRC 相同，「重算」就没发生（上面那条也会因 expectedCrc 抄错而失效）。
    // 此处恒成立：两次 crc_accumulate 的输入仅第 6 字节不同，而该步对 d1≠d2 必给出不同结果。
    QVERIFY(restored.right(static_cast<int>(kCrcLen)) != plainFrame.right(static_cast<int>(kCrcLen)));
}

void CryptoTest::_testCodecWrongKey()
{
    const Key key = testKey();
    Key wrongKey = testKey();
    wrongKey[31] ^= 0x01;

    const DeviceID gcsDeviceID = 0x0A0B0C0Du;
    const uint64_t counter = 5;
    const uint8_t crcExtra = heartbeatCrcExtra();

    const QByteArray plainFrame = makeHeartbeatFrame(0x0C, 0x0D);

    uint8_t encFrame[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(plainFrame.constData()), plainFrame.size(), crcExtra,
                         gcsDeviceID, counter, key, encFrame, &encLen));

    uint8_t decryptedFrame[MAVLINK_MAX_PACKET_LEN];
    DeviceID boundDeviceID = 0;
    uint64_t boundCounter = 0;
    int decLen = 0;
    QVERIFY(!decryptFrame(encFrame, encLen, crcExtra, wrongKey, &boundDeviceID, &boundCounter, decryptedFrame, &decLen));
}

void CryptoTest::_testReplayGuardTwoPhase()
{
    ReplayGuard guard;
    const DeviceID deviceID = 0x11223344u;

    // 两阶段：判定通过但未 commit → lastNonce 未前进，重复判定仍通过（首帧）
    QVERIFY(guard.isAcceptable(deviceID, 100));
    QVERIFY(guard.isAcceptable(deviceID, 100)); // 未认证帧不得推进重放窗口（C2）

    // 认证通过后 commit
    guard.commit(deviceID, 100);
    QVERIFY(!guard.isAcceptable(deviceID, 100)); // 重放拒绝
    QVERIFY(!guard.isAcceptable(deviceID, 50));  // 乱序拒绝
    QVERIFY(guard.isAcceptable(deviceID, 101));  // 递增通过
    QVERIFY(guard.isAcceptable(deviceID, 101));  // 未 commit 前不推进
    guard.commit(deviceID, 101);
    QVERIFY(!guard.isAcceptable(deviceID, 101));

    // 不同 deviceID 独立
    const DeviceID otherDevice = 0x55667788u;
    QVERIFY(guard.isAcceptable(otherDevice, 1));
    guard.commit(otherDevice, 1);
    QVERIFY(!guard.isAcceptable(otherDevice, 1));
}

void CryptoTest::_testReplayGuardUpDownSeparation()
{
    ReplayGuard guard;
    const DeviceID deviceID = 0x11223344u;

    // 上行 accept 登记（发送侧，奇数序列）
    QVERIFY(guard.accept(deviceID, 101));

    // 下行独立窗口：首帧 unset 通过，commit 一个更大的偶数（接收侧）
    QVERIFY(guard.isAcceptable(deviceID, 1000));
    guard.commit(deviceID, 1000);

    // 核心不变量：下行 commit(1000) 不得污染上行——上行仍按 101→103→105 递增
    // （若共用单 map：103 > 1000 为假 → 本断言失败，即回归被捕获）
    QVERIFY(guard.accept(deviceID, 103));
    QVERIFY(!guard.accept(deviceID, 101)); // 上行重放仍拒绝
    QVERIFY(guard.accept(deviceID, 105));

    // peekUpLastNonce 只读上行窗口（发送侧）
    uint64_t last = 0;
    QVERIFY(guard.peekUpLastNonce(deviceID, last));
    QCOMPARE(last, static_cast<uint64_t>(105)); // 若共用：读到 1000 → 失败

    // 反向：上行 accept 不得污染下行——下行重放仍拒绝、严格递增
    QVERIFY(!guard.isAcceptable(deviceID, 1000));
    QVERIFY(guard.isAcceptable(deviceID, 1001));
    guard.commit(deviceID, 1001);

    // peekDownLastNonce 只读下行窗口（接收侧）——QGC 重启恢复取 Y 用（规范 §3.2.4.2）
    uint64_t downLast = 0;
    QVERIFY(guard.peekDownLastNonce(deviceID, downLast));
    QCOMPARE(downLast, static_cast<uint64_t>(1001));

    // 两个 peek 互不串读：上行窗口仍停在 105
    QVERIFY(guard.peekUpLastNonce(deviceID, last));
    QCOMPARE(last, static_cast<uint64_t>(105));

    // 未登记设备：两个方向均返回 false（unset），且不得改写 outLast（哨兵值须原样保留）
    const DeviceID freshDevice = 0x99AABBCCu;
    uint64_t upSentinel = 0xDEADBEEFu;
    uint64_t downSentinel = 0xFEEDFACEu;
    QVERIFY(!guard.peekUpLastNonce(freshDevice, upSentinel));
    QCOMPARE(upSentinel, static_cast<uint64_t>(0xDEADBEEFu));
    QVERIFY(!guard.peekDownLastNonce(freshDevice, downSentinel));
    QCOMPARE(downSentinel, static_cast<uint64_t>(0xFEEDFACEu));

    // reset 同时清 up 与 down
    guard.reset(deviceID);
    QVERIFY(guard.accept(deviceID, 1));
    QVERIFY(guard.isAcceptable(deviceID, 1));

    // clear 同时清 up 与 down（此前 clear 无任何测试）
    guard.accept(deviceID, 10);
    guard.commit(deviceID, 20);
    guard.clear();
    QVERIFY(guard.accept(deviceID, 5));
    QVERIFY(guard.isAcceptable(deviceID, 5));
}

void CryptoTest::_testCodecMalformedFrame()
{
    const Key key = testKey();
    const uint8_t crcExtra = heartbeatCrcExtra();
    DeviceID outDev = 0;
    uint64_t outCounter = 0;
    int outLen = 0;
    uint8_t out[MAVLINK_MAX_PACKET_LEN];

    // 畸形帧：头内 len < 28（counter+deviceID+tag 最小块）→ 防 uint16 下溢与越界（C3）
    QByteArray shortFrame = makeHeartbeatFrame(0x0C, 0x0D);
    shortFrame.resize(static_cast<int>(kV2HeaderLen) + 2);
    shortFrame[1] = 10;
    QVERIFY(!decryptFrame(reinterpret_cast<const uint8_t*>(shortFrame.constData()), shortFrame.size(), crcExtra,
                          key, &outDev, &outCounter, out, &outLen));

    // 截断帧：头内 len 声明 100，但输入仅帧头
    QByteArray truncated = makeHeartbeatFrame(0x0C, 0x0D);
    truncated.resize(static_cast<int>(kV2HeaderLen));
    truncated[1] = 100;
    QVERIFY(!decryptFrame(reinterpret_cast<const uint8_t*>(truncated.constData()), truncated.size(), crcExtra,
                          key, &outDev, &outCounter, out, &outLen));

    // encryptFrame 防御：标准帧过短
    QByteArray tinyFrame(5, static_cast<char>(0xFD));
    uint8_t enc[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    QVERIFY(!encryptFrame(reinterpret_cast<const uint8_t*>(tinyFrame.constData()), tinyFrame.size(), crcExtra,
                          0x0A0B0C0Du, 3, key, enc, &encLen));

    // encryptFrame 防御：零长度 payload 拒绝（规范 §2.2）
    QByteArray zeroLen = makeHeartbeatFrame(0x0C, 0x0D);
    zeroLen[1] = 0;
    expectLogMessage("MAVLink.Crypto.CryptoCodec", QtWarningMsg,
                     QRegularExpression(QStringLiteral("zero-length payload")));
    QVERIFY(!encryptFrame(reinterpret_cast<const uint8_t*>(zeroLen.constData()), zeroLen.size(), crcExtra,
                          0x0A0B0C0Du, 3, key, enc, &encLen));
    verifyExpectedLogMessage();

    // encryptFrame 防御：签名位非法的 deviceID 拒绝（规范 §1.4）
    QByteArray plainFrame = makeHeartbeatFrame(0x0C, 0x0D);
    expectLogMessage("MAVLink.Crypto.CryptoCodec", QtWarningMsg,
                     QRegularExpression(QStringLiteral("invalid deviceID")));
    QVERIFY(!encryptFrame(reinterpret_cast<const uint8_t*>(plainFrame.constData()), plainFrame.size(), crcExtra,
                          0x01000000u, 3, key, enc, &encLen));
    verifyExpectedLogMessage();
}

void CryptoTest::_testCodecHeaderTamper()
{
    const Key key = testKey();
    const DeviceID droneID = 0x0A0B0C0Du; // 帧头 deviceID = 目标无人机（C1 语义）
    const uint64_t counter = 3;
    const uint8_t crcExtra = heartbeatCrcExtra();

    const QByteArray plainFrame = makeHeartbeatFrame(0x0C, 0x0D);

    uint8_t encFrame[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(plainFrame.constData()), plainFrame.size(), crcExtra,
                         droneID, counter, key, encFrame, &encLen));

    // 帧头 deviceID 必须等于加密方传入的目标 ID（PX4 按帧头查自己的密钥）
    QCOMPARE(deviceIDFromFrame(encFrame), droneID);

    // 篡改帧头 deviceID 为另一设备：nonce 变化 + 密钥绑定失败 → 拒绝
    uint8_t tampered[MAVLINK_MAX_PACKET_LEN + 32];
    memcpy(tampered, encFrame, static_cast<size_t>(encLen));
    const DeviceID attackerID = 0x0A0B0C0Eu;
    tampered[2] = static_cast<uint8_t>((attackerID >> 24) & 0xFFu);
    tampered[3] = static_cast<uint8_t>((attackerID >> 16) & 0xFFu);
    tampered[5] = static_cast<uint8_t>((attackerID >> 8) & 0xFFu);
    tampered[6] = static_cast<uint8_t>(attackerID & 0xFFu);

    DeviceID outDev = 0;
    uint64_t outCounter = 0;
    int outLen = 0;
    uint8_t out[MAVLINK_MAX_PACKET_LEN];
    QVERIFY(!decryptFrame(tampered, encLen, crcExtra, key, &outDev, &outCounter, out, &outLen));
}

void CryptoTest::_testCodecOverflowDegrade()
{
    const Key key = testKey();
    const DeviceID gcsDeviceID = 0x0A0B0C0Du;
    const uint64_t counter = 7;

    // 构造 payload 253 字节的标准帧（ENCAPSULATED_DATA）：8+4+253+16 = 281 > 255 → 超限
    mavlink_message_t msg{};
    uint8_t data[MAVLINK_MSG_ID_ENCAPSULATED_DATA_LEN];
    memset(data, 0xAB, sizeof(data));
    (void) mavlink_msg_encapsulated_data_pack(0x0C, 0x0D, &msg, 0, data);

    uint8_t plainFrame[MAVLINK_MAX_PACKET_LEN];
    const int plainLen = mavlink_msg_to_send_buffer(plainFrame, &msg);
    const uint8_t crcExtra = mavlink_get_crc_extra(&msg);

    uint8_t encFrame[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    expectLogMessage("MAVLink.Crypto.CryptoCodec", QtWarningMsg,
                     QRegularExpression(QStringLiteral("overflow")));
    QVERIFY(encryptFrame(plainFrame, plainLen, crcExtra, gcsDeviceID, counter, key, encFrame, &encLen));
    verifyExpectedLogMessage();

    // 退化帧：payload block = counter(8) + deviceID(4) + tag(16) = 28
    QCOMPARE(static_cast<int>(encFrame[1]),
             static_cast<int>(kCounterSize + kDeviceIDSize + kTagSize));

    // 解密还原：payload 为空（供接收方按规范 §2.6 第 10 步丢弃）
    DeviceID outDev = 0;
    uint64_t outCounter = 0;
    int outLen = 0;
    uint8_t out[MAVLINK_MAX_PACKET_LEN];
    QVERIFY(decryptFrame(encFrame, encLen, crcExtra, key, &outDev, &outCounter, out, &outLen));
    QCOMPARE(static_cast<int>(out[1]), 0); // 还原帧 payload 长度 = 0
}

void CryptoTest::_testCryptoEmptyPlaintext()
{
    const Key key = testKey();
    const DeviceID deviceID = 0x12345678u;
    const uint64_t counter = 9;

    // 空明文（退化帧支持）：明文仅 deviceID 前缀，密文 = 4 字节
    uint8_t ciphertext[kDeviceIDSize];
    uint8_t tag[kTagSize];
    QVERIFY(encrypt(key, counter, deviceID, nullptr, 0, ciphertext, tag));

    uint8_t decrypted[kDeviceIDSize];
    QVERIFY(decrypt(key, counter, deviceID, ciphertext, kDeviceIDSize, tag, decrypted));

    // 解密输出 = deviceID 前缀
    const DeviceID embedded = (static_cast<DeviceID>(decrypted[0]) << 24) |
                              (static_cast<DeviceID>(decrypted[1]) << 16) |
                              (static_cast<DeviceID>(decrypted[2]) << 8) |
                              static_cast<DeviceID>(decrypted[3]);
    QCOMPARE(embedded, deviceID);
}

void CryptoTest::_testParserAcceptsHighDeviceID()
{
    // deviceID 高字节复用帧头 incompat_flags（bit1~7，规范 §1.4/§1.5）。修复前标准 parser 在
    // GOT_LENGTH 状态把任何 bit1~7 非零的帧当作"未知标志"拒绝，导致 deviceID ≥ 0x01000000 的
    // 链路双向静默全断（doc 11）。此处验证 parser 放行这些帧。
    for (const uint8_t incompat : {uint8_t{0x00}, uint8_t{0x02}, uint8_t{0x12}, uint8_t{0xFE}}) {
        const QByteArray frame = makeFrameWithIncompat(incompat);

        mavlink_message_t message{};
        mavlink_status_t outStatus{};
        const uint8_t framing = parseFrame(frame, message, outStatus);

        QCOMPARE(static_cast<int>(framing), static_cast<int>(MAVLINK_FRAMING_OK));
        QCOMPARE(static_cast<int>(message.incompat_flags), static_cast<int>(incompat));
        // 独立校验序列化正确性，避免「序列化自洽但字段写错」被放行结果掩盖
        QCOMPARE(static_cast<int>(message.sysid), 0x0C);
        QCOMPARE(static_cast<int>(message.compid), 0x0D);
        QCOMPARE(static_cast<uint32_t>(message.msgid), static_cast<uint32_t>(MAVLINK_MSG_ID_HEARTBEAT));
    }
}

void CryptoTest::_testParserSignedFlagPreserved()
{
    // incompat 的 bit0（SIGNED）置位：parser 必须识别为带签名帧并进入 SIGNATURE_WAIT，
    // 而非放行为 OK。补丁只删 bit1~7 的拒绝，不得破坏 bit0 的 SIGNED 判定（规范 §1.4）。
    const QByteArray frame = makeFrameWithIncompat(0x01); // 无签名尾

    mavlink_message_t message{};
    mavlink_status_t outStatus{};
    const uint8_t framing = parseFrame(frame, message, outStatus);

    QVERIFY(framing != MAVLINK_FRAMING_OK); // 签名未验证完，不得判 OK
    QCOMPARE(static_cast<int>(outStatus.parse_state), static_cast<int>(MAVLINK_PARSE_STATE_SIGNATURE_WAIT));
}

void CryptoTest::_testParserRejectsBadCrc()
{
    // incompat 置位 + 坏 CRC：补丁只放开 bit1~7 拒绝，不得旁路完整性校验。
    // 篡改 payload 使 CRC 失配 → 必须判 BAD_CRC。
    QByteArray frame = makeFrameWithIncompat(0xFE);
    const int lastPayloadIdx = frame.size() - 3; // CRC 前最后一个 payload 字节
    frame[lastPayloadIdx] = static_cast<char>(static_cast<uint8_t>(frame.at(lastPayloadIdx)) ^ 0xFFu);

    mavlink_message_t message{};
    mavlink_status_t outStatus{};
    const uint8_t framing = parseFrame(frame, message, outStatus);

    QCOMPARE(static_cast<int>(framing), static_cast<int>(MAVLINK_FRAMING_BAD_CRC));
}

void CryptoTest::_testRandomOddCounter()
{
    // 建链首帧 counter 必须是 62 位奇数（规范 §2.5）：最低位置 1、且 < 2^62，
    // 留出 +2 递增余量，避免重启后从 1 重来导致同一密钥下 nonce 复用。
    for (int i = 0; i < 32; ++i) {
        const uint64_t counter = CryptoController::randomOddCounter();
        QVERIFY((counter & 1u) != 0u);
        QVERIFY(counter < (1ull << 62));
    }
}

void CryptoTest::_testNextOutgoingCounter()
{
    // nextOutgoingCounter 端到端：首帧随机 62 位奇数、后续严格 +2、非 Active 态拒绝。
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C0Du; // bit24=0，满足签名位约束（规范 §1.4）

    // 复位单例（Q_APPLICATION_STATIC 跨测试共享，需清历史状态）
    crypto->returnToStandby();
    crypto->resetReplay(deviceID);

    // 缓存密钥后建链 → 同步进入 Active
    crypto->deviceKeyManager()->cacheKey(deviceID, testKey());
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    // 非 Active 态拒绝
    crypto->returnToStandby();
    uint64_t rejected = 0;
    QVERIFY(!crypto->nextOutgoingCounter(rejected));
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    // 首帧：随机 62 位奇数，不再恒为 1（P(c1==1)=2^-61，实践上不会 flaky）
    uint64_t c1 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c1));
    QVERIFY((c1 & 1u) != 0u);
    QVERIFY(c1 < (1ull << 62));
    QVERIFY(c1 != 1);

    // 后续帧：严格 +2（对端依赖的确定性契约）
    uint64_t c2 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c2));
    QCOMPARE(c2, c1 + 2);

    // 清理（单例 + 全局 lastNonce + key cache 均持久，避免污染同进程其他测试）
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(deviceID);
    crypto->resetReplay(deviceID);
}

void CryptoTest::_testNextOutgoingCounterRestartYPlusOne()
{
    // 规范 §3.2.4.2（QGC 重启恢复）：重启后本地上行水位随进程丢失，首条上行的
    // 起点须取「重启后收到的下行 counter 最大值 Y」的奇数后继（Y+1）。
    // 若此处仍按 §2.5 的建链首帧规则取随机起点，随机数有约 50% 概率低于 mavp2p
    // 上残留的旧上行水位 ⇒ 上行被边缘判重静默丢弃；且 accept() 已记下该起点，
    // 此后每条 +2 仍低于旧水位 ⇒ 持续阻塞（QGC 侧察觉不到，规范 §2.5）。
    // 安全性由「下行 counter 恒领先上行」保证（DOWNLINK_INIT_OFFSET=1001 的
    // 500 帧余量，见规范 §3.2.4.2 论证；该常量在 PX4 侧，QGC 仓库不持有）。
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C0Du;  // bit24=0，满足签名位约束（规范 §1.4）

    // 复位单例（Q_APPLICATION_STATIC 跨测试共享，需清历史状态）
    crypto->returnToStandby();
    crypto->resetReplay(deviceID);

    crypto->deviceKeyManager()->cacheKey(deviceID, testKey());
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    // 模拟重启后陆续收到 PX4 下行（偶数序列）：**上行窗口保持 unset**，只填下行。
    // 走与生产路径相同的两阶段调用（先判定后提交），而非直接 commit。
    const uint64_t y = 4020;  // 偶数
    QVERIFY(crypto->isIncomingAcceptable(deviceID, y - 2));
    crypto->commitIncoming(deviceID, y - 2);
    QVERIFY(crypto->isIncomingAcceptable(deviceID, y));
    crypto->commitIncoming(deviceID, y);

    // 重启后首条上行 = Y+1（奇数），而不是随机起点
    // （随机起点恰为 Y+1 的概率约 2^-61——取值空间是 [1, 2^62) 上的奇数，实践上不可能）
    uint64_t c1 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c1));
    QCOMPARE(c1, y + 1);

    // 恢复只影响首条：此后回到常规 +2 节拍
    uint64_t c2 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c2));
    QCOMPARE(c2, y + 3);

    // 清理（单例 + 全局 lastNonce + key cache 均持久，避免污染同进程其他测试）
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(deviceID);
    crypto->resetReplay(deviceID);
}

void CryptoTest::_testNextOutgoingCounterPrefersHigherDownlink()
{
    // 档①/档②合并（用户 2026-09-27 裁定）：两台 QGC 统一走「PX4 下行 nonce + 1」。
    // 背景：一台把 mavp2p 的上行水位顶高后，接管的 QGC 若仍按**自己的上行水位** +2，
    // 两者步长相同 ⇒ 差距永不缩小 ⇒ 该台上行被边缘判重持续丢弃、很久才恢复。
    // 修法：一律取 max(上行水位, 下行水位) 的奇数后继 —— 接管方据此从 PX4 当前
    // 下行水位续上，与对端同源。
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C0Fu;  // bit24=0，满足签名位约束（规范 §1.4）

    crypto->returnToStandby();
    crypto->resetReplay(deviceID);

    crypto->deviceKeyManager()->cacheKey(deviceID, testKey());
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    // 档②：上行/下行水位皆 unset ⇒ 首帧仍为随机 62 位奇数（既有语义不变）
    uint64_t base = 0;
    QVERIFY(crypto->nextOutgoingCounter(base));
    QVERIFY((base & 1u) != 0u);

    // 格 1：下行**低于**上行 ⇒ 不得把上行水位拉回去。
    // 随机起点量级 2^61，远高于这个下行值 ⇒ max 取上行。
    const uint64_t lowDownlink = 100;  // 偶数，符合下行序列
    QVERIFY(crypto->isIncomingAcceptable(deviceID, lowDownlink));
    crypto->commitIncoming(deviceID, lowDownlink);

    uint64_t c1 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c1));
    QCOMPARE(c1, base + 2);

    // 格 2：下行**高于**上行 ⇒ 跳到 Y+1（本用例的主判据）。
    // 偏移取奇数 ⇒ base(奇) + 奇数 = 偶数，符合下行序列。
    // base 由随机起点给出，取值空间 [1, 2^62)；落在距上界 10001 以内的概率约 2e-15，
    // 与既有 `c1 != 1` 用例（P=2^-61）同一量级的可忽略风险。
    const uint64_t highDownlink = base + 10001;
    QVERIFY(crypto->isIncomingAcceptable(deviceID, highDownlink));
    crypto->commitIncoming(deviceID, highDownlink);

    uint64_t c2 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c2));
    QCOMPARE(c2, highDownlink + 1);  // 合并前档①优先，会产出 c1+2 = base+4 ⇒ 本条即失败点
    QVERIFY(c2 > c1 + 2);

    // 恢复影响只此一帧：此后回到常规 +2 节拍
    uint64_t c3 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c3));
    QCOMPARE(c3, c2 + 2);

    // 清理（单例 + 全局 lastNonce + key cache 均持久，避免污染同进程其他测试）
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(deviceID);
    crypto->resetReplay(deviceID);
}

void CryptoTest::_testNextOutgoingCounterRejectsWrappedDownlink()
{
    // 防御：下行 counter 越界时档①必须拒发。取 2^64-1（奇数）——此时算式
    // last+2 会**回绕成 1**，而下方「≥ 2^62」守卫判在回绕之后、根本拦不住，
    // 于是会以 counter=1 发出（nonce 复用，规范 §2.5 禁止）。
    // 线上不可达（PX4 next_tx_counter 在 2^62 即拒发），此处直接构造该状态。
    // ⚠️ 本用例**覆盖不到** `(last & 1u)` 的奇数防御分支——范围守卫在算式**之前**就 return 了。
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C0Eu;

    crypto->returnToStandby();
    crypto->resetReplay(deviceID);

    crypto->deviceKeyManager()->cacheKey(deviceID, testKey());
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    // 只填下行水位并置于越界值：首帧 unset 必通过判定，故可直接提交
    const uint64_t wrapped = 0xFFFFFFFFFFFFFFFFull;
    QVERIFY(crypto->isIncomingAcceptable(deviceID, wrapped));
    crypto->commitIncoming(deviceID, wrapped);

    // 档①命中，但守卫须拒发（若守卫缺失，这里会返回 true 且 c == 1）。
    // 拒发必须留下日志——strict mode 下这条日志是行为的一部分，须显式预期。
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("downlink counter out of range"));
    uint64_t c = 0;
    QVERIFY(!crypto->nextOutgoingCounter(c));
    verifyExpectedLogMessage();

    // 清理（单例 + 全局 lastNonce + key cache 均持久，避免污染同进程其他测试）
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(deviceID);
    crypto->resetReplay(deviceID);
}

void CryptoTest::_testBeginLinkingRequiresResponsibleParty()
{
    // 责任方闸（2026-09-27 用户裁定）：**只有站点操作员那一台 QGC 才与 PX4 握手**。
    // 「航线监控员在获取权限前没有权限向 PX4 发送任何指令」——它向 PX4 发
    // 任务/围栏/集结点命令是完全错误的；真正的分岔只该在"能否建链"这一个点上。
    //
    // 闸放在 beginLinking **函数内部**而非各个调用点：三个建链入口全部汇聚到这里——
    //   ① MAVLinkProtocol.cc 明文待命心跳（判据 state()==Standby && hasKey）
    //   ② MAVLinkProtocol.cc 加密下行（加密心跳也触发，不依赖明文待命心跳）
    //   ③ MissionController.cc::sendToVehicle → beginLinkingForSystemID → 本函数
    // 一处即全覆盖；散在调用点就会漏掉将来新增的入口。
    //
    // 非责任方停在 Standby。按 State::Standby 的定义（"只读：解密遥测，不建链、
    // 不发指令"），mission/fence/rally/参数/心跳**一条都发不出去**——LinkInterface
    // 对非 Active 直接 drop，无需在各自控制器里再布闸。而接收/解密路径不看 state
    // ⇒ 遥测照常上屏，航线监控员仍是"只读监视"而不是"断线"。
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C0Fu;   // bit24=0，满足签名位约束（规范 §1.4）

    crypto->returnToStandby();
    crypto->resetReplay(deviceID);
    // 密钥**就绪**是本判据有效的前提：若无本闸，beginLinking 会因 hasKey 命中而同步
    // confirmLinking 进 Active。这一行排除了"没进 Active 其实是因为取不到密钥"这个
    // 替代解释——否则本用例在闸缺失时也可能绿（假绿）。
    crypto->deviceKeyManager()->cacheKey(deviceID, testKey());

    // ---- 格 1：非责任方 ⇒ 停在 Standby，且不得占用 activeDeviceID ----
    // ⚠️ 本格**刻意不预期任何日志**：拒绝路径是静默的（理由见 CryptoController.cc 里
    //    那一段——该函数会被每条待命心跳/加密遥测各调一次，打日志即刷屏）。若将来有人
    //    在闸里加了日志，strict mode 会在这里以"未预期日志"的形式立刻红，正是我们要的。
    crypto->setResponsibleParty(false);
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);

    // ---- 格 2：停在 Standby ⇒ 取不到上行 counter ----
    // 这是"指令一条都发不出去"的最内层证据：即使有人绕过 LinkInterface 直接调
    // nextOutgoingCounter，也拿不到合法 counter。
    uint64_t denied = 0;
    QVERIFY(!crypto->nextOutgoingCounter(denied));

    // ---- 格 3：授权后**同一次调用**即可建链 ----
    // 判据读的是"调用当时的标志"，不是建链时一次性缓存的结果——否则将来接入
    // 「获取权限」事件入口时，必须先建链再授权，顺序就反了。
    crypto->setResponsibleParty(true);
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), deviceID);

    // ---- 格 4：收回标志必须**当场撤销已建立的链路** ----
    // 闸（beginLinking 入口那一条）只在建链那一刻检查一次，而 LinkInterface 只看
    // state()——所以标志从 true 翻回 false 若不把链路降回 Standby，闸等于没生效：
    // 本机会以"当前 Active"继续加密外发（操纵杆 MANUAL_CONTROL 天然走这条路径）。
    QVERIFY(crypto->isResponsibleParty());
    crypto->setResponsibleParty(false);
    QVERIFY(!crypto->isResponsibleParty());
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);

    // 清理（单例 + 全局 lastNonce + key cache 均持久，避免污染同进程其他测试）
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(deviceID);
    crypto->resetReplay(deviceID);
}

void CryptoTest::_testBeginLinkingRequiresInitiatorSite()
{
    // 起/终维（2026-10-04 用户裁定逐字）：「一架尚未连入网络的无人机（刚开机）只有在一个
    // 飞行任务的起飞点所在站点的 qgc 才会与之握手」。
    //
    // 为什么责任方闸挡不住它：可接引范围 = 出站 ∪ **进站**（§2.7.2 d，`scope.go` 两轴）
    // ⇒ **终点站**同样拿得到密钥、`isResponsibleParty()` 同样为真 ⇒ 若无本闸，终点站也会
    // 与飞机握手，占住 `_activeDeviceID` 单槽把起飞站挤掉。规范 §3.1 的口径是「同一
    // deviceID 指令方向同一时刻只有一个发送端（**发起任务的那个 QGC**）」。
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C0Fu;   // bit24=0，满足签名位约束（规范 §1.4）

    // ---- QML 可达性：机械判据（不含在本用例的语义格里，但它钉的是同一件事的前提）----
    // `setInitiatorDevices` 是站点视图（QML）**唯一**的起/终维入口。它若被写成普通成员
    // 函数，QML 调用是**运行时** TypeError——Qt 构建不报、C++ 测试也不报（同 `addLinkedDevice`
    // 头文件里那段）。判据取 moc 生成的方法索引：`Q_INVOKABLE` 与否是它的直接后果。
    const QMetaObject* const mo = crypto->metaObject();
    QVERIFY(mo->indexOfMethod("setInitiatorDevices(QVariantList)") >= 0);
    // ‼️ 阴性对照：不存在的名字必须查不到。少了这一条，本判据在"moc 元对象整体没生成"
    //    的实现下也会恒真（记忆：探针须先拿已知取值标定）。
    QVERIFY(mo->indexOfMethod("noSuchMethodForProbeCalibration()") < 0);

    crypto->returnToStandby();
    crypto->resetReplay(deviceID);
    crypto->deviceKeyManager()->cacheKey(deviceID, testKey());

    // ---- 格 0：起/终维**尚未推送** ⇒ 退回旧形态（责任方即可建链）----
    // `setResponsibleParty` 是会话边界，它同时作废起/终维（与它作废监控清单同一处、同一
    // 理由）。单机模式（本地密钥源）与所有不跑站点视图的部署靠的就是这一格行为不变。
    // ‼️ 本格**必须自己先造出「起/终维已生效」的状态再撤**，否则它钉不住会话边界：
    //    进入本格时 `_initiatorScopeValid` **本来**就是 false（`init()` 每格都调
    //    `setResponsibleParty`）⇒ 把 `setResponsibleParty` 里那两行复位**删掉**，本格
    //    照样绿——它钉住的会退化成 `isInitiatorFor` 的 fail-open 分支，而不是"会话边界
    //    作废起/终维"。写法照同文件 `_testMonitorListInvalidatedAtSessionBoundary`：
    //    先正面断言"已生效"，再撤，再断言"退回旧形态"。
    crypto->setResponsibleParty(true);
    crypto->setInitiatorDevices(QVariantList{});
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);  // 已生效：名单空 ⇒ 全拒
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);
    crypto->setResponsibleParty(true);                            // 会话边界：无条件复位
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), deviceID);

    // ---- 格 1：起/终维已推送、本端**不是**它的起飞站 ⇒ 停在 Standby ----
    // ⚠️ 本格**刻意不预期任何日志**：本闸与责任方闸同处一个函数、同一频率（每条待命心跳
    //    1 Hz 各调一次），拒绝路径同样是静默的。若将来有人在这里加日志，strict mode 会以
    //    "未预期日志"立刻红——正是我们要的。
    // ⚠️ 密钥**已就绪**（上面 cacheKey）是本判据有效的前提：否则"没进 Active"会有一个
    //    替代解释（取不到密钥），本格在闸缺失时也可能绿（假绿）。
    crypto->returnToStandby();
    crypto->setInitiatorDevices(QVariantList{});
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);

    // ---- 格 2（阳性对照）：把同一架标为「本端起飞的飞机」⇒ 同一次调用即建链 ----
    // ‼️ 没有这一格，格 1 在"闸被写成恒假"的实现下**同样绿**——它只证明"拒绝了"，
    //    不证明"拒绝的是该拒绝的那一架"。
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(deviceID) });
    crypto->beginLinking(deviceID);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), deviceID);

    // ---- 格 2b：**每轮整体重推**同一份名单 ⇒ Active 必须纹丝不动 ----
    // ‼️ 本格是「名单必须每轮整体重推」这条口径在 C++ 侧的**唯一**判据。缺它，该口径的
    //    核心失效模式无人拦：把 `revokeActiveLink` 误写成 `(_state != State::Standby)`
    //    （丢掉 `!parsed.contains(_activeDeviceID)`），其余四格**逐格照样全绿**——它们
    //    没有一格处在「Active **且本机仍在名单内**」这个状态下调 `setInitiatorDevices`。
    //    真实后果是致命的：站点视图每 2 s 重推一次（`OpsShell.qml` 的 `_fetchOverview`）
    //    ⇒ 链路每 2 s 被 `returnToStandby()` 撕一次 ⇒ **站点永远持链不超过 2 s**。
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(deviceID) });
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), deviceID);

    // ---- 格 3：任务改由别站起飞 ⇒ 本端**当场**让出上行权 ----
    // 闸只在 beginLinking 入口检查一次（同 `_testBeginLinkingRequiresResponsibleParty`
    // 的格 4）：集合里被移走若不撤销 Active 链路，本机会继续以当前 Active 加密外发，
    // 与新起飞站的 QGC 争同一 deviceID 的上行奇数序列。
    crypto->setInitiatorDevices(QVariantList{});
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);

    // 清理（单例 + 全局 lastNonce + key cache 均持久，避免污染同进程其他测试）
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(deviceID);
    crypto->resetReplay(deviceID);
}

void CryptoTest::_testVtolMessages()
{
    // 1) CRC_EXTRA：必须与 pymavlink message_checksum 一致（算法已用 HEARTBEAT=50 校验）。
    //    旧值为占位 255/254/255/63，会导致加密帧 CRC 与接收端不符。
    uint8_t crc = 0;
    QVERIFY(mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_WEATHER_FORECAST, &crc));
    QCOMPARE(crc, static_cast<uint8_t>(152));
    QVERIFY(mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_ALTERNATE_LANDING, &crc));
    QCOMPARE(crc, static_cast<uint8_t>(84));
    QVERIFY(mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_SENSOR_CTRL, &crc));
    QCOMPARE(crc, static_cast<uint8_t>(78));
    QVERIFY(mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_VIDEO_CTRL, &crc));
    QCOMPARE(crc, static_cast<uint8_t>(22));
    // 非 VTOL 消息 → 返回 false（调用方回退 mavlink_get_crc_extra）
    QVERIFY(!mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_HEARTBEAT, &crc));

    // 2) 字段排序：MAVLink 要求类型大小降序（pymavlink 强制），offsetof 反映 wire 布局。
    //    旧 struct 把 uint8 组排在 uint16 组之前，导致与接收端逐字节错位。
    QCOMPARE(offsetof(mavlink_weather_forecast_t, wind_speed), size_t(20));
    QCOMPARE(offsetof(mavlink_weather_forecast_t, weather_type), size_t(30));
    QCOMPARE(offsetof(mavlink_alternate_landing_t, distance_from_current), size_t(12));
    QCOMPARE(offsetof(mavlink_alternate_landing_t, runway_length), size_t(16));
    QCOMPARE(offsetof(mavlink_alternate_landing_t, site_id), size_t(20));
    QCOMPARE(offsetof(mavlink_alternate_landing_t, site_type), size_t(36));
    QCOMPARE(offsetof(mavlink_video_ctrl_t, resolution_w), size_t(0));
    QCOMPARE(offsetof(mavlink_video_ctrl_t, target_system), size_t(6));
    QCOMPARE(offsetof(mavlink_video_ctrl_t, codec), size_t(11));

    // 3) pack → decode 往返（字段映射一致性）。
    mavlink_message_t msg{};

    mavlink_msg_weather_forecast_pack(0x01, 0x02, &msg, 10000000, 20000000, 30000, 111, 222, 3, 2, 80, 1500, 27000, 250,
                                      1200, 5000, "sunny");
    mavlink_weather_forecast_t wf{};
    mavlink_msg_weather_forecast_decode(&msg, &wf);
    QCOMPARE(wf.latitude, static_cast<int32_t>(10000000));
    QCOMPARE(wf.longitude, static_cast<int32_t>(20000000));
    QCOMPARE(wf.altitude, static_cast<int32_t>(30000));
    QCOMPARE(wf.valid_from, static_cast<uint32_t>(111));
    QCOMPARE(wf.valid_to, static_cast<uint32_t>(222));
    QCOMPARE(wf.weather_type, static_cast<uint8_t>(3));
    QCOMPARE(wf.severity, static_cast<uint8_t>(2));
    QCOMPARE(wf.confidence, static_cast<uint8_t>(80));
    QCOMPARE(wf.wind_speed, static_cast<uint16_t>(1500));
    QCOMPARE(wf.wind_direction, static_cast<uint16_t>(27000));
    QCOMPARE(wf.temperature, static_cast<int16_t>(250));
    QCOMPARE(wf.rainfall, static_cast<uint16_t>(1200));
    QCOMPARE(wf.visibility, static_cast<uint16_t>(5000));
    QCOMPARE(QByteArray(wf.description, 5), QByteArray("sunny"));

    mavlink_msg_alternate_landing_pack(0x01, 0x02, &msg, "SITE01", 10000000, 20000000, 30000, 1, 2, 500, 9000, 3, 7500,
                                       "field");
    mavlink_alternate_landing_t al{};
    mavlink_msg_alternate_landing_decode(&msg, &al);
    QCOMPARE(al.latitude, static_cast<int32_t>(10000000));
    QCOMPARE(al.longitude, static_cast<int32_t>(20000000));
    QCOMPARE(al.altitude, static_cast<int32_t>(30000));
    QCOMPARE(al.site_type, static_cast<uint8_t>(1));
    QCOMPARE(al.priority, static_cast<uint8_t>(2));
    QCOMPARE(al.runway_length, static_cast<uint16_t>(500));
    QCOMPARE(al.runway_heading, static_cast<uint16_t>(9000));
    QCOMPARE(al.surface_condition, static_cast<uint8_t>(3));
    QCOMPARE(al.distance_from_current, static_cast<uint32_t>(7500));
    QCOMPARE(QByteArray(al.site_id, 6), QByteArray("SITE01"));
    QCOMPARE(QByteArray(al.description, 5), QByteArray("field"));

    mavlink_msg_sensor_ctrl_pack(0x01, 0x02, &msg, 10, 20, 3, 1);
    mavlink_sensor_ctrl_t sc{};
    mavlink_msg_sensor_ctrl_decode(&msg, &sc);
    QCOMPARE(sc.target_system, static_cast<uint8_t>(10));
    QCOMPARE(sc.target_component, static_cast<uint8_t>(20));
    QCOMPARE(sc.sensor_id, static_cast<uint8_t>(3));
    QCOMPARE(sc.command, static_cast<uint8_t>(1));

    mavlink_msg_video_ctrl_pack(0x01, 0x02, &msg, 10, 20, 5, 1, 1920, 1080, 30, 4000, "h264");
    mavlink_video_ctrl_t vc{};
    mavlink_msg_video_ctrl_decode(&msg, &vc);
    QCOMPARE(vc.target_system, static_cast<uint8_t>(10));
    QCOMPARE(vc.target_component, static_cast<uint8_t>(20));
    QCOMPARE(vc.camera_id, static_cast<uint8_t>(5));
    QCOMPARE(vc.command, static_cast<uint8_t>(1));
    QCOMPARE(vc.resolution_w, static_cast<uint16_t>(1920));
    QCOMPARE(vc.resolution_h, static_cast<uint16_t>(1080));
    QCOMPARE(vc.framerate, static_cast<uint8_t>(30));
    QCOMPARE(vc.bitrate_kbps, static_cast<uint16_t>(4000));
    QCOMPARE(QByteArray(vc.codec, 4), QByteArray("h264"));

    // 4) 80009 EMERGENCY_LANDING_CMD：同样手写（无生成器兜底），CRC/偏移/往返都要钉死。
    //    CRC_EXTRA=245、LEN=36 由 pymavlink message_checksum 独立复算（现有 4 条已标定）。
    QVERIFY(mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD, &crc));
    QCOMPARE(crc, static_cast<uint8_t>(245));
    QCOMPARE(sizeof(mavlink_emergency_landing_cmd_t), size_t(36));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, latitude), size_t(0));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, longitude), size_t(4));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, altitude), size_t(8));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, timestamp), size_t(12));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, task_no), size_t(16));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, reason), size_t(32));
    QCOMPARE(offsetof(mavlink_emergency_landing_cmd_t, reserved), size_t(33));

    // ‼️ task_no 必须传**定长 16 字节**缓冲：pack 内是 memcpy(...,16)，传字面量会越界读。
    char taskNo[MAVLINK_MSG_EMERGENCY_LANDING_CMD_FIELD_TASK_NO_LEN] = "T-20261108";
    mavlink_msg_emergency_landing_cmd_pack(0x01, 0x01, &msg, 391234567, 1169876543, 12345, 1700000000u,
                                           taskNo, 1);
    mavlink_emergency_landing_cmd_t el{};
    mavlink_msg_emergency_landing_cmd_decode(&msg, &el);
    QCOMPARE(el.latitude, static_cast<int32_t>(391234567));
    QCOMPARE(el.longitude, static_cast<int32_t>(1169876543));
    QCOMPARE(el.altitude, static_cast<int32_t>(12345));
    QCOMPARE(el.timestamp, static_cast<uint32_t>(1700000000));
    QCOMPARE(el.reason, static_cast<uint8_t>(1));
    QCOMPARE(QByteArray(el.task_no, 16), QByteArray("T-20261108").leftJustified(16, '\0'));

    // 尾部 reserved 全 0 ⇒ MAVLink v2 裁到 33 字节（标准行为；接收端按 LEN=36 补零）。
    QCOMPARE(msg.len, static_cast<uint8_t>(33));

    // wire 布局钉死：这份十六进制是 pymavlink 按同一字段定义独立打包的结果（seq 不影响 payload）。
    // 与它逐字节相等 ⇒ 上位机按 vtol_safety.xml 解析时不会错位。
    QCOMPARE(QByteArray(reinterpret_cast<const char*>(_MAV_PAYLOAD(&msg)), msg.len).toHex(),
             QByteArray("07c451173fe6ba453930000000f15365542d323032363131303800000000000001"));

    // 帧 CRC 自洽：序列化后的帧尾 CRC == 按 (帧头余部 + payload + crc_extra=245) 重算的值。
    // ⚠️ 不能硬编码 checksum —— `mavlink_finalize_message` 的 seq 在全进程内递增，
    //    同函数前面已 pack 过 4 条消息，到这里 seq 不为 0。
    uint8_t sentBuf[MAVLINK_MAX_PACKET_LEN];
    const int sentLen = mavlink_msg_to_send_buffer(sentBuf, &msg);
    QVERIFY(sentLen > 0);
    const QByteArray sent(reinterpret_cast<const char*>(sentBuf), sentLen);
    const uint16_t frameTail =
        static_cast<uint16_t>(static_cast<uint8_t>(sent.at(sentLen - 2)))
        | static_cast<uint16_t>(static_cast<uint8_t>(sent.at(sentLen - 1)) << 8);
    QCOMPARE(frameTail, frameCrc(sent, MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_CRC));
}

void CryptoTest::_testQgcRegistration()
{
    // CRC_EXTRA 助手：80005 应命中 138
    uint8_t crc = 0;
    QVERIFY(mavlink_msg_vtol_crc_extra(MAVLINK_MSG_ID_QGC_REGISTRATION, &crc));
    QCOMPARE(crc, static_cast<uint8_t>(138));

    // pack：帧头 deviceID 拆分（10000 → sysid=39, compid=16），变长 len，CRC 与序列化一致
    mavlink_message_t msg{};
    // 1 个 deviceID = 0x00410C31（大端表示最低字节非 0，不会被裁剪——测试精确 len）
    const uint8_t deviceBytes[4] = { 0x00, 0x41, 0x0C, 0x31 };
    const uint16_t len = mavlink_msg_qgc_registration_pack(QGC_REGISTRATION_DEVICE_ID_DEFAULT, &msg,
                                                           deviceBytes, 1);
    QVERIFY(len != 0);

    // 帧头 deviceID = 10000 = 0x00002710 → sysid=0x27(39), compid=0x10(16)
    QCOMPARE(msg.sysid, static_cast<uint8_t>(39));
    QCOMPARE(msg.compid, static_cast<uint8_t>(16));
    QCOMPARE(msg.incompat_flags, static_cast<uint8_t>(0));
    QCOMPARE(msg.compat_flags, static_cast<uint8_t>(0));
    QCOMPARE(msg.msgid, static_cast<uint32_t>(80005));

    // 变长 len = 1 + 1×4 = 5（deviceID 最低字节 0x31 非 0，不裁剪）
    QCOMPARE(msg.len, static_cast<uint8_t>(5));
    // payload[0] = deviceID_num
    QCOMPARE(_MAV_PAYLOAD(&msg)[0], static_cast<uint8_t>(1));
    // checksum：用 pymavlink x25crc 数学验证（帧头 9 字节 + payload + crc_extra=138）
    QCOMPARE(msg.checksum, static_cast<uint16_t>(0xF55D));

    // 序列化：确认帧字节布局正确（len 精确、帧头 deviceID 拆分正确、CRC 与 len 一致）
    uint8_t buf[MAVLINK_MAX_PACKET_LEN];
    const int bufLen = mavlink_msg_to_send_buffer(buf, &msg);
    QVERIFY(bufLen > 0);

    // 帧头：magic=0xFD, len=5, incompat=0, compat=0, seq=0, sysid=39, compid=16
    QCOMPARE(buf[0], static_cast<uint8_t>(0xFD));
    QCOMPARE(buf[1], static_cast<uint8_t>(5));
    QCOMPARE(buf[2], static_cast<uint8_t>(0));
    QCOMPARE(buf[3], static_cast<uint8_t>(0));
    QCOMPARE(buf[5], static_cast<uint8_t>(39));
    QCOMPARE(buf[6], static_cast<uint8_t>(16));

    // C1 裁剪场景：deviceID 最低字节为 0（0x27100000）→ 尾部零被裁，len=3，
    // pack 必须按裁剪后 len 算 CRC（否则线上 CRC 与接收端不一致）。
    const uint8_t zeroLowBytes[4] = { 0x27, 0x10, 0x00, 0x00 };
    mavlink_message_t msg2{};
    const uint16_t len2 = mavlink_msg_qgc_registration_pack(QGC_REGISTRATION_DEVICE_ID_DEFAULT, &msg2, zeroLowBytes, 1);
    QVERIFY(len2 != 0);
    QCOMPARE(msg2.len, static_cast<uint8_t>(3));          // 1 + 4 - 2（尾部两个 0 被裁）
    QCOMPARE(msg2.checksum, static_cast<uint16_t>(0xCD74)); // 按 len=3 算的完整 CRC
}

void CryptoTest::_testInjectLocalKey()
{
    // 用 QTemporaryFile（自动带 PID/随机后缀，避免并行测试冲突）写 32 字节测试密钥，
    // 验证 injectLocalKeyFromFile 的成功与失败路径。
    CryptoController* const crypto = CryptoController::instance();

    // --- 成功路径：32 字节文件 → 注入 → 命中 ---
    QTemporaryFile file(QStringLiteral("qgc_test_mavlink_key_XXXXXX.bin"));
    QVERIFY(file.open());
    const Key testK = testKey();
    QCOMPARE(file.write(reinterpret_cast<const char*>(testK.data()), static_cast<qint64>(testK.size())),
             static_cast<qint64>(testK.size()));
    file.close();

    QVERIFY(crypto->injectLocalKeyFromFile(file.fileName(), 1));
    Key outKey{};
    QVERIFY(crypto->deviceKeyManager()->keyForDevice(1, outKey));
    QVERIFY(outKey == testK);
    crypto->deviceKeyManager()->removeKey(1);

    // --- 失败路径 1：长度错误（31 字节）---
    QTemporaryFile shortFile(QStringLiteral("qgc_test_mavlink_key_short_XXXXXX.bin"));
    QVERIFY(shortFile.open());
    QCOMPARE(shortFile.write(reinterpret_cast<const char*>(testK.data()), static_cast<qint64>(testK.size() - 1)),
             static_cast<qint64>(testK.size() - 1));
    shortFile.close();
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression(QStringLiteral("key file size")));
    QVERIFY(!crypto->injectLocalKeyFromFile(shortFile.fileName(), 1));
    verifyExpectedLogMessage();
    QVERIFY(!crypto->deviceKeyManager()->hasKey(1));

    // --- 失败路径 2：非法 deviceID（0 与 bit24 置位）---
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression(QStringLiteral("invalid deviceID 0")));
    QVERIFY(!crypto->injectLocalKeyFromFile(file.fileName(), 0));
    verifyExpectedLogMessage();
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression(QStringLiteral("invalid deviceID 16777216")));
    QVERIFY(!crypto->injectLocalKeyFromFile(file.fileName(), 0x01000000u));
    verifyExpectedLogMessage();

    // --- 失败路径 3：文件不存在 ---
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression(QStringLiteral("cannot open")));
    QVERIFY(!crypto->injectLocalKeyFromFile(QStringLiteral("/nonexistent/mavlink_key.bin"), 1));
    verifyExpectedLogMessage();

    // QTemporaryFile 析构自动清理
}

void CryptoTest::_testCryptoLinkLogger()
{
    // 80005 明文登记心跳帧：帧头 deviceID=10000（GCS 段），payload=2 个 PX4 deviceID（10000001/10000002）
    const uint8_t regFrame[] = {
        0xFD, 0x09, 0x00, 0x00, 0x00, 0x27, 0x10, 0x85, 0x38, 0x01, // header：len=9 deviceID=10000 msgid=80005(0x13885)
        0x02, 0x00, 0x98, 0x96, 0x81, 0x00, 0x98, 0x96, 0x82,         // payload：num=2, deviceID 集合
        0x00, 0x00,                                                  // crc
    };
    // 加密帧：deviceID=66051(0x00010203)，counter=123，msgid=33，payload=28（8 counter + 20 密文/tag）
    const uint8_t encFrame[] = {
        0xFD, 0x1C, 0x00, 0x01, 0x00, 0x02, 0x03, 0x21, 0x00, 0x00, // len=28 deviceID=66051 msgid=33
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7B,              // counter=123（8B 大端）
        0xAA, 0xBB, 0xCC, 0xDD, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66,  // 密文(4)+tag(16)
        0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00,
        0x00, 0x00,                                                  // crc
    };
    // 解密后的明文 GLOBAL_POSITION_INT 帧（msgid=33，类型降序布局）：lat=31.2345678 lon=121.4567890 alt=50m
    // lat=312345678=0x129e044e 小端 4E 04 9E 12；lon=1214567890=0x4864d5d2 小端 D2 D5 64 48
    const uint8_t plainPos[] = {
        0xFD, 0x1C, 0x00, 0x00, 0x00, 0x98, 0x81, 0x21, 0x00, 0x00, // len=28 msgid=33
        0x00, 0x00, 0x00, 0x00, 0x4E, 0x04, 0x9E, 0x12, 0xD2, 0xD5, // time_boot_ms=0, lat=312345678, lon=1214567890
        0x64, 0x48, 0x50, 0xC3, 0x00, 0x00, 0x40, 0x9C, 0x00, 0x00, // alt=50000, relative_alt=40000
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,             // vx,vy,vz,hdg=0
        0x00, 0x00,                                                  // crc
    };

    // 纯解析逻辑无条件可测（宏关闭时解析函数仍编译，见 CryptoLinkLogger.cc）
    QCOMPARE(MAVLinkCrypto::CryptoLinkLogger::deviceIDFromFrameBytes(
                 reinterpret_cast<const char*>(regFrame), static_cast<int>(sizeof(regFrame))),
             10000u);
    QCOMPARE(MAVLinkCrypto::CryptoLinkLogger::parseRegistrationPayload(
                 reinterpret_cast<const char*>(regFrame), static_cast<int>(sizeof(regFrame))),
             QStringLiteral("10000001,10000002"));

    // 文件写入验证需 enabled()（宏 OFF 或 /tmp 打开失败则跳过）
    if (!MAVLinkCrypto::CryptoLinkLogger::enabled()) {
        QSKIP("文件日志未启用（QGC_CRYPTO_LINK_LOG OFF 或 /tmp 打开失败），跳过文件写入断言");
        return;
    }

    // 记录发出（QGC）80005 + 收到（PX4）加密帧（明文=解密后的 GLOBAL_POSITION_INT，验证密文解开成可读字段）
    MAVLinkCrypto::CryptoLinkLogger::instance()->logOutgoing(
        80005, 10000, false, reinterpret_cast<const char*>(regFrame), static_cast<int>(sizeof(regFrame)),
        nullptr, 0, true);
    MAVLinkCrypto::CryptoLinkLogger::instance()->logIncoming(
        33, 66051, true, reinterpret_cast<const char*>(encFrame), static_cast<int>(sizeof(encFrame)),
        reinterpret_cast<const char*>(plainPos), static_cast<int>(sizeof(plainPos)), true);

    // 读日志文件，断言最后两行格式与内容（logger 单例序号持续递增，不校验具体序号值）
    QFile f(QStringLiteral("/tmp/qgc_crypto_link.log"));
    QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QList<QByteArray> lines = f.readAll().split('\n');
    f.close();
    QVERIFY2(lines.size() >= 3, "日志文件应有至少两条记录");
    const QString lineReg  = QString::fromUtf8(lines[lines.size() - 3]);
    const QString lineEnc  = QString::fromUtf8(lines[lines.size() - 2]);
    // 80005：... QGC A 80005 10000 M S QGC登记心跳 9 10000001,10000002
    QVERIFY2(lineReg.contains(QStringLiteral("QGC")) && lineReg.contains(QStringLiteral("80005")) &&
                 lineReg.contains(QStringLiteral("10000001,10000002")),
             qPrintable(QStringLiteral("80005 行格式异常: %1").arg(lineReg)));
    // 加密帧：... PX4 A 33 66051 C S 位置遥测 28 counter=123 lat=31.2345678,lon=121.4567890,alt=50.0m
    QVERIFY2(lineEnc.contains(QStringLiteral("PX4")) && lineEnc.contains(QStringLiteral("66051")) &&
                 lineEnc.contains(QStringLiteral("counter=123")) &&
                 lineEnc.contains(QStringLiteral("lat=31.2345678")) &&
                 lineEnc.contains(QStringLiteral("lon=121.4567890")),
             qPrintable(QStringLiteral("加密帧行格式异常: %1").arg(lineEnc)));
}

void CryptoTest::_testHeartbeatExt()
{
    using namespace MAVLinkCrypto;

    // --- 往返：加密（block=121）→ 解密 → 解析 EXT(84B) ---
    // （makeExtBytes/makeExtFrame 为文件级辅助，供本方法与注入层测试复用）
    const Key key = testKey();
    const DeviceID deviceID = 66051u; // 0x00010203，PX4 段
    const uint64_t counter = 1000;    // 下行偶数
    const uint8_t crcExtra = heartbeatCrcExtra();

    // 12 个基段参数 + 9 个 60824.0 字段 + 8 个 60825.0 字段
    // （gpsUtcUs, health, load, gnssErrors, gnssStates, vibXy, vibZFlags, resv0）
    const QByteArray extFrame = makeExtFrame(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                                             12345, 4321, 5678, 1, 4, 3, -5, 20, 0x03,
                                             1700000000123456ULL, 0x7FFFFFFFu, 42, 0x03,
                                             0b10'11'01'00, 0b1'0'101'011, 0b0001'1110, 0xAB);
    uint8_t encBuffer[MAVLINK_MAX_PACKET_LEN + 32];
    int encLen = 0;
    QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(extFrame.constData()), extFrame.size(), crcExtra,
                         deviceID, counter, key, encBuffer, &encLen));
    // block = counter(8) + ciphertext(4+9+84=97) + tag(16) = 121
    QCOMPARE(encBuffer[1], static_cast<uint8_t>(121));
    QCOMPARE(counterFromFrame(encBuffer), counter);

    uint8_t plainOut[MAVLINK_MAX_PACKET_LEN];
    DeviceID boundDev = 0;
    uint64_t boundCounter = 0;
    int plainOutLen = 0;
    QVERIFY(decryptFrame(encBuffer, encLen, crcExtra, key, &boundDev, &boundCounter, plainOut, &plainOutLen));
    QCOMPARE(boundDev, deviceID);
    QCOMPARE(plainOut[1], static_cast<uint8_t>(93)); // HEARTBEAT(9) + EXT(84)
    QCOMPARE(plainOutLen, extFrame.size());

    HeartbeatExt ext;
    QVERIFY(parseHeartbeatExtFromFrame(0, plainOut, plainOutLen, &ext));
    QCOMPARE(ext.lat, static_cast<int32_t>(312345678));
    QCOMPARE(ext.lon, static_cast<int32_t>(1214567890));
    QCOMPARE(ext.alt, static_cast<int32_t>(50000));
    QCOMPARE(ext.vx, static_cast<int16_t>(100));
    QCOMPARE(ext.vy, static_cast<int16_t>(200));
    QCOMPARE(ext.vz, static_cast<int16_t>(-50));
    QCOMPARE(ext.roll, 0.1f);
    QCOMPARE(ext.pitch, -0.2f);
    QCOMPARE(ext.yaw, 0.3f);
    QCOMPARE(ext.fixType, static_cast<uint8_t>(3));
    QCOMPARE(ext.satellitesUsed, static_cast<uint8_t>(12));
    QCOMPARE(ext.voltage, static_cast<uint16_t>(11100));
    QCOMPARE(ext.remaining, static_cast<int8_t>(85));
    QCOMPARE(ext.navState, static_cast<uint8_t>(6));
    QCOMPARE(ext.armingState, static_cast<uint8_t>(1));
    QVERIFY(ext.hasPosition());
    QVERIFY(ext.hasAltitude());
    QVERIFY(ext.hasVelocity());
    QVERIFY(ext.hasBattery());
    // 60824.0 新增字段
    QCOMPARE(ext.timeBootMs, static_cast<uint32_t>(12345));
    QCOMPARE(ext.relAlt, static_cast<int32_t>(4321));
    QCOMPARE(ext.airspeed, static_cast<int16_t>(5678));
    QCOMPARE(ext.airspeedSource, static_cast<uint8_t>(1));
    QCOMPARE(ext.vtolState, static_cast<uint8_t>(4));
    QCOMPARE(ext.landed, static_cast<uint8_t>(3));
    QCOMPARE(ext.current, static_cast<int16_t>(-5));
    QCOMPARE(ext.temperature, static_cast<int16_t>(20));
    QCOMPARE(ext.failsafe, static_cast<uint8_t>(0x03));
    QVERIFY(ext.hasRelativeAltitude());
    QVERIFY(ext.hasCurrent());
    // 60825.0 新增字段
    QVERIFY(ext.hasGpsUtc);
    QVERIFY(ext.hasSystemStatus);
    QVERIFY(ext.hasReserved);
    QCOMPARE(ext.gpsUtcUs, static_cast<uint64_t>(1700000000123456ULL));
    QCOMPARE(ext.sensorsHealth, static_cast<uint32_t>(0x7FFFFFFFu));
    QCOMPARE(ext.loadPct, static_cast<uint8_t>(42));
    QCOMPARE(ext.gnssErrors, static_cast<uint8_t>(0x03));
    QCOMPARE(ext.gnssJam, static_cast<uint8_t>(0));   // 0b00
    QCOMPARE(ext.gnssSpoof, static_cast<uint8_t>(1)); // 0b01
    QCOMPARE(ext.gnssAuth, static_cast<uint8_t>(3));  // 0b11
    QCOMPARE(ext.gnssRaim, static_cast<uint8_t>(2));  // 0b10
    QCOMPARE(ext.vibX, static_cast<uint8_t>(3));
    QCOMPARE(ext.vibY, static_cast<uint8_t>(5));
    QCOMPARE(ext.vibZ, static_cast<uint8_t>(6));
    QCOMPARE(ext.vibClip, static_cast<uint8_t>(0b110)); // Y + Z（线上 clip_y=1, clip_z=1）
    QVERIFY(ext.vibValid);
    QCOMPARE(ext.reserved[0], static_cast<uint8_t>(0xAB));
    // 保留区版本号 0xAB 不是已知版本 ⇒ 推力按「未知」，不得采信 reserved[1]（本例为 0）
    QVERIFY(!ext.hasThrust());
    QCOMPARE(ext.thrustPct, static_cast<uint8_t>(255));

    // 保留区 v1：reserved[0]=1、reserved[1]=35 ⇒ 推力 35%
    const QByteArray thrustFrame = makeThrustExtFrame(1, 35);
    HeartbeatExt thrustExt;
    QVERIFY(parseHeartbeatExtFromFrame(0, reinterpret_cast<const uint8_t*>(thrustFrame.constData()),
                                       thrustFrame.size(), &thrustExt));
    QCOMPARE(thrustExt.reserved[0], static_cast<uint8_t>(1));
    QCOMPARE(thrustExt.reserved[1], static_cast<uint8_t>(35));
    QCOMPARE(thrustExt.thrustPct, static_cast<uint8_t>(35));
    QVERIFY(thrustExt.hasThrust());

    // 版本号未识别（resv0=0）相同位置的字节即使非 0 也不采信——长度（84B）区分不出新老，
    // 只有 reserved[0] 能；这正是「不得因 reserved[0] != 0 就按新协议解析」的反面用例。
    const QByteArray unversionedFrame = makeThrustExtFrame(0, 35);
    HeartbeatExt unversioned;
    QVERIFY(parseHeartbeatExtFromFrame(0, reinterpret_cast<const uint8_t*>(unversionedFrame.constData()),
                                       unversionedFrame.size(), &unversioned));
    QCOMPARE(unversioned.reserved[1], static_cast<uint8_t>(35)); // 原样保留
    QCOMPARE(unversioned.thrustPct, static_cast<uint8_t>(255));
    QVERIFY(!unversioned.hasThrust());

    // --- 哨兵：无效位置/速度/电池须被识别（不得当作 0 坐标 / 0V 真实数据） ---
    const QByteArray sentinelFrame = makeExtFrame(HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32,
                                                  HeartbeatExt::kInvalidInt32,
                                                  HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16,
                                                  HeartbeatExt::kInvalidInt16, 0, 0, 0, -1, 0, 0);
    uint8_t enc2[MAVLINK_MAX_PACKET_LEN + 32];
    int enc2Len = 0;
    QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(sentinelFrame.constData()), sentinelFrame.size(), crcExtra,
                         deviceID, counter + 2, key, enc2, &enc2Len));
    uint8_t plain2[MAVLINK_MAX_PACKET_LEN];
    DeviceID dev2 = 0;
    uint64_t cnt2 = 0;
    int plain2Len = 0;
    QVERIFY(decryptFrame(enc2, enc2Len, crcExtra, key, &dev2, &cnt2, plain2, &plain2Len));
    HeartbeatExt sentinel;
    QVERIFY(parseHeartbeatExtFromFrame(0, plain2, plain2Len, &sentinel));
    QVERIFY(!sentinel.hasPosition());
    QVERIFY(!sentinel.hasAltitude());
    QVERIFY(!sentinel.hasVelocity());
    QVERIFY(!sentinel.hasBattery());

    // 部分有效：lat/lon 有效但 vx 哨兵、电池 remaining=-1 但 voltage>0 → 位置/电池仍有效
    const QByteArray partialFrame = makeExtFrame(312345678, 1214567890, 50000,
                                                 HeartbeatExt::kInvalidInt16, 200, -50, 3, 12, 11100, -1, 6, 1);
    uint8_t enc3[MAVLINK_MAX_PACKET_LEN + 32];
    int enc3Len = 0;
    QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(partialFrame.constData()), partialFrame.size(), crcExtra,
                         deviceID, counter + 4, key, enc3, &enc3Len));
    uint8_t plain3[MAVLINK_MAX_PACKET_LEN];
    DeviceID dev3 = 0;
    uint64_t cnt3 = 0;
    int plain3Len = 0;
    QVERIFY(decryptFrame(enc3, enc3Len, crcExtra, key, &dev3, &cnt3, plain3, &plain3Len));
    HeartbeatExt partial;
    QVERIFY(parseHeartbeatExtFromFrame(0, plain3, plain3Len, &partial));
    QVERIFY(partial.hasPosition());
    QVERIFY(partial.hasAltitude());
    QVERIFY(partial.hasVelocity()); // vy/vz 有效
    QVERIFY(partial.hasBattery());  // voltage>0
    QCOMPARE(partial.remaining, static_cast<int8_t>(-1)); // -1 未知保留

    // --- 兼容：旧版 37B EXT（60822.0）→ 解析前 37B，新字段保持默认哨兵 ---
    {
        QByteArray ext37 = makeExtBytes(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1);
        ext37.resize(HeartbeatExt::kExtBaseSize); // 截断到 37B（模拟旧 PX4 发送）
        const QByteArray hbPayload = makeHeartbeatFrame(0x0C, 0x0D).mid(10, 9);
        const QByteArray frame37 = makeHeartbeatExtFrameFromPayload(hbPayload + ext37); // payload=46（9+37）

        uint8_t enc37[MAVLINK_MAX_PACKET_LEN + 32];
        int enc37Len = 0;
        QVERIFY(encryptFrame(reinterpret_cast<const uint8_t*>(frame37.constData()), frame37.size(), crcExtra,
                             deviceID, counter + 8, key, enc37, &enc37Len));
        uint8_t plain37[MAVLINK_MAX_PACKET_LEN];
        DeviceID dev37 = 0;
        uint64_t cnt37 = 0;
        int plain37Len = 0;
        QVERIFY(decryptFrame(enc37, enc37Len, crcExtra, key, &dev37, &cnt37, plain37, &plain37Len));
        HeartbeatExt ext37out;
        QVERIFY(parseHeartbeatExtFromFrame(0, plain37, plain37Len, &ext37out));
        QCOMPARE(ext37out.lat, static_cast<int32_t>(312345678));  // 基段正常解析
        QCOMPARE(ext37out.remaining, static_cast<int8_t>(85));
        QCOMPARE(ext37out.relAlt, HeartbeatExt::kInvalidInt32);   // 新字段默认哨兵
        QCOMPARE(ext37out.airspeed, HeartbeatExt::kInvalidInt16);
        QCOMPARE(ext37out.airspeedSource, HeartbeatExt::kAirspeedSourceDisabled);
        QCOMPARE(ext37out.current, HeartbeatExt::kInvalidInt16);
        QCOMPARE(ext37out.temperature, HeartbeatExt::kInvalidInt16);
        QVERIFY(!ext37out.hasRelativeAltitude());
        QVERIFY(!ext37out.hasCurrent());
        QVERIFY(!ext37out.hasExtendedFields); // 37B 兼容帧无扩展段
    }

    // --- 兼容：55B EXT（60824.0）→ 60825 段缺失；hasExtendedFields 仍为 true，
    //     但 hasSystemStatus/hasReserved 为 false（不得越界读、不得伪造 system_status） ---
    {
        const QByteArray ext55 = makeExtBytes(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                                              12345, 4321, 5678, 1, 4, 3, -5, 20, 0x03)
                                     .left(HeartbeatExt::kExt60824Size);
        HeartbeatExt e55;
        QVERIFY(parseHeartbeatExt(reinterpret_cast<const uint8_t*>(ext55.constData()), ext55.size(), &e55));
        QVERIFY(e55.hasExtendedFields);
        QVERIFY(!e55.hasGpsUtc);
        QVERIFY(!e55.hasSystemStatus);
        QVERIFY(!e55.hasReserved);
        QCOMPARE(e55.timeBootMs, static_cast<uint32_t>(12345));
        QCOMPARE(e55.vtolState, static_cast<uint8_t>(4));
        QCOMPARE(e55.loadPct, static_cast<uint8_t>(255));       // 缺段保持默认「未知」
        QCOMPARE(e55.sensorsHealth, static_cast<uint32_t>(0));  // 缺段 = 未提供，不是「全故障」
        QVERIFY(!e55.vibValid);
    }

    // --- 分段边界：62/63/72/83/84B 各一格 ---
    // 只测 55/71/84 会放过 off-by-one：`>=63` 写成 `>=62` 会在 62B 帧读 ext[62]；
    // `>=84` 写成 `>=83` 会在 83B 帧 memcpy 越界；`>=72` 写成 `>=73..83` 会让系统状态段整段丢失。
    {
        const QByteArray full = makeExtBytes(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                                              12345, 4321, 5678, 1, 4, 3, -5, 20, 0x03,
                                              1700000000123456ULL, 0x5A5A5A5Au, 42, 0x0A,
                                              0b00'01'10'11, 0b0'0'110'101, 0b0001'1'111, 0xAB);
        struct BoundaryCase {
            int len;
            bool gpsUtc;
            bool systemStatus;
            bool reserved;
        };
        const BoundaryCase cases[] = {
            {62, false, false, false},
            {63, true, false, false},
            {72, true, true, false},
            {83, true, true, false},
            {84, true, true, true},
        };
        for (const BoundaryCase& c : cases) {
            const QByteArray e = full.left(c.len);
            HeartbeatExt parsed;
            QVERIFY2(parseHeartbeatExt(reinterpret_cast<const uint8_t*>(e.constData()), e.size(), &parsed),
                     qPrintable(QStringLiteral("parse len=%1").arg(c.len)));
            QVERIFY2(parsed.hasGpsUtc == c.gpsUtc, qPrintable(QStringLiteral("hasGpsUtc len=%1").arg(c.len)));
            QVERIFY2(parsed.hasSystemStatus == c.systemStatus,
                     qPrintable(QStringLiteral("hasSystemStatus len=%1").arg(c.len)));
            QVERIFY2(parsed.hasReserved == c.reserved, qPrintable(QStringLiteral("hasReserved len=%1").arg(c.len)));
        }
        // 72B 恰含系统状态段：值也要对（不是只把 flag 翻开）
        HeartbeatExt sys72;
        const QByteArray e72 = full.left(72);
        QVERIFY(parseHeartbeatExt(reinterpret_cast<const uint8_t*>(e72.constData()), e72.size(), &sys72));
        QCOMPARE(sys72.sensorsHealth, static_cast<uint32_t>(0x5A5A5A5Au));
        QCOMPARE(sys72.loadPct, static_cast<uint8_t>(42));
        QCOMPARE(sys72.gnssErrors, static_cast<uint8_t>(0x0A));
        QCOMPARE(sys72.vibX, static_cast<uint8_t>(5));
        QCOMPARE(sys72.vibValid, true);
    }

    // --- 明文待命心跳（payload=9B）→ 不解析 EXT ---
    const QByteArray standby = makeHeartbeatFrame(0x0C, 0x0D);
    HeartbeatExt noExt;
    QVERIFY(!parseHeartbeatExtFromFrame(0, reinterpret_cast<const uint8_t*>(standby.constData()), standby.size(), &noExt));
    // 非 HEARTBEAT msgid → 拒绝
    QVERIFY(!parseHeartbeatExtFromFrame(33, reinterpret_cast<const uint8_t*>(extFrame.constData()), extFrame.size(), &noExt));

    // --- 日志格式化：heartbeatExtToText 纯函数断言（不依赖宏/文件）---
    {
        HeartbeatExt logExt;
        logExt.lat = 312345678;
        logExt.lon = 1214567890;
        logExt.alt = 50000;
        logExt.vx = 100;
        logExt.vy = 200;
        logExt.vz = -50;
        logExt.roll = 0.1f;
        logExt.pitch = -0.2f;
        logExt.yaw = 0.3f;
        logExt.fixType = 3;
        logExt.satellitesUsed = 12;
        logExt.voltage = 11100;
        logExt.remaining = 85;
        logExt.navState = 6;
        logExt.armingState = 1;
        // 60824.0 新增字段
        logExt.hasExtendedFields = true; // 日志对 boot/vtol/land/fail 仅在 55B 扩展段存在时显示
        logExt.timeBootMs = 12345;
        logExt.relAlt = 4321;
        logExt.airspeed = 5678;
        logExt.airspeedSource = 1;
        logExt.vtolState = 4;
        logExt.landed = 3;
        logExt.current = -5;
        logExt.temperature = 20;
        logExt.failsafe = 0x03;
        // 60825.0 段
        logExt.hasGpsUtc = true;
        logExt.gpsUtcUs = 1700000000123456ULL;
        logExt.hasSystemStatus = true;
        logExt.sensorsHealth = 0xDEADBEEFu; // 8 位十六进制全宽显示（含高位非 0）
        logExt.loadPct = 42;
        logExt.gnssErrors = 0x05;
        logExt.gnssJam = 3;
        logExt.gnssSpoof = 2;
        logExt.gnssAuth = 1;
        logExt.gnssRaim = 0;
        logExt.vibX = 1;
        logExt.vibY = 7;
        logExt.vibZ = 5;
        logExt.vibClip = 2;
        logExt.vibValid = true;
        logExt.hasReserved = true;
        logExt.reserved[0] = 0xAB;
        const QString text = CryptoLinkLogger::heartbeatExtToText(logExt);
        QVERIFY2(text.contains(QStringLiteral("lat=31.2345678")) && text.contains(QStringLiteral("alt=50.0m")) &&
                     text.contains(QStringLiteral("batt=11100mV/85%")) && text.contains(QStringLiteral("nav=6")) &&
                     text.contains(QStringLiteral("arm=1")) &&
                     text.contains(QStringLiteral("boot=12345")) && text.contains(QStringLiteral("relalt=4.3m")) &&
                     text.contains(QStringLiteral("air=5678")) && text.contains(QStringLiteral("airsrc=1")) &&
                     text.contains(QStringLiteral("vtol=4,land=3")) && text.contains(QStringLiteral("curr=-5")) &&
                     text.contains(QStringLiteral("temp=20")) && text.contains(QStringLiteral("fail=3")) &&
                     text.contains(QStringLiteral("utc=1700000000123456")) &&
                     text.contains(QStringLiteral("health=0xdeadbeef")) && text.contains(QStringLiteral("load=42")) &&
                     text.contains(QStringLiteral("gnsserr=0x05")) && text.contains(QStringLiteral("gnss=3/2/1/0")) &&
                     text.contains(QStringLiteral("vib=1/7/5,clip=2,vibvalid=1")) &&
                     text.contains(QStringLiteral("resv0=171")),
                 qPrintable(QStringLiteral("EXT 日志文本异常: %1").arg(text)));
        // 哨兵 → NA / DIS
        const QString invalidText = CryptoLinkLogger::heartbeatExtToText(HeartbeatExt{});
        QVERIFY2(invalidText.contains(QStringLiteral("lat=NA")) && invalidText.contains(QStringLiteral("alt=NA")) &&
                     invalidText.contains(QStringLiteral("v=NA/NA/NA")) &&
                     invalidText.contains(QStringLiteral("relalt=NA")) && invalidText.contains(QStringLiteral("air=NA")) &&
                     invalidText.contains(QStringLiteral("airsrc=DIS")) && invalidText.contains(QStringLiteral("curr=NA")) &&
                     invalidText.contains(QStringLiteral("temp=NA")),
                 qPrintable(QStringLiteral("EXT 哨兵日志文本异常: %1").arg(invalidText)));
        // 60825.0 段缺失（<63 / <72 / <84）⇒ 整段不出现，不得打印成 utc=0/health=00000000/resv0=0
        QVERIFY2(!invalidText.contains(QStringLiteral(",utc=")) && !invalidText.contains(QStringLiteral(",health=")) &&
                     !invalidText.contains(QStringLiteral(",load=")) && !invalidText.contains(QStringLiteral(",gnss=")) &&
                     !invalidText.contains(QStringLiteral(",vib=")) && !invalidText.contains(QStringLiteral(",resv0=")),
                 qPrintable(QStringLiteral("缺段却打印了 60825 字段: %1").arg(invalidText)));
        // hasGpsUtc + gpsUtcUs==0（有该段但时间不可用）⇒ 显示 NA，而不是 0
        HeartbeatExt utcZero;
        utcZero.hasGpsUtc = true;
        const QString utcZeroText = CryptoLinkLogger::heartbeatExtToText(utcZero);
        QVERIFY2(utcZeroText.contains(QStringLiteral("utc=NA")), qPrintable(utcZeroText));
    }

    // --- 日志文件写入（仅联调宏 QGC_CRYPTO_LINK_LOG 启用时；默认关则跳过） ---
    if (!CryptoLinkLogger::enabled()) {
        QSKIP("文件日志未启用（QGC_CRYPTO_LINK_LOG OFF），跳过文件写入断言");
        return;
    }
    CryptoLinkLogger::instance()->logIncoming(
        0, deviceID, true, reinterpret_cast<const char*>(encBuffer), encLen,
        reinterpret_cast<const char*>(plainOut), plainOutLen, true);
    QFile f(QStringLiteral("/tmp/qgc_crypto_link.log"));
    QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
    const QList<QByteArray> lines = f.readAll().split('\n');
    f.close();
    const QString last = QString::fromUtf8(lines[lines.size() - 2]);
    QVERIFY2(last.contains(QStringLiteral("EXT:")) && last.contains(QStringLiteral("lat=31.2345678")) &&
                 last.contains(QStringLiteral("batt=11100mV/85%")),
             qPrintable(QStringLiteral("加密心跳日志行缺少 EXT 字段: %1").arg(last)));
}

void CryptoTest::_testHeartbeatExtInjection()
{
    using namespace MAVLinkCrypto;

    const Key key = testKey();
    const DeviceID deviceID = 66051u; // 0x00010203 → sys=0x02, comp=0x03
    const uint64_t counter = 1000;

    // --- 有效 EXT(84B) → 9 条遥测：GLOBAL_POSITION_INT / ATTITUDE / GPS_RAW_INT / BATTERY_STATUS
    //     / VFR_HUD / EXTENDED_SYS_STATE / SYS_STATUS / GNSS_INTEGRITY / VIBRATION ---
    const ExtRoundTrip good = roundTripExt(
        makeExtFrame(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                     12345, 4321, 5678, 1, 4, 3, -5, 20, 0x03,
                     1700000000123456ULL, 0x5A5A5A5Au, 42, 0x03,
                     0b10'11'01'00, 0b1'0'101'011, 0b0001'1110, 0xAB),
        key, deviceID, counter);
    QVERIFY(!good.decFrame.isEmpty());
    const QList<mavlink_message_t> goodMsgs = buildHeartbeatExtTelemetry(
        reinterpret_cast<const uint8_t*>(good.decFrame.constData()), good.ext);
    QCOMPARE(goodMsgs.size(), 9);
    QCOMPARE(goodMsgs[0].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GLOBAL_POSITION_INT));
    QCOMPARE(goodMsgs[1].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_ATTITUDE));
    QCOMPARE(goodMsgs[2].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GPS_RAW_INT));
    QCOMPARE(goodMsgs[3].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_BATTERY_STATUS));
    QCOMPARE(goodMsgs[4].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VFR_HUD));
    QCOMPARE(goodMsgs[5].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_EXTENDED_SYS_STATE));
    QCOMPARE(goodMsgs[6].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
    QCOMPARE(goodMsgs[7].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
    QCOMPARE(goodMsgs[8].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));
    // sysid 从解密帧头还原（deviceID 拆分）；compid 归一化（P0-1）。
    // 合成遥测必须与同一帧喂给标准解析器的那份（_feedStandardFrame）**同源**，
    // 否则同一个物理帧在两条消费路径上会带着两个不同的 compid。
    QCOMPARE(goodMsgs[0].sysid, static_cast<uint8_t>(0x02));
    QCOMPARE(goodMsgs[0].compid, kNormalizedComponentID);
    // 字段映射（单位 degE7 / mm / cm/s / mV）
    mavlink_global_position_int_t gpi;
    mavlink_msg_global_position_int_decode(&goodMsgs[0], &gpi);
    QCOMPARE(gpi.lat, static_cast<int32_t>(312345678));
    QCOMPARE(gpi.lon, static_cast<int32_t>(1214567890));
    QCOMPARE(gpi.alt, static_cast<int32_t>(50000));
    QCOMPARE(gpi.vx, static_cast<int16_t>(100));
    QCOMPARE(gpi.relative_alt, static_cast<int32_t>(4321));   // 60824.0 rel_alt 注入
    QCOMPARE(gpi.time_boot_ms, static_cast<uint32_t>(12345)); // 60824.0 飞控时间戳注入
    mavlink_attitude_t att;
    mavlink_msg_attitude_decode(&goodMsgs[1], &att);
    QCOMPARE(att.roll, 0.1f);
    QCOMPARE(att.pitch, -0.2f);
    QCOMPARE(att.yaw, 0.3f);
    mavlink_gps_raw_int_t gps;
    mavlink_msg_gps_raw_int_decode(&goodMsgs[2], &gps);
    QCOMPARE(gps.fix_type, static_cast<uint8_t>(3));
    QCOMPARE(gps.satellites_visible, static_cast<uint8_t>(12));
    mavlink_battery_status_t batt;
    mavlink_msg_battery_status_decode(&goodMsgs[3], &batt);
    QCOMPARE(batt.voltages[0], static_cast<uint16_t>(11100));
    QCOMPARE(batt.battery_remaining, static_cast<int8_t>(85));
    QCOMPARE(batt.current_battery, static_cast<int16_t>(-50)); // 60824.0 current 0.1A×10 → cA
    QCOMPARE(batt.temperature, static_cast<int16_t>(200));     // cdegC（EXT 0.1°C×10：20×0.1°C=2.0°C → 200 cdegC）

    // VFR_HUD：vx/vy → 地速（合成），vz → 爬升（NED 下 vz 向下为正，故取负），airspeed → 空速。
    // 这是 QGC 侧 `groundSpeed`/`airSpeed`/`climbRate` 三个 Fact 的**唯一来源**
    // （`VehicleFactGroup::_handleVfrHud`），不注入则界面恒无值。
    mavlink_vfr_hud_t vfr;
    mavlink_msg_vfr_hud_decode(&goodMsgs[4], &vfr);
    QVERIFY(qAbs(vfr.airspeed - 56.78f) < 0.001f);                       // 5678 cm/s → m/s
    QVERIFY(qAbs(vfr.groundspeed - std::sqrt(100.0 * 100.0 + 200.0 * 200.0) / 100.0) < 0.001f); // cm/s → m/s
    QVERIFY(qAbs(vfr.climb - 0.5f) < 0.001f);                            // -(-50 cm/s) → +0.5 m/s
    QVERIFY(qAbs(vfr.alt - 50.0f) < 0.001f);                             // 50000 mm → 50 m（MSL）
    QCOMPARE(vfr.heading, static_cast<int16_t>(17));                     // yaw 0.3 rad → 17.19° → 17
    // 保留区未启用（本帧 reserved[0]=0xAB 不是已知版本）⇒ throttle 保留 **UINT16_MAX 哨兵**，
    // 不得折成 0：「未知」不是「推力 0」。`_handleVfrHud` 把它折成 int16 -1 → uint16 Fact
    // 4294967295 → OpsShell 按「0–100 之外」显示成 "—"。
    QCOMPARE(vfr.throttle, static_cast<uint16_t>(UINT16_MAX));

    // 保留区 v1（reserved[0]=1、reserved[1]=35）⇒ VFR_HUD.throttle=35 → `Vehicle.throttlePct`
    // → OpsView/RomView 状态栏「推力」。
    const ExtRoundTrip thrustV1 = roundTripExt(makeThrustExtFrame(1, 35), key, deviceID, counter + 100);
    QVERIFY(!thrustV1.decFrame.isEmpty());
    QVERIFY(thrustV1.ext.hasThrust());
    const QList<mavlink_message_t> thrustMsgs = buildHeartbeatExtTelemetry(
        reinterpret_cast<const uint8_t*>(thrustV1.decFrame.constData()), thrustV1.ext);
    bool sawVfr = false;
    for (const mavlink_message_t& m : thrustMsgs) {
        if (m.msgid != MAVLINK_MSG_ID_VFR_HUD) {
            continue;
        }
        mavlink_vfr_hud_t hv{};
        mavlink_msg_vfr_hud_decode(&m, &hv);
        QCOMPARE(hv.throttle, static_cast<uint16_t>(35));
        sawVfr = true;
    }
    QVERIFY2(sawVfr, "VFR_HUD 恒打包，缺了说明注入链断了");

    // EXTENDED_SYS_STATE：一条消息同时驱动 `Vehicle::flying`/`landing`（landed_state）与
    // `vtolInFwdFlight`（vtol_state==MAV_VTOL_STATE_FW），是 VTOL 转换完成的报文判据。
    mavlink_extended_sys_state_t ess;
    mavlink_msg_extended_sys_state_decode(&goodMsgs[5], &ess);
    QCOMPARE(ess.vtol_state, static_cast<uint8_t>(4));   // 与 MAV_VTOL_STATE_FW 1:1（PX4 保证）
    QCOMPARE(ess.landed_state, static_cast<uint8_t>(MAV_LANDED_STATE_ON_GROUND)); // landed 位掩码 bit0=1

    // SYS_STATUS（60825，≥72B）：present/enabled 全 1；health 原样透传（PX4 已补未映射位）；
    // load 是 d‰（EXT 42% → 420）。
    mavlink_sys_status_t sys;
    mavlink_msg_sys_status_decode(&goodMsgs[6], &sys);
    // health 刻意取与 present/enabled **不同**的值：三者同为 0x7FFFFFFF 时，
    // 把 health 实参错接到 present（或反之）本用例仍会全绿。
    QCOMPARE(sys.onboard_control_sensors_present, static_cast<uint32_t>(0x7FFFFFFFu));
    QCOMPARE(sys.onboard_control_sensors_enabled, static_cast<uint32_t>(0x7FFFFFFFu));
    QCOMPARE(sys.onboard_control_sensors_health, static_cast<uint32_t>(0x5A5A5A5Au));
    QCOMPARE(sys.load, static_cast<uint16_t>(420));
    QCOMPARE(sys.voltage_battery, static_cast<uint16_t>(UINT16_MAX));
    QCOMPARE(sys.current_battery, static_cast<int16_t>(-1));
    QCOMPARE(sys.battery_remaining, static_cast<int8_t>(-1));
    // extended 三参必须是 0：置任意位会打开「extended 已使用」语义，而 EXT 不搬运 extended 位
    QCOMPARE(sys.onboard_control_sensors_present_extended, static_cast<uint32_t>(0));
    QCOMPARE(sys.onboard_control_sensors_enabled_extended, static_cast<uint32_t>(0));
    QCOMPARE(sys.onboard_control_sensors_health_extended, static_cast<uint32_t>(0));

    // GNSS_INTEGRITY：id 是 GPS 实例号 0（不是 device_id），四个 quality/hfom/vfom 填哨兵。
    mavlink_gnss_integrity_t gni;
    mavlink_msg_gnss_integrity_decode(&goodMsgs[7], &gni);
    QCOMPARE(gni.id, static_cast<uint8_t>(0));
    QCOMPARE(gni.system_errors, static_cast<uint32_t>(0x03));
    QCOMPARE(gni.jamming_state, static_cast<uint8_t>(0));
    QCOMPARE(gni.spoofing_state, static_cast<uint8_t>(1));
    QCOMPARE(gni.authentication_state, static_cast<uint8_t>(3));
    QCOMPARE(gni.raim_state, static_cast<uint8_t>(2));
    QCOMPARE(gni.raim_hfom, static_cast<uint16_t>(UINT16_MAX));
    QCOMPARE(gni.raim_vfom, static_cast<uint16_t>(UINT16_MAX));
    QCOMPARE(gni.corrections_quality, static_cast<uint8_t>(255));
    QCOMPARE(gni.system_status_summary, static_cast<uint8_t>(255));
    QCOMPARE(gni.gnss_signal_quality, static_cast<uint8_t>(255));
    QCOMPARE(gni.post_processing_quality, static_cast<uint8_t>(255));

    // VIBRATION：档位 → 中位（3→25、5→52.5、6→80）；clipping 一律 0（轴语义无法对应）。
    mavlink_vibration_t vib;
    mavlink_msg_vibration_decode(&goodMsgs[8], &vib);
    QCOMPARE(vib.time_usec, static_cast<uint64_t>(12345) * 1000ULL);
    QCOMPARE(vib.vibration_x, 25.0f);
    QCOMPARE(vib.vibration_y, 52.5f);
    QCOMPARE(vib.vibration_z, 80.0f);
    QCOMPARE(vib.clipping_0, static_cast<uint32_t>(0));
    QCOMPARE(vib.clipping_1, static_cast<uint32_t>(0));
    QCOMPARE(vib.clipping_2, static_cast<uint32_t>(0));

    // --- 位置全哨兵 → GLOBAL/GPS 跳过、无电池数据跳过；但 ATTITUDE 恒发，
    //     VFR_HUD 与 EXTENDED_SYS_STATE 也恒发（两者都不依赖位置） ---
    const ExtRoundTrip sentinelRt = roundTripExt(
        makeExtFrame(HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32,
                     HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16,
                     0, 0, 0, -1, 0, 0),
        key, deviceID, counter + 2);
    QVERIFY(!sentinelRt.decFrame.isEmpty());
    const QList<mavlink_message_t> sentinelMsgs = buildHeartbeatExtTelemetry(
        reinterpret_cast<const uint8_t*>(sentinelRt.decFrame.constData()), sentinelRt.ext);
    QCOMPARE(sentinelMsgs.size(), 6);
    QCOMPARE(sentinelMsgs[0].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_ATTITUDE));
    QCOMPARE(sentinelMsgs[1].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VFR_HUD));
    QCOMPARE(sentinelMsgs[2].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_EXTENDED_SYS_STATE));
    QCOMPARE(sentinelMsgs[3].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
    QCOMPARE(sentinelMsgs[4].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
    QCOMPARE(sentinelMsgs[5].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));

    // --- lat/lon 有效但 alt 哨兵 → GLOBAL/GPS 跳过（避免 0m 假高度），仅 ATTITUDE + BATTERY ---
    const ExtRoundTrip noAltRt = roundTripExt(
        makeExtFrame(312345678, 1214567890, HeartbeatExt::kInvalidInt32, 100, 200, -50, 3, 12, 11100, 85, 6, 1),
        key, deviceID, counter + 4);
    QVERIFY(!noAltRt.decFrame.isEmpty());
    const QList<mavlink_message_t> noAltMsgs = buildHeartbeatExtTelemetry(
        reinterpret_cast<const uint8_t*>(noAltRt.decFrame.constData()), noAltRt.ext);
    QCOMPARE(noAltMsgs.size(), 7);
    QCOMPARE(noAltMsgs[0].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_ATTITUDE));
    QCOMPARE(noAltMsgs[1].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_BATTERY_STATUS));
    QCOMPARE(noAltMsgs[2].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VFR_HUD));
    QCOMPARE(noAltMsgs[3].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_EXTENDED_SYS_STATE));
    QCOMPARE(noAltMsgs[4].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
    QCOMPARE(noAltMsgs[5].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
    QCOMPARE(noAltMsgs[6].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));

    // --- 电池第三分支：voltage=0（未知）但 remaining=50 → 打包 BATTERY，voltages[0]=UINT16_MAX（NaN） ---
    // 位置设哨兵以聚焦电池映射（仅 ATTITUDE + BATTERY 两条）。
    const ExtRoundTrip battOnlyRt = roundTripExt(
        makeExtFrame(HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32,
                     HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16,
                     0, 0, 0, 50, 6, 1),
        key, deviceID, counter + 6);
    QVERIFY(!battOnlyRt.decFrame.isEmpty());
    const QList<mavlink_message_t> battOnlyMsgs = buildHeartbeatExtTelemetry(
        reinterpret_cast<const uint8_t*>(battOnlyRt.decFrame.constData()), battOnlyRt.ext);
    QCOMPARE(battOnlyMsgs.size(), 7);
    QCOMPARE(battOnlyMsgs[0].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_ATTITUDE));
    QCOMPARE(battOnlyMsgs[1].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_BATTERY_STATUS));
    QCOMPARE(battOnlyMsgs[2].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VFR_HUD));
    QCOMPARE(battOnlyMsgs[3].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_EXTENDED_SYS_STATE));
    QCOMPARE(battOnlyMsgs[4].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
    QCOMPARE(battOnlyMsgs[5].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
    QCOMPARE(battOnlyMsgs[6].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));
    mavlink_battery_status_t battOnly;
    mavlink_msg_battery_status_decode(&battOnlyMsgs[1], &battOnly);
    QCOMPARE(battOnly.voltages[0], static_cast<uint16_t>(UINT16_MAX)); // 未知电压 → NaN
    QCOMPARE(battOnly.battery_remaining, static_cast<int8_t>(50));
    // load=255（本帧用默认值）→ SYS_STATUS.load=0；直接乘 10 会得到 2550，断言红
    mavlink_sys_status_t sysLoadUnknown;
    mavlink_msg_sys_status_decode(&battOnlyMsgs[4], &sysLoadUnknown);
    QCOMPARE(sysLoadUnknown.load, static_cast<uint16_t>(0));

    // --- 电流/温度有效但电压未知（voltage=0, remaining=-1）→ BATTERY 仍打包（门控含 hasCurrent/hasTemperature），
    // 电流/温度按 cA/cdegC 注入，电压保持 NaN ---
    const ExtRoundTrip currTempRt = roundTripExt(
        makeExtFrame(HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt32,
                     HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16, HeartbeatExt::kInvalidInt16,
                     0, 0, 0, -1, 6, 1,
                     0, HeartbeatExt::kInvalidInt32, HeartbeatExt::kInvalidInt16, HeartbeatExt::kAirspeedSourceDisabled,
                     0, 0, 35, 255, 0),
        key, deviceID, counter + 8);
    QVERIFY(!currTempRt.decFrame.isEmpty());
    QVERIFY(!currTempRt.ext.hasBattery()); // voltage=0, remaining=-1
    QVERIFY(currTempRt.ext.hasCurrent());
    QVERIFY(currTempRt.ext.hasTemperature());
    const QList<mavlink_message_t> currTempMsgs = buildHeartbeatExtTelemetry(
        reinterpret_cast<const uint8_t*>(currTempRt.decFrame.constData()), currTempRt.ext);
    QCOMPARE(currTempMsgs.size(), 7);  // ATTITUDE + BATTERY（门控含 current/temp，BATTERY 不丢）+ VFR_HUD + EXT_SYS_STATE + 3 条 60825
    QCOMPARE(currTempMsgs[1].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_BATTERY_STATUS));
    QCOMPARE(currTempMsgs[2].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VFR_HUD));
    QCOMPARE(currTempMsgs[3].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_EXTENDED_SYS_STATE));
    QCOMPARE(currTempMsgs[4].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
    QCOMPARE(currTempMsgs[5].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
    QCOMPARE(currTempMsgs[6].msgid, static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));
    mavlink_battery_status_t ctBatt;
    mavlink_msg_battery_status_decode(&currTempMsgs[1], &ctBatt);
    QCOMPARE(ctBatt.voltages[0], static_cast<uint16_t>(UINT16_MAX)); // 电压未知 → NaN
    QCOMPARE(ctBatt.current_battery, static_cast<int16_t>(350));     // 35 0.1A × 10 = 350 cA
    QCOMPARE(ctBatt.temperature, static_cast<int16_t>(2550));        // 255 0.1°C × 10 = 2550 cdegC

    // --- 兼容：55B 帧（60824.0）→ 不产生 60825 的三条伪报文 ---
    // ≥72B 是系统状态段「已提供」的唯一判据；55B 帧若也注入，会把「未提供」的
    // health=0 显示成「全部传感器故障」。
    {
        const QByteArray hbPayload = makeHeartbeatFrame(0x0C, 0x0D).mid(10, 9);
        const QByteArray ext55 = makeExtBytes(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                                              12345, 4321, 5678, 1, 4, 3, -5, 20, 0x03)
                                     .left(HeartbeatExt::kExt60824Size);
        const QByteArray frame55 = makeHeartbeatExtFrameFromPayload(hbPayload + ext55);
        const ExtRoundTrip rt55 = roundTripExt(frame55, key, deviceID, counter + 10);
        QVERIFY(!rt55.decFrame.isEmpty());
        QVERIFY(rt55.ext.hasExtendedFields);
        QVERIFY(!rt55.ext.hasSystemStatus);
        const QList<mavlink_message_t> msgs55 = buildHeartbeatExtTelemetry(
            reinterpret_cast<const uint8_t*>(rt55.decFrame.constData()), rt55.ext);
        QCOMPARE(msgs55.size(), 6); // 6 条基础遥测，无 SYS_STATUS/GNSS_INTEGRITY/VIBRATION
        for (const mavlink_message_t& m : msgs55) {
            QVERIFY(m.msgid != static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
            QVERIFY(m.msgid != static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
            QVERIFY(m.msgid != static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));
        }
    }

    // --- 中间档 71B（有 gps_utc，系统状态段未齐）：hasGpsUtc=true、hasSystemStatus=false ---
    // 两段的门控不同（63 vs 72），只测 55/84 两端会让「用同一个长度判两段」的错误全绿。
    {
        const QByteArray hbPayload = makeHeartbeatFrame(0x0C, 0x0D).mid(10, 9);
        const QByteArray ext71 = makeExtBytes(312345678, 1214567890, 50000, 100, 200, -50, 3, 12, 11100, 85, 6, 1,
                                              12345, 4321, 5678, 1, 4, 3, -5, 20, 0x03,
                                              1700000000123456ULL)
                                    .left(71); // 截掉系统状态段末字节（vib_z_flags）
        const QByteArray frame71 = makeHeartbeatExtFrameFromPayload(hbPayload + ext71);
        const ExtRoundTrip rt71 = roundTripExt(frame71, key, deviceID, counter + 12);
        QVERIFY(!rt71.decFrame.isEmpty());
        QVERIFY(rt71.ext.hasExtendedFields);
        QVERIFY(rt71.ext.hasGpsUtc);
        QCOMPARE(rt71.ext.gpsUtcUs, static_cast<uint64_t>(1700000000123456ULL));
        QVERIFY(!rt71.ext.hasSystemStatus);
        QVERIFY(!rt71.ext.hasReserved);
        const QList<mavlink_message_t> msgs71 = buildHeartbeatExtTelemetry(
            reinterpret_cast<const uint8_t*>(rt71.decFrame.constData()), rt71.ext);
        QCOMPARE(msgs71.size(), 6); // 系统状态段缺 ⇒ 仍是 6 条
        for (const mavlink_message_t& m : msgs71) {
            QVERIFY(m.msgid != static_cast<uint32_t>(MAVLINK_MSG_ID_SYS_STATUS));
            QVERIFY(m.msgid != static_cast<uint32_t>(MAVLINK_MSG_ID_GNSS_INTEGRITY));
            QVERIFY(m.msgid != static_cast<uint32_t>(MAVLINK_MSG_ID_VIBRATION));
        }
    }

    // --- hasBattery 谓词三分支（直接构造结构体） ---
    {
        HeartbeatExt withVolt;
        withVolt.voltage = 11100;
        withVolt.remaining = -1;
        QVERIFY(withVolt.hasBattery());
        HeartbeatExt withRemain;
        withRemain.voltage = 0;
        withRemain.remaining = 50;
        QVERIFY(withRemain.hasBattery());
        HeartbeatExt none;
        none.voltage = 0;
        none.remaining = -1;
        QVERIFY(!none.hasBattery());
    }
}

void CryptoTest::_testNoteDeviceFrame()
{
    // §3.6.1：QGC 必须自己记 per-deviceID 的收帧时刻——不能用服务端的
    // last_heartbeat_at（接引成功后反而停更）或 last_telemetry_at（回答的是
    // 另一个问题："飞机有没有在发"，而非"mavp2p 有没有转给我"）。
    //
    // 三个读数各有判别力，缺一不可：
    //   ① 从未收到 = -1（不是 0——0 会被下游当成"刚刚收到"）
    //   ② 收到后 ≈ 0
    //   ③ 时间在走（读数随时钟增长）——只测 ①② 的话，一个"恒返回 0"的
    //      实现会全绿，而它在生产里的表现是"永不超时"，即整个机制失效
    CryptoController* const crypto = CryptoController::instance();
    const DeviceID deviceID = 0x0A0B0C10u;  // 本用例独占：单例状态跨用例共享

    QCOMPARE(crypto->msSinceLastFrame(deviceID), qint64(-1));

    crypto->noteDeviceFrame(deviceID);
    const qint64 t0 = crypto->msSinceLastFrame(deviceID);
    QVERIFY2(t0 >= 0 && t0 < 100, qPrintable(QStringLiteral("t0=%1").arg(t0)));

    // 等到读数确实随时钟增长（§3.6.1 的判据 ③）。
    // ‼️ 不用 QTest::qWait(<n>)：本仓 Golden Rule 禁止固定延时
    //    （`.pre-commit-config.yaml` 的 check-no-fixed-qwait 钩子、`AGENTS.md` 的 Golden Rule）。
    //    QTRY_* 是「轮询到条件成立，最多等 N ms」，慢机器上比固定睡眠更稳，
    //    而判据本身（读数须 ≥ 50ms）一字未动。
    QTRY_VERIFY_WITH_TIMEOUT(crypto->msSinceLastFrame(deviceID) >= 50, TestTimeout::shortMs());

    // 再次收帧 ⇒ 时间戳被刷新。
    // 变异自证：把 _lastFrameMs.insert 改成"仅当不存在时插入"，此处变红。
    crypto->noteDeviceFrame(deviceID);
    const qint64 t2 = crypto->msSinceLastFrame(deviceID);
    QVERIFY2(t2 < 50, qPrintable(QStringLiteral("t2=%1").arg(t2)));

    // 非法 deviceID 不记账。0 是 kInvalidDeviceID；一条 device_id=0 的登记会在
    // mavp2p 里建出一个无意义的 pair（0x00000000），且没有任何一处会报错（§3.5.2）。
    crypto->noteDeviceFrame(kInvalidDeviceID);
    QCOMPARE(crypto->msSinceLastFrame(kInvalidDeviceID), qint64(-1));
}

void CryptoTest::_testRegistrationFallbackToLinked()
{
    CryptoController* const crypto = CryptoController::instance();

    // 开门发帧会打 "registration sent ..."（QtDebugMsg，strict mode 下算未预期日志）
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    // ‼️ 前提：本进程内还没有任何一份清单生效过。若不成立（有用例被挪到前面，或新增了
    //    更早的用例推过清单），本用例已失去判别力 ⇒ 出声，别静默退化成"什么都没测"。
    QVERIFY2(!crypto->monitorListActiveForTest(),
             "本用例要求 _monitorListActive 仍为 false —— 它必须声明在 _testSetMonitorDevices 之前");

    crypto->returnToStandby();          // 清掉可能残留的 active（它会混进 payload）
    crypto->setRegistrationEnabled(false);

    const DeviceID linked = makeDeviceID(0, 0, 0x91, 0x01);
    QVERIFY(hasValidSignatureBit(linked));
    crypto->addLinkedDevice(linked);

    // 判据必须是帧里**装了什么**：只数条数的话，"回退到 _linkedDevices"与"用了一份空的
    // 生效清单"都是"发了一帧"，区分不了（§3.4）。周期给到 1h ⇒ 用例内不会周期触发。
    crypto->setRegistrationEnabled(true, 3600000);
    QTRY_COMPARE_WITH_TIMEOUT(crypto->lastRegistrationPayloadForTest(),
                              QList<DeviceID>{ linked }, TestTimeout::shortMs());

    crypto->setRegistrationEnabled(false);
    QVERIFY(crypto->removeLinkedDevice(linked));   // 不留 _linkedDevices 给后面的用例
}

void CryptoTest::_testSetMonitorDevices()
{
    CryptoController* const crypto = CryptoController::instance();

    // 缺省阈值 = 编译期默认（§3.6.4：后端不下发时用它兜底）
    QCOMPARE(crypto->frameTimeoutMs(), CryptoController::DEFAULT_FRAME_TIMEOUT_MS);

    const DeviceID a = makeDeviceID(0, 0, 0x31, 0x01);
    const DeviceID b = makeDeviceID(0, 0, 0x31, 0x02);

    // ⚠️ 阈值与清单**同一次**传入。判别力在于"故意选一个不同于默认值的数"——
    //    若这里也传 3000，那么"实现了透传"和"完全没读这个实参"表现完全一致，
    //    这一格会假绿（本项目已记录过的判据失效模式）。
    const QVariantList ids{ static_cast<uint>(a), static_cast<uint>(b) };
    crypto->setMonitorDevices(ids, 9000);
    QCOMPARE(crypto->frameTimeoutMs(), 9000);
    QCOMPARE(crypto->monitorDeviceCount(), 2);

    // 非法条目必须跳过并留下日志，不能默默变成 0：
    // 一条 device_id=0 的登记会在 mavp2p 里建出无意义的 pair，且没有任何一处会报错（§3.5.2）
    //
    // ‼️ withBad 里是**三种**非法形态（"not-a-number" 转不成 uint、0u == kInvalidDeviceID、
    //    bit24 置位的**非零**值 ⇒ hasValidSignatureBit 为假），各产生一条 qCWarning
    //    ⇒ 必须配 **3** 次 expect + verify。
    //    strict mode（UnitTest::cleanup 的 "Unexpected log messages"）会把未消费的日志
    //    判为失败，而 verifyExpectedLogMessage 只消费**一条**。
    // ⚠️ 第三种与前两种走的是**不同的**短路项：它非 0 ⇒ 不会被 `id == kInvalidDeviceID`
    //    拦下，只能靠 `!hasValidSignatureBit(...)` 拦住。删掉该项的变异体会让它悄悄混进
    //    清单，变成一条高字节带签名的登记（mavp2p 侧误判签名）。
    const DeviceID badSig = makeDeviceID(0x01, 0, 0x31, 0x09);   // incompatFlag bit0 = 1 ⇒ bit24 置位
    QVERIFY(!hasValidSignatureBit(badSig));
    QVERIFY(badSig != kInvalidDeviceID);   // 与 0u 那一条是不同的短路项，不是重复
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("setMonitorDevices"));
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("setMonitorDevices"));
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("setMonitorDevices"));
    const QVariantList withBad{ static_cast<uint>(a), QStringLiteral("not-a-number"), 0u,
                                static_cast<uint>(badSig) };
    crypto->setMonitorDevices(withBad, 5000);
    verifyExpectedLogMessage();
    verifyExpectedLogMessage();
    verifyExpectedLogMessage();
    QCOMPARE(crypto->monitorDeviceCount(), 1);   // 只剩 a
    // ‼️ 条数区分不了"剩下的那个是不是 a" ⇒ 补内容断言（同下面那条的理由）。
    QCOMPARE(crypto->monitorDevicesForTest(), QList<DeviceID>{ a });

    // 阈值 ≤ 0 或非法 ⇒ 回落默认，且**不清空清单**（§3.5.4：失败只降灵敏度、不改变方向）
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(b) }, -1);
    QCOMPARE(crypto->frameTimeoutMs(), CryptoController::DEFAULT_FRAME_TIMEOUT_MS);
    QCOMPARE(crypto->monitorDeviceCount(), 1);
    // ‼️ 条数区分不了清单被换成 `{b}` 还是**仍是 `{a}`**（两者都是 1）⇒ 上面那格对
    //    "提前 return 导致清单没被换掉"这类缺陷是假绿。补内容断言。
    QCOMPARE(crypto->monitorDevicesForTest(), QList<DeviceID>{ b });

    // 空清单：条数为 0，但**这份清单是生效的**。
    // §3.5.4 那两支（未登录 / RomView 未打开 ⇒ 回退 `_linkedDevices`）走的是**另一格**：
    // 从未成功推送过清单 ⇒ `monitorListActiveForTest()` 为 false。两格必须在判据上分开——
    // 拿 `monitorDeviceCount() == 0` 兼作"没有清单"的实现，会把"推了一份空清单"与
    // "从没有过清单"撞成一格：签出释出把清单摘空之后，取列表口径翻回 `_linkedDevices` 全体，
    // 刚放走的飞机原地被登记回来，而日志上一切正常。
    // ⚠️ "回退 vs 用空清单"的**判别格**不在这里（本用例没有任何 _linkedDevices 成员，
    //    两种实现发出去的都是空帧）⇒ 在 `_testReleaseDevice()` 的 ④ 段，判据是帧里
    //    **装了什么**（不是发了几帧——两种实现都"发了一帧"）。
    crypto->setMonitorDevices(QVariantList(), 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 0);
    QVERIFY(crypto->monitorListActiveForTest());
}

void CryptoTest::_testRequestAcceleratedRegistration()
{
    CryptoController* const crypto = CryptoController::instance();

    // 观察点是**帧计数**——单测里没有 UDP link，发送本身观察不到。
    // ‼️ 一帧一个 deviceID ⇒ 一轮 N 架 = N 帧。这条判据同时钉住"没有被合并回多 ID 帧"：
    //    集合变 20 架时若退回旧实现（一帧装 16 个 + 一帧装 4 个），计数只会 +2。
    //
    // strict mode 连 QtDebugMsg 都算未预期日志（UnitTest.cc:926/:936）⇒ 每帧都会打一条
    // "registration sent ... no udp link"，条数随设备数变化。逐条 expect 会把用例钉死在
    // 实现常数上，且 verifyExpectedLogMessage 是 FIFO 消费一条、任一条对不上整串就崩
    // ⇒ 对"确定性的 debug 噪音"用整类豁免（先例：MissionManagerTest.cc:37 等）。
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    // ‼️ 必须先启用登记：requestAcceleratedRegistration() 开头的
    //    `if (!registrationEnabled()) return;` 会把全部加速吞掉 ⇒ 所有断言恒真（假绿）。
    //    ⚠️ 启用**自身立即发一帧**（CryptoController.cc 的 setRegistrationEnabled）
    //    ⇒ 本用例一律用**相对增量**断言，绝不写绝对条数。
    //    周期给到 1 小时：用例内绝不可能周期触发，增量只可能来自加速路径。
    crypto->setRegistrationEnabled(true, 3600000);

    const int s0 = crypto->registrationSendCountForTest();

    const DeviceID a = makeDeviceID(0, 0, 0x41, 0x01);
    const DeviceID b = makeDeviceID(0, 0, 0x41, 0x02);

    // 20 个 deviceID：一帧一个 ⇒ **20 帧**。取 20 而不是 ≤16，是为了让"退回多 ID 同帧"
    // 的实现（20 个装不满一帧的旧上限之外还要再切一批）在计数上立刻露馅。
    QList<DeviceID> twentyIds;
    QVariantList twenty;
    for (int i = 0; i < 20; i++) {
        const DeviceID id = makeDeviceID(0, 0, 0x41, static_cast<uint8_t>(i + 1));
        twentyIds.append(id);
        twenty.append(static_cast<uint>(id));
    }

    // ---- ① 集合变化（空 → 20）⇒ 不需要等 10s 周期，20 帧在 ~20ms 内发完 ----
    crypto->setMonitorDevices(twenty, 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 20);
    QCOMPARE(crypto->monitorDevicesForTest(), twentyIds);   // 清单**内容**，条数区分不了 {a} 与 {b}
    // 20 帧落在 t ≈ 0/1/…/19ms，shortMs(1000) 留足余量。
    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s0 + 20, TestTimeout::shortMs());
    // 直接观测"每帧只装一个"：最后一帧的 payload 至多一个元素。
    QVERIFY2(crypto->lastRegistrationPayloadForTest().size() <= 1,
             "一帧装了多个 deviceID ⇒ 又退回多 ID 同帧");

    const int s1 = crypto->registrationSendCountForTest();

    // ---- ② 集合内容不变 ⇒ 不触发（2s 轮询会反复调用本函数）----
    // ‼️ 否定性判据（证明一个窗口内没变化）**不能**用 UnitTest::waitForCondition：
    //    它超时会打 qCWarning(UnitTestLog) << "Timeout waiting for condition"，
    //    strict mode 下自毒、用例反因"多了未预期日志"而失败。裸 QTest::qWaitFor
    //    转事件循环、返回 bool、不打任何日志；也不用 QTest::qWait(<正整数>)（固定延时禁令）。
    crypto->setMonitorDevices(twenty, 3000);
    QVERIFY2(!QTest::qWaitFor([&] { return crypto->registrationSendCountForTest() != s1; },
                              TestTimeout::shortMs()),
             "集合内容不变时 setMonitorDevices 不得触发加速发送");

    // ---- ③ 集合再变（20 → 2）⇒ 2 帧 ----
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) }, 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 2);
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));
    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s1 + 2, TestTimeout::shortMs());

    const int s2 = crypto->registrationSendCountForTest();

    // ---- ④ 96 架 ⇒ 96 帧（一帧一个；不再有批数上限/截断）----
    QVariantList over96;
    for (int i = 0; i < 96; i++) {
        over96.append(static_cast<uint>(makeDeviceID(0, 0, 0x51, static_cast<uint8_t>(i + 1))));
    }
    crypto->setMonitorDevices(over96, 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 96);   // 集合本身不受发送方式影响

    // 96 帧落在 t ≈ 0..95ms；mediumMs 留足余量。
    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s2 + 96, TestTimeout::mediumMs());
    // 再等满一个窗口：只多不少（周期定时器 1h，加速也只排这一轮）。
    // qWaitFor 是 [[nodiscard]]（qtestsupport_core.h），等窗口的返回值无意义 ⇒ 显式丢弃。
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
    QCOMPARE(crypto->registrationSendCountForTest(), s2 + 96);

    // ---- ⑤ 未启用登记 ⇒ 集合变化也不加速（这道门在 requestAcceleratedRegistration
    //      自己身上；`_sendRegistration()` **没有**门，别指望它自检）----
    crypto->setRegistrationEnabled(false);
    const int s3 = crypto->registrationSendCountForTest();
    crypto->setMonitorDevices(QVariantList(), 3000);   // 内容变了（96 → 空）
    QVERIFY2(!QTest::qWaitFor([&] { return crypto->registrationSendCountForTest() != s3; },
                              TestTimeout::shortMs()),
             "未启用登记时 requestAcceleratedRegistration 必须直接返回，不得发送");

    // 清理：清单归零（单例跨用例共享，且下一个用例假定"无清单"）。
    crypto->setMonitorDevices(QVariantList(), 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 0);

    // ---- ⑥ 「有效且不在清单里」的 `_activeDeviceID` 必须进入本轮 ----
    // 清单 16 架 + active 不在清单 ⇒ 本轮 **17 帧**（16 + 1）。
    // 漏掉 active ⇒ 只发 16 帧 ⇒ 本格红（QTRY 等到超时）；那一架正是用户刚选定、
    // 正在建链的目标，漏掉它要等下一个 10s 周期。
    crypto->returnToStandby();
    const DeviceID active = makeDeviceID(0, 0, 0x71, 0x01);
    crypto->deviceKeyManager()->cacheKey(active, testKey());
    crypto->beginLinking(active);   // 密钥已缓存 ⇒ 同步进 Active
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), active);

    crypto->setRegistrationEnabled(true, 3600000);   // 开启自身立即发一帧 ⇒ 用增量断言
    const int s6 = crypto->registrationSendCountForTest();

    QVariantList sixteen;
    for (int i = 0; i < 16; i++) {
        sixteen.append(static_cast<uint>(makeDeviceID(0, 0, 0x71, static_cast<uint8_t>(i + 0x10))));
    }
    crypto->setMonitorDevices(sixteen, 3000);
    // ‼️ 追加只发生在**发送侧**：清单本身仍是 16 条，active 绝不进清单（§3.6.2 的同一约束）。
    QCOMPARE(crypto->monitorDeviceCount(), 16);
    // 17 帧落在 t ≈ 0..16ms。漏掉 active ⇒ 只发 16 帧 ⇒ 本格红（QTRY 等到超时）。
    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s6 + 17, TestTimeout::shortMs());
    // 再等满一个窗口（兜住反方向：别处若多排一轮，本格红）。
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
    QCOMPARE(crypto->registrationSendCountForTest(), s6 + 17);

    // 复位（单例跨用例共享）：active 必须清掉，否则 `_sendRegistration()` 会在**每个**
    // 后续用例里多追加一个 id、污染它们的帧计数基线。顺序同下：先关登记、再清清单。
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    crypto->returnToStandby();
    crypto->deviceKeyManager()->removeKey(active);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);

    // 排空：CryptoController 是**单例**，一帧一个 deviceID、singleShot 链 1ms/帧，
    // 本轮 17 帧 ≈ 17ms 才投递完。不等它们落地就会跑进**下一个测试函数**、污染其
    // sendCount 基线。
    // ⚠️ 用"恒假条件的 qWaitFor"= 等满一个窗口（不用 qWait(正整数)，避免固定延时禁令）。
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
}

// ============================================================================================
// 逐台登记链在途（2026-10-25 补）
//
// 一帧一个 deviceID 之后，一轮 = `_sendRegistration()` 取快照 + 1ms/帧的 singleShot 链。
// 链还没走完时，清单被整份替换、登记被关掉、某架被签出释出都可能发生。这三类事件都
// 只靠 `_sendNextRegistration()` 的**逐帧复核**兜住 —— 改发送侧时这里最容易被无声破坏。
// ============================================================================================
void CryptoTest::_testRegistrationChainFirstFrameIsSynchronous()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    // 公共初态：上一条链若还在跑，会把本用例的计数基线搅乱 ⇒ 先关门清清单、等一个窗口排空。
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());

    crypto->setRegistrationEnabled(true, 3600000);   // 开启自身发一帧（空清单）⇒ 用增量断言
    const int s0 = crypto->registrationSendCountForTest();

    QList<DeviceID> ids;
    QVariantList list;
    for (int i = 0; i < 20; ++i) {
        const DeviceID id = makeDeviceID(0, 0, 0x65, static_cast<uint8_t>(i + 1));
        ids.append(id);
        list.append(static_cast<uint>(id));
    }

    crypto->setMonitorDevices(list, 3000);

    // ‼️ **不转事件循环**：首帧必须是同步发出的，且只装第一台。
    //    整轮在同一调用里发完 ⇒ 这里读到 20；首帧没发（全靠 singleShot）⇒ 这里读到 0。
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);
    QCOMPARE(crypto->lastRegistrationPayloadForTest(), QList<DeviceID>{ ids.first() });

    // 其余 19 帧由链在 ~19ms 内推进完；不多不少。
    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s0 + 20, TestTimeout::shortMs());
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 20);

    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
}

void CryptoTest::_testRegistrationChainReplacedMidFlight()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());

    crypto->setRegistrationEnabled(true, 3600000);
    const int s0 = crypto->registrationSendCountForTest();

    QVariantList twenty;
    for (int i = 0; i < 20; ++i) {
        twenty.append(static_cast<uint>(makeDeviceID(0, 0, 0x62, static_cast<uint8_t>(i + 1))));
    }
    crypto->setMonitorDevices(twenty, 3000);
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);   // 首帧同步

    // 链在途（pos=1，剩余 19 项）时整份替换成 2 台。
    const DeviceID a = makeDeviceID(0, 0, 0x62, 0xA1);
    const DeviceID b = makeDeviceID(0, 0, 0x62, 0xB2);
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) }, 3000);

    // 同步调用本身不再发帧（链已激活，不另排第二条）。
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);
    // 在途的 singleShot 改为推进**新**队列：1 + 2 = 3 帧；旧队列剩余 19 台一帧都不发。
    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s0 + 3, TestTimeout::shortMs());
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 3);
    QCOMPARE(crypto->lastRegistrationPayloadForTest(), QList<DeviceID>{ b });

    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
}

void CryptoTest::_testRegistrationChainStopsWhenDisabledMidFlight()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());

    crypto->setRegistrationEnabled(true, 3600000);
    const int s0 = crypto->registrationSendCountForTest();

    QVariantList twenty;
    for (int i = 0; i < 20; ++i) {
        twenty.append(static_cast<uint>(makeDeviceID(0, 0, 0x63, static_cast<uint8_t>(i + 1))));
    }
    crypto->setMonitorDevices(twenty, 3000);
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);   // 首帧同步
    const int s1 = crypto->registrationSendCountForTest();

    // 轮中关门：关门本身不发帧；链上下一次 tick 看到关门 ⇒ 清队列、剩余 19 帧一个都不发。
    crypto->setRegistrationEnabled(false);
    QVERIFY2(!QTest::qWaitFor([&] { return crypto->registrationSendCountForTest() != s1; },
                              TestTimeout::shortMs()),
             "关门之后链仍在推进 ⇒ 已停用登记的会话还在继续发 80005");
    QCOMPARE(crypto->registrationSendCountForTest(), s1);

    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
}

void CryptoTest::_testRegistrationChainSkipsReleasedDeviceMidFlight()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());

    crypto->setRegistrationEnabled(true, 3600000);
    const int s0 = crypto->registrationSendCountForTest();

    QList<DeviceID> ids;
    QVariantList list;
    for (int i = 0; i < 20; ++i) {
        const DeviceID id = makeDeviceID(0, 0, 0x64, static_cast<uint8_t>(i + 1));
        ids.append(id);
        list.append(static_cast<uint>(id));
    }
    crypto->clearRegistrationSentIdsForTest(); // 只统计本轮发送的 id
    crypto->setMonitorDevices(list, 3000);
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);   // 首帧同步

    // 签出释出队列里的第 6 台（pos 仍在 1）：剩余 19 项里跳过它，再发 18 帧。
    // 若不跳过，mavp2p 那条刚被释出的配对的 `qgcSeen` 会在 1ms 后被重新刷新鲜，
    // `releaseDevice` 的"停止登记"当场失效。
    const DeviceID released = ids.at(5);
    crypto->releaseDevice(released);

    QTRY_COMPARE_WITH_TIMEOUT(crypto->registrationSendCountForTest(), s0 + 19, TestTimeout::shortMs());
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 19);

    // 帧数只能证明"少发了一帧"，证明不了"跳过的是 released"：误把别的 id 跳过、
    // 仍从第 6 台发出，计数同样是 19。这里钉住整轮**实际发出去的 id 集合**。
    QSet<DeviceID> expected;
    for (const DeviceID id : ids) {
        if (id != released) {
            expected.insert(id);
        }
    }
    const QSet<DeviceID> sent = crypto->registrationSentIdsForTest();
    QVERIFY2(sent == expected,
             qPrintable(QStringLiteral("本轮实际登记的 id 集合与「除 released 外全部」不一致："
                                       " sent=%1 expected=%2")
                            .arg(sent.size())
                            .arg(expected.size())));
    QVERIFY2(!sent.contains(released), "被释出的设备仍被重新登记 ⇒ mavp2p 的 qgcSeen 会被刷新鲜");

    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    (void) QTest::qWaitFor([] { return false; }, TestTimeout::shortMs());
}

void CryptoTest::_testReRegisterDevice()
{
    CryptoController* const crypto = CryptoController::instance();

    // strict mode 连 QtDebugMsg 都算未预期日志（见 UnitTest 的 cleanup 段）⇒ 每次发帧都会打一条
    // "registration sent, ..."。条数随本用例的发送次数变化，而**它不是被测行为**
    // （判据是 registrationSendCountForTest()）⇒ 对"确定性的 debug 噪音"用整类豁免
    // （同 _testRequestAcceleratedRegistration 的先例）。
    // ℹ️ 此处刻意不写行号引用——它会随同文件增删行静默顶偏（本项目已踩过两次）⇒ 用函数/段落锚点。
    // ℹ️ ctest 给测试进程设了 QT_LOGGING_RULES=*.debug=false（cmake/QGCTest.cmake）⇒ 这条
    //    在 ctest 口径下可能压根不生效；保留它使直接跑二进制时同样安全。
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));

    // ‼️ 本用例分**两段**：前段登记**关着**（I-1 判据），后段**开着**（原有语义）。
    //    关门段：setMonitorDevices 在集合变化时会触发 requestAcceleratedRegistration()，它自带
    //    `registrationEnabled()` 门 ⇒ 关门时那一轮加速登记被**整条挡掉**（直接 return，
    //    连 `_sendRegistration()` 都不进、更不会排 1ms/帧的 singleShot 链）⇒ 计数干净。
    //    而 reRegisterDevice 也必须被门挡掉
    //    （P5 终审 I-1：crypto 关闭时 RomView 每 2s 对每架调一次它，无门 ⇒ 80005 无限重发）。
    //    ⚠️ 前提用**构造**（下面这行）而不是断言：断言会依赖"本用例在类内声明顺序上跑在谁之后"，
    //    构造则与顺序无关（本用例若被单独跑，单例也保证登记是关的）。
    //    安全性（读自 setRegistrationEnabled 实现）：`enabled == false` 分支**只**做
    //    `_registrationTimer->stop()` + 一条 `registration disabled`（Debug 级），
    //    **不发帧**（发帧只在 `enabled == true` 分支）⇒ `_registrationSendCount` 一点不动。
    //    ⚠️ 它**没有**"已关就短路"：登记本来已关时也照样打那一条 Debug 日志（恒 1 条）；
    //    该日志已被上面的 ignoreLogMessage（正则含尾随空格，"registration disabled" 能匹配）覆盖。
    crypto->setRegistrationEnabled(false);

    const DeviceID a = makeDeviceID(0, 0, 0x61, 0x01);
    const DeviceID b = makeDeviceID(0, 0, 0x61, 0x02);

    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) }, 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 2);
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));

    // ---- ① 关门 ⇒ 一帧都不发（这是 I-1 的判别格）----
    // ‼️ 判据的落点必须在**被调用方**：`registrationEnabled()` **不是** `Q_INVOKABLE`，
    //    QML 调用点（RomView.qml 的 2s 节拍）物理上查不到闸的状态 ⇒ 门只能设在
    //    reRegisterDevice 自己身上，不存在"闸在调用方"这个选项。
    // ⚠️ 判据必须是 **registrationSendCountForTest()**（帧计数）：reRegisterDevice 绕过
    //    _sendRegistration() 直调 _sendRegistrationFrame()，`_regQueue`/`_regQueuePos`
    //    一概不动（直调路径完全不碰本轮队列）。
    const int sOff = crypto->registrationSendCountForTest();
    crypto->reRegisterDevice(a);
    QCOMPARE(crypto->registrationSendCountForTest(), sOff);   // ‼️ 登记关着 ⇒ 一帧都不发
    QCOMPARE(crypto->monitorDeviceCount(), 2);
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));

    // 非法 deviceID：只记日志、不发、不改集合。
    // ‼️ 这一格留在**关门**段：门排在非法检查**之后**（先校验参数、再校验状态）
    //    ⇒ 登记关着时那条 qCWarning 照常打，本格仍能验证"非法 ⇒ 一帧都不发"。
    const int s3 = crypto->registrationSendCountForTest();
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("reRegisterDevice"));
    crypto->reRegisterDevice(0);
    verifyExpectedLogMessage();
    QCOMPARE(crypto->registrationSendCountForTest(), s3);   // ‼️ 非法 ⇒ 一帧都不发
    QCOMPARE(crypto->monitorDeviceCount(), 2);

    // ---- ② 开门 ⇒ 有效 deviceID 各发一帧，且集合一律不动 ----
    // ‼️ 周期给到 1 小时：用例内绝不可能周期触发，增量只可能来自 reRegisterDevice 直调。
    //    开门（enabled 分支）**自身立即发一帧**（_sendRegistration()）⇒ 下面一律用差值断言。
    // ‼️ 关门段那次 setMonitorDevices 触发的加速登记是**当场被门挡掉**的、不是排队
    //    （requestAcceleratedRegistration 直接 return，连 `_sendRegistration()` 都不进）
    //    ⇒ 开门后**不会补发** ⇒ 本段不需要等任何定时器排空，计数因此保持精确。
    crypto->setRegistrationEnabled(true, 3600000);
    const int s0 = crypto->registrationSendCountForTest();

    // ‼️ 本设计最危险的一处：超时只触发"多发一次"，**永远不触发"少登记一个"**。
    //    若实现顺手把它从集合里删掉，它就更收不到帧 ⇒ 下一轮又超时 ⇒ 永久静默失效，
    //    而日志上看不出任何异常（§3.6.2）。
    //    ⇒ 用例必须**同时**断言"发了"与"集合没动"——
    //      只断言"集合没动"会被空实现 `void reRegisterDevice(quint32) {}` 整片假绿；
    //      只断言"发了"又放过上面那种"顺手移出集合"的实现。
    crypto->reRegisterDevice(a);
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);   // ‼️ 真的发了（一帧，且只一帧）
    QCOMPARE(crypto->monitorDeviceCount(), 2);                   // ‼️ 且集合没动
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));
    // ‼️ 第三格：帧里装的必须**就是 a 自己**。
    //    只有计数 + 集合两格时，"发了一帧、但帧里装的是别人"的实现能同时骗过它们
    //    （计数 +1、集合不动，两格全绿）——而它的实际后果是"超时的那架永远收不到定向刷新"，
    //    正是本设计要防的静默失效。
    QCOMPARE(crypto->lastRegistrationPayloadForTest(), QList<DeviceID>{ a });

    // 集合里的另一个也必须原样在
    const int s1 = crypto->registrationSendCountForTest();
    crypto->reRegisterDevice(b);
    QCOMPARE(crypto->registrationSendCountForTest(), s1 + 1);
    QCOMPARE(crypto->monitorDeviceCount(), 2);
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));
    // 换一个 id ⇒ payload 必须跟着换（上面那格若被"恒发清单头一个"的实现蒙混，这格抓住它）
    QCOMPARE(crypto->lastRegistrationPayloadForTest(), QList<DeviceID>{ b });

    // 不在清单里的 deviceID 也可以重发（幂等刷新，mavp2p 只刷 lastSeen）
    const DeviceID outsider = makeDeviceID(0, 0, 0x61, 0x09);
    const int s2 = crypto->registrationSendCountForTest();
    crypto->reRegisterDevice(outsider);
    QCOMPARE(crypto->registrationSendCountForTest(), s2 + 1);
    QCOMPARE(crypto->monitorDeviceCount(), 2);   // ‼️ 不得被"顺手加进清单"
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));
    // ‼️ 且帧里装的是 outsider，**不是**清单里的任何一个——'发了，但发的是清单首项'
    //    这类实现对集合两格全绿，却完全没有实现"定向"二字。
    QCOMPARE(crypto->lastRegistrationPayloadForTest(), QList<DeviceID>{ outsider });

    // ---- ③ 签名位非法的**非零** id ⇒ 告警照打、且一帧都不发 ----
    // ‼️ 非零 ⇒ 不会被 `deviceID == kInvalidDeviceID` 拦下，只能靠 `!hasValidSignatureBit(...)`。
    //    刻意放在**开门**段（①段的 `reRegisterDevice(0)` 在关门段）：关门段里门会把
    //    "签名位检查被删掉"一并吞掉（删了也照样一帧不发）⇒ 那一格只验得动"告警打没打"；
    //    门开着时两件事才同时可判别：告警照打 **且** 计数纹丝不动。
    const DeviceID badSig = makeDeviceID(0x01, 0, 0x61, 0x0A);
    QVERIFY(!hasValidSignatureBit(badSig));
    QVERIFY(badSig != kInvalidDeviceID);
    const int s4 = crypto->registrationSendCountForTest();
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("reRegisterDevice"));
    crypto->reRegisterDevice(badSig);
    verifyExpectedLogMessage();
    QCOMPARE(crypto->registrationSendCountForTest(), s4);   // ‼️ 非法 ⇒ 一帧都不发
    QCOMPARE(crypto->monitorDeviceCount(), 2);
    QCOMPARE(crypto->monitorDevicesForTest(), (QList<DeviceID>{ a, b }));

    // 复位（单例跨用例共享，且下一个用例假定"无清单 + 登记关着"）。
    // ‼️ 顺序不能反：**先关登记、再清清单**。反过来的话，清清单（2 → 空）会命中
    //    setMonitorDevices 的"集合变化 ⇒ 加速"，而登记此刻还开着 ⇒ 排一轮 1ms/帧的登记链，
    //    既搅乱下一个用例的计数基线、又留下悬挂定时器。
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 0);
}

// ============================================================================================
// 签出释出（2026-10-03 裁定）：`releaseDevice` 的四件事必须**同批**发生
//   ① 移出登记集合  ② 删密钥  ③ 上下行水位**全清**  ④ 若占着上行权则当场让位
// 为什么②③必须同批：水位清空后本端下一次建链走 `nextOutgoingCounter()` 的**随机奇起点**
// 档。该档要**必被接受**，前提是 PX4 侧两个方向的全局水位皆 unset——注意这在今天**只可能
// 来自开机**（"回到待命即软重置"是设计依赖、当前并未实现；完整因果链见 `CryptoController.h`
// 里 `releaseDevice` 的文档）。而 `MAVLinkProtocol` 那两条**自动**建链入口不经过待命心跳，
// 它们的唯一闸就是 `hasKey`——只清水位不删密钥，等于亲手把缺口留着。
// ============================================================================================
void CryptoTest::_testReleaseDevice()
{
    CryptoController* const crypto = CryptoController::instance();

    // ④段要开门发帧 ⇒ 沿用前几例的整类豁免（"registration sent" 与 "registration disabled" 都能匹配）。
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration "));
    // ②b 段主动触发一次在途回包（C-1 修复会把它丢弃）。那条告警**必须出现**，故不在这里
    // 豁免，而是在触发点用 `expectLogMessage` 钉住（见 ②b）。

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID released = makeDeviceID(0, 0, 0x81, 0x01);
    const DeviceID other    = makeDeviceID(0, 0, 0x81, 0x02);

    // ---- ① 三个拒绝档：id 为 0 / 签名位非法 / 是本端 GCS 自己 ----
    // 本端那格不是形式主义：`_linkedDevices` 若因上游串线混进了本端 GCS 的 deviceID，
    // 释放它等于把自己的登记身份摘掉——本端自此不出现在 mavp2p 的 QGC 在线表里，
    // 而**它自己**的登记心跳再没人发，只能靠重启恢复。
    const int s0 = crypto->registrationSendCountForTest();
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg, QRegularExpression("releaseDevice"));
    crypto->releaseDevice(0);   // kInvalidDeviceID
    verifyExpectedLogMessage();

    const DeviceID badSig = makeDeviceID(0x01, 0, 0x81, 0x09);   // incompat bit0 ⇒ deviceID bit24
    QVERIFY(!hasValidSignatureBit(badSig));
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg, QRegularExpression("releaseDevice"));
    crypto->releaseDevice(badSig);
    verifyExpectedLogMessage();

    const DeviceID gcsSaved = crypto->gcsDeviceID();   // 读回原值，测完复原（本端 id 是全局状态）
    const DeviceID gcs      = makeDeviceID(0, 0, 0x8F, 0x01);
    QVERIFY(hasValidSignatureBit(gcs));
    crypto->setGcsDeviceID(gcs);
    crypto->addLinkedDevice(gcs);                      // 模拟上游串线
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg, QRegularExpression("releaseDevice"));
    crypto->releaseDevice(gcs);
    verifyExpectedLogMessage();
    // ‼️ 拒绝的**证据**是"它还在集合里"：`releaseDevice` 若照单全收，这里返回 false。
    QVERIFY2(crypto->removeLinkedDevice(gcs), "releaseDevice 释放了本端 GCS 的 id");
    crypto->setGcsDeviceID(gcsSaved);
    QCOMPARE(crypto->gcsDeviceID(), gcsSaved);
    QCOMPARE(crypto->registrationSendCountForTest(), s0);   // ‼️ 释放本身一帧都不发

    // ---- ② 让位的守卫：槽位属于**别人**时，释放 A 不得动槽、也不得删 B 的密钥 ----
    // 单槽 `_activeDeviceID` 是上行权（飞行安全联锁）。没有这条守卫的实现会
    // 「释出一架没在飞的飞机，顺手把正在飞的那架打回 Standby」——此后 LinkInterface 非
    // Active 直接 drop，本端拒绝一切加密上行，在飞的那架当场失联。
    // ⚠️ 先把监控清单设成非空：①b 的摘除段（`_monitorDevices.removeAll`）
    //    只在**清单非空**时才有可观测效果，否则整段删掉也全绿。
    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(released)),
                                            QVariant(static_cast<uint>(other)) }, 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 2);

    crypto->deviceKeyManager()->cacheKey(other, testKey());
    crypto->beginLinking(other);   // 密钥已缓存 ⇒ 同步进 Active
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), other);

    crypto->addLinkedDevice(released);
    crypto->addLinkedDevice(other);
    QVERIFY(crypto->removeLinkedDevice(released));    // 先证明它确实在集合里…
    QVERIFY(!crypto->removeLinkedDevice(released));   // …再证明"本来就不在"返回 false（幂等）
    crypto->addLinkedDevice(released);                // 放回去，③段还要用

    // ‼️ 非让位路径也必须删密钥 + 清水位——②段此前只给 `other` 造了前提，`released`
    //    当时两手空空，于是"把 `removeKey`/`resetReplay` 整个搬进 `if (yielded)` 块"
    //    也不会有一格红（后面三条断言查的全是 `other`）。
    //    而签出的常态恰恰是"别人刚接手、自己没在飞"的那一架，正是这条路径。
    crypto->deviceKeyManager()->cacheKey(released, testKey());
    QVERIFY(crypto->deviceKeyManager()->hasKey(released));
    crypto->commitIncoming(released, 2000);
    // ⚠️ 阳性对照：水位确实落在 `released` 上（`commitIncoming` 无条件 commit，
    //    与 state/active 无关，所以此刻 `other` 占着槽也照落）。
    //    没有这一条，`isIncomingAcceptable(released, 1999) == true` 在下文就不能
    //    区分"水位被清了"与"本来就没有水位"。
    QVERIFY(!crypto->isIncomingAcceptable(released, 1999));

    // ⑤c 上行心跳节拍状态也归释出清（2026-11-10 补）：留着的话，这架飞机日后重新认领时
    //    会带着旧的 `downlinkHbSeen`/计数，跳过「收到明文待命心跳才建链」的引导语义。
    //    `other` 的条目（beginLinking 补建的空条目）必须不受影响 ⇒ 判据用相对计数。
    const int hbEntriesBefore = crypto->gcsHeartbeatEntryCountForTest();
    crypto->noteStandbyHeartbeat(released);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), hbEntriesBefore + 1);  // 阳性对照
    crypto->releaseDevice(released);                  // 释放的不是当前活跃目标
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), hbEntriesBefore);
    QCOMPARE(crypto->activeDeviceID(), other);        // ‼️ 槽位纹丝不动
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QVERIFY2(crypto->deviceKeyManager()->hasKey(other), "释放 A 误删了 B 的密钥");
    QVERIFY2(!crypto->deviceKeyManager()->hasKey(released),
             "非让位释放没删密钥 ⇒ MAVLinkProtocol 两处自动建链闸仍开着，"
             "会给已签出的飞机发随机起点首帧");
    QVERIFY2(crypto->isIncomingAcceptable(released, 1999), "非让位释放没清水位");
    // ①b：同一个"移出登记集合"，只是第二个容器。站点流程下 `_sendRegistration` 实际读的
    // 就是 `_monitorDevices`；不摘，那份**刻意保留**的陈旧清单（§3.5.4）会一直登记已释出机。
    // ⚠️ 验"剩下的是谁"而不只是条数：只数条数的实现在"摘错了一个"时照样过。
    QCOMPARE(crypto->monitorDevicesForTest(), QList<DeviceID>{ other });

    // ---- ②b 在途 fetchKey 的回包，不得把已释出设备的密钥装回来 ----
    // `DeviceKeyManager::_onReplyFinished` 在回包到达时**无条件** `cacheKey`，
    // 而它跑在 `CryptoController::_onKeyFetched` **之前** ⇒ 只靠 `_onKeyFetched` 的
    // 早退守卫（`_state != Linking || _activeDeviceID != deviceID`）挡不住：
    // 密钥已经被装回，`MAVLinkProtocol` 两处自动建链的 `hasKey(deviceID)` 闸重新打开
    // ⇒ 收到该机的帧就 `beginLinking`，用**随机奇起点**给一架已签出的飞机发首帧。
    // 下面这一对调用复现的就是"释出之后、在途回包此刻到达"（顺序与真实链路一致：
    // 先 `cacheKey`，再发信号）。
    crypto->deviceKeyManager()->cacheKey(released, testKey());
    QVERIFY(crypto->deviceKeyManager()->hasKey(released));   // 阳性对照：闸此刻确实是开的
    // ‼️ 用 expect+verify（**必须出现**）而非 ignore（允许出现）：这是「级别从 Debug 升到
    //    Warning」唯一可判别的判据——本类别默认级别就是 Warning，退回 Debug 后这句话在
    //    默认运行下根本不输出，而 `ignoreLogMessage` 口径对"没出现"照绿。
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("key fetched for a released device"));
    emit crypto->deviceKeyManager()->keyFetched(released);
    verifyExpectedLogMessage();
    QVERIFY2(!crypto->deviceKeyManager()->hasKey(released),
             "在途 fetchKey 回包把已释出设备的密钥装回来了 ⇒ 自动建链闸重开，"
             "会给已签出的飞机发随机起点首帧");
    QCOMPARE(crypto->activeDeviceID(), other);   // ‼️ 顺手验：这次回包也没去动槽位

    // ‼️ 反向判据：同样"本端非活跃目标收到回包"，但这架**仍在登记集合里** —— 正确判据必须
    //    **不**删它的密钥（它只是"当前不是活跃目标"，并非"已被释出"）。少了这一格，
    //    "早退即无条件 removeKey"这种过度删除的实现能骗过上面全部断言。
    crypto->addLinkedDevice(released);
    crypto->deviceKeyManager()->cacheKey(released, testKey());
    emit crypto->deviceKeyManager()->keyFetched(released);
    QVERIFY2(crypto->deviceKeyManager()->hasKey(released),
             "把仍在登记集合里的设备当成已释出 ⇒ 误删密钥，该机此后每次建链都多一趟 fetchKey");
    QVERIFY(crypto->removeLinkedDevice(released));   // 放回原状，③段还用

    // ---- ③ 上下行水位**全清**：下行直接验，上行用"重建链后的首帧起点"验 ----
    // 先构造 up > down，否则 `max(上行,下行)` 取到下行 ⇒ 上行清没清在产出上看不出来。
    crypto->returnToStandby();
    crypto->deviceKeyManager()->cacheKey(released, testKey());
    crypto->beginLinking(released);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), released);

    // ‼️ 让失联监测**真的跑起来**：`_startLinkLossMonitor` 第一道门是 `_cryptoEnabled`，
    //    其缺省为 false（见其声明处），而本文件**除本处外**从不把它置真 ⇒ 不补这一下，
    //    `_stopLinkLossMonitor()` 在测试里是**纯 no-op**，删掉那一行也全绿；
    //    线上却会留下一个待发火的计时器，5s 后对一架**已释出**的飞机发 px4LinkLost
    //    （假失联告警）。
    crypto->setCryptoEnabled(true);
    // ⚠️ 取**差值**而不是绝对计数：`emit stateChanged()` 全类共 **5** 处，上面那次
    //    `beginLinking` 也会发一条。本 spy 建于其**之后**，故 `spinsBeforeRelease`
    //    当前恒为 0、两种写法此刻等价；取差值是为了对 spy 的插入位置不敏感
    //    （一旦有人把 spy 上移到 `beginLinking` 之前，绝对计数就会恒真、零判别力）。
    QSignalSpy stateChangedSpy(crypto, &CryptoController::stateChanged);

    crypto->commitIncoming(released, 4000);                   // 下行水位 = 4000（偶数 = PX4 方向）
    QVERIFY(!crypto->isIncomingAcceptable(released, 3999));    // 清空**前**的阳性对照：更小的值必拒
    QVERIFY2(crypto->linkLossMonitorActiveForTest(),
             "Active 且活跃目标刚收到下行，失联监测却没启动 ⇒ 下一格是假绿");
    const int spinsBeforeRelease = stateChangedSpy.count();
    uint64_t out1 = 0;
    QVERIFY(crypto->nextOutgoingCounter(out1));
    QCOMPARE(out1, 4001ull);   // 上行起点 = max(0, 下行 4000) 的奇数后继 ⇒ 此后 up(4001) > down(4000)

    crypto->releaseDevice(released);

    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);      // ④ 它正占着槽 ⇒ 当场让位
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QVERIFY2(!crypto->linkLossMonitorActiveForTest(),
             "让位释出没停掉失联监测 ⇒ 5s 后对已释出的飞机发假失联告警");
    QVERIFY2(stateChangedSpy.count() > spinsBeforeRelease,
             "让位释出没有 emit stateChanged ⇒ 依赖方（界面/链路层）不刷新");
    QVERIFY2(!crypto->deviceKeyManager()->hasKey(released), "释放后密钥还在缓存里");
    QVERIFY2(crypto->isIncomingAcceptable(released, 3999), "下行水位没被清空");

    crypto->deviceKeyManager()->cacheKey(released, testKey()); // 密钥已被删 ⇒ 重新接引须重取
    crypto->beginLinking(released);
    uint64_t out2 = 0;
    QVERIFY(crypto->nextOutgoingCounter(out2));
    // ‼️ 只清下行的实现：up 仍是 4001 ⇒ `max(4001, 无下行)` 的奇数后继 = **4003**（确定值）。
    //    全清则走随机奇起点档（值域是 [1, 2^62) 内的 2^61 个奇数），撞上 4003 的概率是
    //    2^-61 ⇒ 本格的判别力落在"确定值 vs 随机值"。
    QVERIFY2(out2 != 4003ull, "上行水位没被清空：重建链后仍从旧上行序列续起");

    // ---- ③b 失联监测的**归属**：非让位释放不得误停，切换活跃目标必须停 ----
    // 监测对象恒应是**当前活跃目标**，两个方向都可能错：
    //   · 放太宽（把 `_stopLinkLossMonitor()` 挪出 `if (yielded)`）⇒ 释放一架非活跃飞机时
    //     连正在飞的那架的监测一起停掉，它此后真失联也没人报；
    //   · 放太窄（只在 `releaseDevice` 的让位分支停）⇒ 被**切走**的目标（未必紧接着被释出）
    //     那份监测既不会被改派、也不会自然停，5s 后对已不该被关心的飞机发 px4LinkLost。
    crypto->returnToStandby();
    crypto->deviceKeyManager()->cacheKey(other, testKey());
    crypto->beginLinking(other);
    crypto->commitIncoming(other, 6000);
    QVERIFY2(crypto->linkLossMonitorActiveForTest(), "前置：监测没起来，本段两格都成假绿");

    crypto->releaseDevice(released);          // released 此刻**不是**活跃目标
    QCOMPARE(crypto->activeDeviceID(), other);
    QVERIFY2(crypto->linkLossMonitorActiveForTest(),
             "释放一架非活跃飞机，把正在飞的那架的失联监测一并停了 ⇒ 它此后真失联也没人报");

    const DeviceID third = makeDeviceID(0, 0, 0x81, 0x05);
    crypto->deviceKeyManager()->cacheKey(third, testKey());
    crypto->beginLinking(third);              // 切换活跃目标：other 被切走
    QVERIFY2(!crypto->linkLossMonitorActiveForTest(),
             "切换活跃目标没停掉旧目标的失联监测 ⇒ 5s 后对一架已不该被关心的飞机发假失联告警");

    // ---- ④ 空清单是**生效的**清单，不是"没有清单" ----
    // 这是本次改动最容易被写回去的一处：拿 `_monitorDevices.isEmpty()` 兼作回退判据时，
    // 签出释出把清单摘空之后，取列表口径会翻回 `_linkedDevices` **全体** ⇒ 刚放走的飞机
    // 被原地登记回来，而日志上一切正常。
    // ⚠️ 判据必须是帧里**装了什么**：只数条数的话，"回退"与"正确的空清单"都只是"发了一帧"。
    crypto->returnToStandby();          // 清掉 active，否则 `_sendRegistration` 会把它追加进 payload
    crypto->addLinkedDevice(other);     // 诱饵：只在"回退 `_linkedDevices`"的实现里才会出现在帧里
    crypto->setRegistrationEnabled(true, 3600000);
    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(released)) }, 3000);
    // 先等"非空清单"这一轮真的发出去——否则下面的空 payload 与"压根还没发过帧"同形 ⇒ 假绿。
    QTRY_VERIFY_WITH_TIMEOUT(crypto->lastRegistrationPayloadForTest() == QList<DeviceID>{ released },
                             TestTimeout::shortMs());
    crypto->setMonitorDevices(QVariantList(), 3000);   // 非空 → 空：签出最后一架的转移
    QTRY_VERIFY_WITH_TIMEOUT(crypto->lastRegistrationPayloadForTest() == QList<DeviceID>{},
                             TestTimeout::shortMs());
    QVERIFY(crypto->monitorListActiveForTest());
    QCOMPARE(crypto->monitorDeviceCount(), 0);

    // 复位（单例跨用例共享）：顺序同前几例——**先关登记、再清清单**，反序会排一轮
    // 1ms/帧的登记链搅乱下一个用例的计数基线。另外本用例是**唯一**往 `_linkedDevices` 里放东西的
    // 地方，必须清干净：留着的话，后续任何用例一旦走到"回退 `_linkedDevices`"那支就凭空多一架。
    crypto->setCryptoEnabled(false);   // ③段为验失联监测开过，复位（单例跨用例共享）
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList(), 3000);
    crypto->returnToStandby();
    // ‼️ 2026-11-24 起（规范 §2.7.2 i），`other` 走到这里**已经**被名册判据释出了，不再是
    //    "④段留下的诱饵待清理"。推演：2713 行它随 `{released, other}` 进名册；`released` 两度
    //    被 `releaseDevice` 摘出后名册只剩它；2873 行名册换成 `{released}` ⇒ 它第一次缺席；
    //    2877 行再换空 ⇒ 第二次缺席、且本地有密钥 ⇒ `releaseDevice(other)` 把它从
    //    `_linkedDevices` 摘掉、删密钥、记入 `_releasedDevices`。
    //    下面两条因此是**这条新判据的真正观测点**，不是走个清理流程——删掉 i 的实现它们会红。
    QVERIFY2(!crypto->deviceKeyManager()->hasKey(other),
             "名册确认期满的释出没删密钥 ⇒ 本端还能给已结束任务的飞机解密");
    QVERIFY(!crypto->removeLinkedDevice(other));       // 已由上面的释出摘掉
    QVERIFY(!crypto->removeLinkedDevice(released));    // ③段已被 releaseDevice 摘掉
    crypto->deviceKeyManager()->removeKey(third);   // ③b 切走的那架：`beginLinking` 只装不删，
                                                    // 留着会渗进后续用例的密钥缓存
    QCOMPARE(crypto->monitorDeviceCount(), 0);
}

// ============================================================================================
// 异步建链（§3.2）：`beginLinking` 时密钥**未**缓存 ⇒ 走 `fetchKey`，等回包到达后由
// `_onKeyFetched` 的**正常臂**调 `confirmLinking()` 进 Active。
// 为什么必须单独立一格：本文件其余 `beginLinking` 调用**没有一处**落到 `fetchKey` 的异步臂——
// 要么命中 `hasKey` 的**同步**支（密钥已缓存 ⇒ 直接 Active），要么更早就被责任方闸挡回
// （`_testBeginLinkingRequiresResponsibleParty` 格 1）。而 C-1 修复新加的 `releasedDevice`
// 守卫正长在 `_onKeyFetched` 里——只测「该丢的丢了」（②b）不够，还得有一格钉住
// 「**该确认的确认了**」。删掉 `_onKeyFetched` 末尾那句 `confirmLinking()`，生产里首次接引会
// 永远停在 Linking（`nextOutgoingCounter` 对非 Active 恒拒发），而现有用例全绿（变异 M5 实测）。
// ============================================================================================
void CryptoTest::_testAsyncLinkingConfirm()
{
    CryptoController* const crypto = CryptoController::instance();
    crypto->returnToStandby();

    const DeviceID dev = makeDeviceID(0, 0, 0x91, 0x03);
    crypto->deviceKeyManager()->removeKey(dev);

    // ⚠️ 必须给一个**会真的把请求发出去**的地址，不能只靠「不可达」。`fetchKey` 在
    //    `!isConfigured()`（`_serverUrl` 为空）时是**同步** `emit fetchFailed` ⇒
    //    `_onFetchFailed` 当场把状态打回 Standby，根本停不在 Linking、异步臂永远测不到。
    //    端口 1 无人监听 ⇒ 请求发得出去，reply 经事件循环回来后落进**非成功**分支
    //    （既不 `cacheKey` 也不 `keyFetched`）⇒ 不会假装「密钥到了」。
    crypto->deviceKeyManager()->setServerUrl(QStringLiteral("http://127.0.0.1:1"));
    // 那条 `fetchKey failed:` 告警是本用例刻意构造的失败回包，不是缺陷。
    ignoreLogMessage("MAVLink.Crypto.DeviceKeyManager", QtWarningMsg,
                     QRegularExpression("fetchKey failed"));
    // ‼️ spy 必须建在 `beginLinking` **之前**：失败回包随时可能落地，建晚了那一次 emission
    //    就漏了、末尾的等待恒超时。而「它必须在**本用例内**落地」本身也是判据——漂到下一个
    //    用例里去的话，那条告警会把别人的 strict mode 打红。
    QSignalSpy fetchFailedSpy(crypto->deviceKeyManager(), &DeviceKeyManager::fetchFailed);

    crypto->beginLinking(dev);
    // 前提哨兵：停在此处才说明真的走在异步路径上。密钥若被缓存，`beginLinking` 会**同步**
    // 进 Active，下面两条断言就与 `_onKeyFetched` 无关了 ⇒ 整格变成假绿。
    QCOMPARE(crypto->state(), CryptoController::State::Linking);
    QCOMPARE(crypto->activeDeviceID(), dev);

    // 复现回包到达：`DeviceKeyManager::_onReplyFinished` 的成功分支就是这两步（先装、再发）。
    crypto->deviceKeyManager()->cacheKey(dev, testKey());
    emit crypto->deviceKeyManager()->keyFetched(dev);   // 同线程 AutoConnection ⇒ 同步跑完
    QVERIFY2(crypto->state() == CryptoController::State::Active,
             "`_onKeyFetched` 没在密钥到位后确认建链 ⇒ 生产里首次接引永远停在 Linking");
    QCOMPARE(crypto->activeDeviceID(), dev);

    // 复位：先撤出活跃态，再等在途请求的失败回包落地（此刻 state != Linking ⇒
    // `_onFetchFailed` 早退，不会把 Standby 再打一次）。
    crypto->returnToStandby();
    QTRY_VERIFY_WITH_TIMEOUT(fetchFailedSpy.count() > 0, TestTimeout::shortMs());

    // 清空 = 复位 `isConfigured()`：留着的话，后续用例任何一处「密钥未缓存」的 `fetchKey`
    // 都会从同步失败变成真网络请求，行为和基线整个偏移。
    crypto->deviceKeyManager()->setServerUrl(QString());
    crypto->deviceKeyManager()->removeKey(dev);
}

// ============================================================================================
// 会话边界作废监控清单（2026-10-04 补）
// `setResponsibleParty` 是三个会话边界写入点（登录成功 / 登录被拒 / 本地密钥源初始化）的
// **公共落点** ⇒ 上一个会话的 `_monitorDevices` 在此作废。不作废的话，`_monitorListActive`
// 这个单向闩会让取列表口径永久钉在旧清单上，**跨会话**时本端一直按旧站点的清单发 80005。
// ⚠️ 今天该场景**不可达**（本仓 QGC 没有登出），故本用例测的是"作废这件事本身成立"，
//    而不是"某个可达故障被修好"——判据落在可观测的 `monitorListActiveForTest()` 上。
// ============================================================================================
void CryptoTest::_testMonitorListInvalidatedAtSessionBoundary()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg, QRegularExpression("registration "));
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID a = makeDeviceID(0, 0, 0x81, 0x21);
    const DeviceID b = makeDeviceID(0, 0, 0x81, 0x22);

    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(a)),
                                            QVariant(static_cast<uint>(b)) }, 3000);
    // 阳性对照：先证明闩**确实**置上了、清单**确实**非空 —— 否则下面两条断言在"本来就没生效"
    // 的实现下也全绿（假绿）。
    QVERIFY2(crypto->monitorListActiveForTest(), "前提不成立：清单没生效，本用例测不出东西");
    QCOMPARE(crypto->monitorDeviceCount(), 2);

    // 缺席计数与清单**同一归属**（规范 §2.7.2 i，2026-11-24）：先造一个「已缺席一次」的
    // 状态，再走会话边界。留着的后果不是"多一条记录"：新会话第一次推清单时，`prevSet`
    // 已空、这一格直接进入 ③ 的"仍缺席 ⇒ +1" ⇒ **一轮即达阈值、当场释出**（本该两轮）。
    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(a)) }, 3000);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 1);   // 阳性对照：计数确实起来了

    // 会话边界：责任方身份被重新判定一次（登录成功 / 被拒登录都走这里）。
    crypto->setResponsibleParty(false);
    QVERIFY2(!crypto->monitorListActiveForTest(),
             "会话边界没作废监控清单 ⇒ 取列表口径仍钉在上一会话的 `_monitorDevices` 上");
    QCOMPARE(crypto->monitorDeviceCount(), 0);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 0);   // 与清单同批作废

    // 反向：重新推一份清单，闩必须能**再**置上 —— "作废监控清单"不得把 setMonitorDevices 一起废掉。
    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(a)) }, 3000);
    QVERIFY(crypto->monitorListActiveForTest());
    QCOMPARE(crypto->monitorDeviceCount(), 1);

    // 复位（单例跨用例共享）：先关登记、再清清单，反序会排一轮 1ms/帧的登记链搅乱下个用例。
    // ⚠️ 收尾**不用** `setMonitorDevices(空)`：空清单也是**有效**清单，那会让闩停在 true 上，
    //    而 `_testRegistrationFallbackToLinked` 那类用例要的初态是 false。走会话边界收尾。
    crypto->setRegistrationEnabled(false);
    crypto->setResponsibleParty(false);
    QVERIFY(!crypto->monitorListActiveForTest());
    QCOMPARE(crypto->monitorDeviceCount(), 0);
}

// ============================================================================================
// 释出的成员资格闸（2026-10-04 补）：与本端毫无关联的 deviceID 不得被释出。
// ⚠️ 判据形态说明：对这样一个 id，`releaseDevice` 的四件事本来就**全是空操作**
//    （removeAll=0 / removeKey 找不到条目 / ReplayGuard::reset 只 remove 不插入 / 槽位不是它）
//    ⇒ **状态上没有任何差别**，唯一可观测的是"早退前留下一条告警"。故正面判据只能是
//    `expectLogMessage`（**必须出现**），不能写成 `ignoreLogMessage`（那只是"允许出现"）。
//    并配一格阳性对照，证明已关联的设备**不会**被这道闸挡下。
// ============================================================================================
void CryptoTest::_testReleaseDeviceUnknownDeviceIgnored()
{
    CryptoController* const crypto = CryptoController::instance();
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID stranger = makeDeviceID(0, 0, 0x81, 0x31);

    // 前提自检：四个判据全假，本用例才真的落在"未关联"这一档上。
    QVERIFY(!crypto->deviceKeyManager()->hasKey(stranger));
    QVERIFY(!crypto->removeLinkedDevice(stranger));   // 既证明不在集合里，也顺带证明幂等
    QCOMPARE(crypto->monitorDeviceCount(), 0);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);

    // 正面判据：必须留下"未与本端关联"的告警。
    // ⚠️ 本类别默认级别就是 `QtWarningMsg` ⇒ 这句在默认运行下真的输出（用 Debug 就等于堵了洞不留证）。
    expectLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg, QRegularExpression("未与本端关联"));
    crypto->releaseDevice(stranger);
    verifyExpectedLogMessage();

    // ---- 阳性对照：**已关联**的 deviceID 不得走这条早退 ----
    // 判据取"四件事之一真的发生了"：先把它放进登记集合，释出后它必须真的被摘掉。
    // 没有这一格，把闸写成"无条件早退"也能过上面那句 `expectLogMessage`（那格只验告警文本）。
    crypto->addLinkedDevice(stranger);
    QVERIFY(crypto->removeLinkedDevice(stranger));    // 证明它确实进得去…
    crypto->addLinkedDevice(stranger);                // …再放回去，交给 releaseDevice 去摘
    crypto->releaseDevice(stranger);
    QVERIFY2(!crypto->removeLinkedDevice(stranger),
             "已关联的设备没被 releaseDevice 摘掉 ⇒ 成员资格闸写得太宽，把正常释出也挡了");
}

// ============================================================================================
// 释出的 ⑤（2026-10-06 补）：签出后三张 per-device 表必须清
//
// 「签出」＝ `releaseDevice`。在此之前它只做四件事（摘登记集合 / 摘监控清单 / 删密钥 /
// 让出上行槽），三张 per-device 表**刻意不动**（旧注释的理由："没有清理时机判据"、
// "删掉会让 beginLinkingForSystemID 失效"）。今天两条都反过来了：签出**就是**那个清理时机，
// 而让 `beginLinkingForSystemID` 在这架飞机上失效**正是**签出要做的事。
//   · `_lastFrameMs`    —— 本端"还认不认这架飞机"的答案来源（`msSinceLastFrame`）
//   · `_systemToDevice` —— `beginLinkingForSystemID` 的唯一索引；留着它，本端就还能凭一个
//                          systemID 为**已经交还出去**的飞机重新建链
//   · `_deviceToSystem` —— 正向表，今天**只写不读**（全仓无读者）⇒ 清它是防泄漏，
//                          **行为上不可观测**，本格因此刻意不给它设断言（见下面 ℹ️）
//
// ⚠️ 单例状态跨用例共享 ⇒ 本组三格用 `0xA1`/`0xA2`/`0xA3` 三段**独占的 sysid**
//    （既有用例占 `0x61`/`0x81`/`0x8F`，`_testNoteDeviceFrame` 用裸 `0x0A0B0C10`）。
// ============================================================================================
void CryptoTest::_testReleaseDeviceClearsPerDeviceTables()
{
    CryptoController* const crypto = CryptoController::instance();
    // 本仓 strict mode 连 QtDebugMsg 都算未预期日志（见 `_testReRegisterDevice` 的说明）。
    // 下面这些 Debug 都不是被测行为（判据全在 `deviceIDForSystemID` / `msSinceLastFrame` 上），
    // 故整类豁免；正则覆盖本格会触发的四种。
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |linked device|released device|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const uint8_t sysid = 0xA1;
    const DeviceID dev  = makeDeviceID(0, 0, sysid, 0x01);

    crypto->addLinkedDevice(dev);
    crypto->learnDeviceSystemMapping(dev, sysid);
    crypto->noteDeviceFrame(dev);

    // ‼️ 前提自检（阳性对照）：没有这两句，"清干净了"对一个**从未写进去**的实现同样成立。
    DeviceID out = kInvalidDeviceID;
    QVERIFY2(crypto->deviceIDForSystemID(sysid, out), "前提：映射没学进去 ⇒ 本格必假绿");
    QCOMPARE(out, dev);
    QVERIFY2(crypto->msSinceLastFrame(dev) >= 0, "前提：收帧时刻没记上 ⇒ 本格必假绿");

    crypto->releaseDevice(dev);

    // ‼️ 判据一（本组最重的一格）：systemID 反查必须落空。留着映射，本端就还能凭一个
    //    systemID 为**已经交还出去**的飞机重新建链——`MissionController::sendToVehicle`
    //    → `CryptoController::beginLinkingForSystemID(vehicle->id())` 是它的唯一消费者链。
    QVERIFY2(!crypto->deviceIDForSystemID(sysid, out),
             "签出后 systemID 反查仍命中 ⇒ 本端还能为已经交还出去的飞机重新建链");
    // ‼️ 判据二：收帧记录必须回到"从未收到"——是 -1，不是 0（0 会被 `RomView.qml` 当成
    //    "刚刚收到"；`_testNoteDeviceFrame` 的第一格钉的就是这条口径）。
    QCOMPARE(crypto->msSinceLastFrame(dev), qint64(-1));
    // ℹ️ `_deviceToSystem` **刻意不设断言**：它今天只写不读（全仓无读者），清与不清在行为上
    //    完全等价，任何断言都只能是"读 private 成员"式的白盒，钉不住真实后果。
    //    清它是为了与反向表保持一致 + 防泄漏；真正的判据在反向表那一格。

    // 复原：`releaseDevice` 会给 dev 打上"已签出"记号，撤销它使本用例不留痕。
    // ⚠️ 撤销点是 `addLinkedDevice`（接手），**不是** `removeLinkedDevice`。
    crypto->addLinkedDevice(dev);
    crypto->removeLinkedDevice(dev);
}

// ============================================================================================
// 释出的 ⑤ 后半：**只清不够** —— 残余报文不得把它重新激活
//
// 场景：`releaseDevice` 之后，mavp2p 仍会把这个 deviceID 的加密帧继续转发过来，直到配对
// 老化（`MAP_TTL`；实测云端部署未传 `--map-ttl` ⇒ 走默认 **60s**，且 `fanoutTargets` 的判据
// 是 `qgcSeen` 而非 `lastSeen`：签出后本端不再把它写进 80005 payload ⇒ `qgcSeen` 冻结
// ⇒ TTL 到期自然停发——用户说的"等超时"机制成立）。
// 问题出在这 60s 里：收帧记账（`learnDeviceSystemMapping` / `noteDeviceFrame`）会把刚清掉的
// 三张表**下一帧**原地写回——签出等于没签出。
// ⇒ 两道闸：① 接收入口 `isDeviceAuthorized`（2026-11-10；`_releasedDevices` 优先于任何授权
//    证据）；② 上面两个写入函数**体内**各有同一黑名单闸（纵深防御，覆盖直接调用方）。
//    本用例**直接调用**这两个函数、不经过接收入口 ⇒ 钉的是 ②：删掉体内的闸，下面 ① 会红。
// ============================================================================================
void CryptoTest::_testReleaseDeviceBlocksFrameReactivation()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |linked device|released device|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const uint8_t sysid = 0xA1;
    const DeviceID dev  = makeDeviceID(0, 0, sysid, 0x02);

    crypto->addLinkedDevice(dev);
    crypto->learnDeviceSystemMapping(dev, sysid);
    crypto->noteDeviceFrame(dev);
    crypto->releaseDevice(dev);

    // ---- ① 签出后，残余帧不得把它激活 ----
    // ‼️ 下面两句**就是** `MAVLinkProtocol.cc` 收帧路径上那四行所做的事，逐字模拟。
    crypto->learnDeviceSystemMapping(dev, sysid);
    crypto->noteDeviceFrame(dev);

    DeviceID out = kInvalidDeviceID;
    QVERIFY2(!crypto->deviceIDForSystemID(sysid, out),
             "残余帧把 systemID 映射重建回来了 ⇒ 三张表被逐帧写回，签出等于没签出");
    QCOMPARE(crypto->msSinceLastFrame(dev), qint64(-1));

    // ---- ② 阳性对照之一：闸必须**可撤销**，否则这架飞机在本会话里永久失联 ----
    // 撤销点＝站点操作员重新接手（`OpsShell.qml::_adoptSiteDevice` → `addLinkedDevice`）。
    // ‼️ 没有这一格，"无条件拒绝一切 learn/note"这种把本端钉死的实现也能过 ①。
    crypto->addLinkedDevice(dev);
    crypto->learnDeviceSystemMapping(dev, sysid);
    crypto->noteDeviceFrame(dev);
    out = kInvalidDeviceID;
    QVERIFY2(crypto->deviceIDForSystemID(sysid, out),
             "重新接手后映射学不回来 ⇒ MissionController::sendToVehicle 再也建不了链");
    QCOMPARE(out, dev);
    QVERIFY(crypto->msSinceLastFrame(dev) >= 0);

    // ---- ③ 阳性对照之二：监控员名册（`setMonitorDevices`）也必须撤销 ----
    // ‼️ 这一半**必须**有，且判据是**整份名册**而不是"本次新增的那几个"：监控员名册取自
    //    `_routeDevices`（后端 ③ 的**航线名册**投影），与"场地签出"正交。若签出后该 id 仍在
    //    名册里，说明本端**确实需要**收它的遥测（画 L3 marker）——那是正当接收，不是
    //    "被残余报文激活"。缺这一半，同机双角色下监控员收不到已签出飞机的遥测，**且无告警**。
    // ⚠️ 用**独立的** sysid：与 ② 共用会让 ② 刚学回的映射污染本格判据（假绿）。
    const uint8_t sysid2 = 0xA2;
    const DeviceID monitor = makeDeviceID(0, 0, sysid2, 0x03);
    crypto->addLinkedDevice(monitor);
    crypto->learnDeviceSystemMapping(monitor, sysid2);
    crypto->releaseDevice(monitor);
    DeviceID tmp = kInvalidDeviceID;
    QVERIFY2(!crypto->deviceIDForSystemID(sysid2, tmp), "前提：它没被挡住 ⇒ 本格必假绿");
    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(monitor)) }, 3000);
    crypto->learnDeviceSystemMapping(monitor, sysid2);
    QVERIFY2(crypto->deviceIDForSystemID(sysid2, tmp),
             "监控员名册把它带回来了、记号却没撤销 ⇒ 监控员收不到这架已签出飞机的遥测（且无告警）");

    // 复原：清名册（两架的"已签出"记号已分别由 ② / ③ 的接手动作撤销）。
    crypto->setMonitorDevices(QVariantList{}, 3000);
}

// ============================================================================================
// 释出的 ⑤ 第三格：`reRegisterDevice` 的签出闸
//
// ‼️ 这道闸不是"多一道防线"，而是与 ⑤ 清 `_lastFrameMs` **配对**的另一半：
//    清掉时间戳后 `msSinceLastFrame()` 返回 -1 ⇒ `RomView.qml::_checkFrameTimeouts()` 的
//    `since < 0` 判据**恒真** ⇒ 每 2s 一次定向重发 80005；而 `_monitorIds` 取自
//    `OpsCommon.monitorDeviceIds(_routeDevices)`——那是后端 ③ 的**航线名册**投影，与
//    "场地签出"正交，签出后该 id 仍可能留在里面（同机双角色时必然如此）。
//    缺这道闸，重发会把 mavp2p 那个配对的 `qgcSeen` 重新刷新鲜（`processRegistration`
//    命中已有配对时 `lastSeen` 与 `qgcSeen` **两个都刷**）⇒ 配对**永不过期**、残余加密帧
//    无限期投喂——正好抵消 `releaseDevice` 想达成的效果。
// ⚠️ 判据的落点必须在**被调用方**：`registrationEnabled()` 与 `_releasedDevices` 都不是
//    `Q_INVOKABLE`，QML 调用点（那 2s 节拍）物理上查不到闸的状态。
// ============================================================================================
void CryptoTest::_testReleaseDeviceBlocksReRegister()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |linked device|released device|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID dev = makeDeviceID(0, 0, 0xA3, 0x01);
    crypto->addLinkedDevice(dev);
    crypto->setMonitorDevices(QVariantList{ QVariant(static_cast<uint>(dev)) }, 3000);

    // ‼️ 周期给到 1 小时：用例内绝不可能周期触发 ⇒ 增量只可能来自下面的直调。
    //    开门（enabled 分支）**自身立即发一帧**（`_sendRegistration()`）⇒ 一律用差值断言。
    crypto->setRegistrationEnabled(true, 3600000);

    // ‼️ 前提自检（阳性对照）：门开着、又不在黑名单里 ⇒ 它**确实**发得出去。
    //    没有这一格，"无条件早退"（谁都不发）这种实现也能过下面那格。
    const int s0 = crypto->registrationSendCountForTest();
    crypto->reRegisterDevice(dev);
    QCOMPARE(crypto->registrationSendCountForTest(), s0 + 1);

    crypto->releaseDevice(dev);
    const int s1 = crypto->registrationSendCountForTest();
    crypto->reRegisterDevice(dev);
    QCOMPARE(crypto->registrationSendCountForTest(), s1);   // ‼️ 一帧都不发

    // 阳性对照：重新接手后必须恢复发送，否则这架飞机在本会话里永久掉线。
    crypto->addLinkedDevice(dev);
    crypto->reRegisterDevice(dev);
    QCOMPARE(crypto->registrationSendCountForTest(), s1 + 1);

    // 复原：登记关掉（`enabled == false` 分支只 stop 定时器，**不发帧** ⇒ 计数不动）。
    crypto->setRegistrationEnabled(false);
    crypto->setMonitorDevices(QVariantList{}, 3000);
    crypto->removeLinkedDevice(dev);
}

// ============================================================================================
// 批量取密钥（规范 §2.7.2 d，Task 5）
// 「清单为空 ⇒ 0 次 HTTP」是**设计约束**，不是优化——退化回"全拉一遍"就等于把
// §2.7.2 的范围收窄整个作废。故本用例钉的是"一个请求都没发"，不是"发得少"。
//
// ⚠️ 判据只落在 `keysRequested` 上。**不要**改用"等 100ms 看有没有日志"或"连一个必然
//    失败的端口看有没有错误"这类时序/副作用判据——它们对「没发」与「发了但失败得很
//    安静」不可分，而后者正是本模块失败路径的常态（见 `_onReplyFinished`）。
// ⚠️ `mgr` 是**局部**对象，不是 `CryptoController::instance()->deviceKeyManager()`：
//    不碰单例就不必担心跨用例污染（既有 `_testAsyncLinkingConfirm` 用完单例要手工复位
//    `setServerUrl(QString())`，本用例没有这笔账）。
// ============================================================================================
void CryptoTest::_testFetchKeysEmptyListMakesNoRequest()
{
    DeviceKeyManager mgr;
    mgr.setServerUrl(QStringLiteral("http://127.0.0.1:1")); // 必然连不上的端口
    mgr.setAuthToken(QStringLiteral("t"));

    QList<DeviceID> requested;
    // ⚠️ 必须带 context（这里是 `&mgr`）：本仓禁用了 contextless connect
    //    （`qobject.h` 里那个候选只收 5 参）⇒ 三参形态编译不过。既有 `.cc` 里每一处
    //    `connect` 都带 `this` 就是这个原因。
    QObject::connect(&mgr, &DeviceKeyManager::keysRequested, &mgr,
                     [&requested](const QList<DeviceID>& ids) { requested += ids; });

    mgr.fetchKeys({});
    QVERIFY2(requested.isEmpty(), "空列表必须一次请求都不发");

    // 全非法 ID（kInvalidDeviceID / 签名位非法）也要早退，不能把无效 id 拼进 URL。
    mgr.fetchKeys({ DeviceID(kInvalidDeviceID) });
    QVERIFY2(requested.isEmpty(), "过滤后为空也必须不发");

    // ‼️ 第二臂：**非零**但签名位非法的 ID 不会被 `id == kInvalidDeviceID` 拦下，
    //    只能靠 `!hasValidSignatureBit(...)` 拦住。少了这一臂，「只判零」的变异体全绿。
    mgr.fetchKeys({ static_cast<DeviceID>(0x01000000u) }); // bit24=1 ⇒ 签名位非法
    QVERIFY2(requested.isEmpty(), "签名位非法的 ID 过滤后为空也必须不发");

    // ---- 阳性对照：非空合法列表**必须**真的发射，且载荷是过滤后的那批 ----
    // ‼️ 上面三条全是「什么都没发生」型的断言，把 `fetchKeys` 写成空函数体它们**全绿**。
    //    没有这一臂，本用例证明不了任何事——它只是"没发射"的两个可能原因之一（另一个是没实现）。
    // ⚠️ 本臂会真的把请求发到 127.0.0.1:1 ⇒ 回包必然失败、必然留下一条 `fetchKeys failed:`
    //    告警。那是本用例刻意构造的失败回包，不是缺陷（同 `_testAsyncLinkingConfirm` 的口径）。
    ignoreLogMessage("MAVLink.Crypto.DeviceKeyManager", QtWarningMsg,
                     QRegularExpression("fetchKeys failed"));
    QList<DeviceID> sent;
    QObject::connect(&mgr, &DeviceKeyManager::keysRequested, &mgr,
                     [&sent](const QList<DeviceID>& ids) { sent = ids; });

    const DeviceID good = makeDeviceID(0, 0, 0x91, 0x05);
    mgr.fetchKeys({ good });
    QCOMPARE(static_cast<int>(sent.size()), 1);
    QCOMPARE(sent.first(), good);

    // 判据取"拉的是哪几个"，不只是"拉没拉"：混进非法 ID 时，载荷必须只剩过滤后的那个。
    sent.clear();
    mgr.fetchKeys({ DeviceID(kInvalidDeviceID), good, static_cast<DeviceID>(0x01000000u) });
    QCOMPARE(static_cast<int>(sent.size()), 1);
    QCOMPARE(sent.first(), good);

    // 在途的失败回包由 `mgr` 析构时随 `_networkManager` 一并销毁（lambda 的 context 是
    // `&mgr`，析构即断连）⇒ 不会漂到下个用例去污染别人的 strict mode。
}

// `addLinkedDevice` 是纯累加，而站点视图的**释出侧已经存在**
// （`OpsShell._releaseSiteDevice` ⇒ `releaseDevice`）⇒ 整条通道是「加 + 消失时释出」
// ＝集合替换语义。本用例只管「加」这一半：**新**加入且本地尚无密钥 ⇒ 拉那一个。
void CryptoTest::_testAddLinkedDeviceFetchesOnlyWhenKeyMissing()
{
    CryptoController* crypto = CryptoController::instance();
    DeviceKeyManager* keyMgr = crypto->deviceKeyManager();

    const DeviceID hasKeyId = 10001048;
    const DeviceID noKeyId  = 10000385;

    // 单例会在用例间串状态 ⇒ 先清干净（既有同类用例的清理手法）。
    // ⚠️ 清理**不能**用 `QVERIFY(crypto->removeLinkedDevice(...))`：它返回的是"原本在不在"，
    //    而清理的语义恰恰是"在不在都行"——断言它等于把用例变成顺序依赖的。
    keyMgr->removeKey(hasKeyId);
    keyMgr->removeKey(noKeyId);
    crypto->removeLinkedDevice(hasKeyId);
    crypto->removeLinkedDevice(noKeyId);

    keyMgr->cacheKey(hasKeyId, testKey()); // 已有密钥

    // `fetchKeys` 在未配置 serverUrl 时**静默早退**（`addLinkedDevice` 也会被单机模式调用，
    // 那里没有 gcs_server）⇒ 必须配一个才观测得到"拉没拉"。用必然被拒的端口，不发真实流量。
    keyMgr->setServerUrl(QStringLiteral("http://127.0.0.1:1"));

    // ⚠️ 必须带 context（本仓禁用了 contextless connect，`qobject.h` 那个候选只收 5 参）。
    // ‼️ context 用**栈上**的 guard，**不是** crypto：crypto 是单例、进程内永不析构，
    //    拿它当 context 会让这个捕获 `&requested` 的 lambda 活过本函数 ⇒ 后续任何一次
    //    `fetchKeys` 都会写进已析构的栈帧。既有用例连的对象都会析构，所以没踩到这个坑。
    QList<DeviceID> requested;
    QObject guard;
    QObject::connect(keyMgr, &DeviceKeyManager::keysRequested, &guard,
                     [&requested](const QList<DeviceID>& ids) { requested += ids; });

    crypto->addLinkedDevice(hasKeyId); // 已有本地密钥 ⇒ 不拉
    QVERIFY2(requested.isEmpty(), "已有本地密钥的 ID 不得触发拉取");

    crypto->addLinkedDevice(noKeyId); // 新加入且无密钥 ⇒ 拉这一个
    QCOMPARE(static_cast<int>(requested.size()), 1);
    QCOMPARE(requested.first(), noKeyId);

    // 重复添加同一个 ID 不得重复拉 —— `_fetchOverview` 每 2s 重推同一份清单，
    // 若只判 `hasKey`，"服务端没有这份密钥"会变成每轮重拉一次。
    requested.clear();
    crypto->addLinkedDevice(noKeyId);
    QVERIFY2(requested.isEmpty(), "已在 _linkedDevices 里的 ID 不得重复触发拉取");

    // ---- 把上面那次拉取的 HTTP 副作用在**本用例内**消化掉 ----
    // ‼️ 本用例的 `_serverUrl` 是**显式设过**的（见上方），所以上面那次是真的发了一个请求。
    //    （`fetchKeys` 未配置时静默早退——Task 6 的 Ruling AD；本用例正是因为配了才观测得到。）
    //    这个 reply 归属单例的 `_networkManager` ——不随用例析构——它的失败日志若漂到下一个
    //    用例的事件循环里，会在那个用例的 strict-mode 日志检查上变红（一条与它毫无关系的警告）。
    // 允许那条失败警告出现。⚠️ `ignoreLogMessage` 是**整条用例豁免**，不是"匹配即消费"：
    //    规则收在 `_expectedLogMessages->ignored`（`UnitTest.cc` 的 `ignoreLogMessage`），
    //    比对时命中即跳过、**不标记已消费**（同文件的 `isIgnored` lambda），整表只在 `init()` 清空。
    //    "匹配一次就失效"那是 `expectLogMessage` 的 `consumedMessageIndices` 机制，两者不是一回事。
    //    ⇒ 本行一旦写下，本用例内此后**每一条**同类别同级别的 `fetchKeys failed` 都被放过；
    //    要精确到条数请改用 `expectLogMessage` + `verifyExpectedLogMessage`。
    ignoreLogMessage("MAVLink.Crypto.DeviceKeyManager", QtWarningMsg,
                     QRegularExpression("fetchKeys failed"));
    absorbPendingKeyFetches(crypto, 1);

    // 还原单例的 serverUrl：它是 CryptoController 的值成员，本用例改了就一直在。
    keyMgr->setServerUrl(QString());
}

// `isInManifest` 的取清单口径必须与取清单那几处**逐字相同**：
// `_monitorListActive ? _monitorDevices : _linkedDevices`。
// 本用例专钉最容易写错的**半**：清单"生效但为空"时，一个明明在 `_linkedDevices` 里的 ID
// **不算**在清单内。写成 `_monitorDevices.isEmpty() ? … : _monitorDevices` 会在这里变红，
// 而那正是"签出释出最后一架之后把它原地登记回去"的那个 bug。
void CryptoTest::_testIsInManifestUsesMonitorListActiveNotEmptiness()
{
    CryptoController* crypto = CryptoController::instance();
    const DeviceID id = 10001048;

    crypto->removeLinkedDevice(id);
    crypto->addLinkedDevice(id); // 进 `_linkedDevices`

    // ⚠️ 这里**不**先断言"未推过清单时回退 `_linkedDevices`"：那条断言要的是"进本用例时闩为
    //    false"，而闩的复位路径（`init()` 每格无条件调 `setResponsibleParty`）是**另一件事**
    //    ——本用例要钉的是 `isInManifest` 的**取清单口径**，不是闩的初值。绑在一起的话，
    //    将来那条复位路径断掉时，本用例会以"前提取值不对"的名义红，指错方向。
    //    下面用 `setMonitorDevices` 把两种取值都显式钉住，不依赖任何前序状态。
    crypto->setMonitorDevices(QVariantList(), 0);
    QVERIFY2(crypto->monitorListActiveForTest(), "setMonitorDevices 之后清单必须生效");
    QVERIFY2(!crypto->isInManifest(id),
             "生效的空清单 ⇒ 清单内为空，`_linkedDevices` 不参与");

    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(id) }, 0);
    QVERIFY2(crypto->isInManifest(id), "清单里有的 ID 必须在清单内");

    // 复位：把清单内容与 `_linkedDevices` 清干净。闩本身不必在这里处理——本文件 `init()`
    // 每格都**无条件**调 `setResponsibleParty`（传 true，但被调函数不判实参，见
    // `CryptoController::setResponsibleParty` 内那块清闩），故下格开头闩恒为 false。
    crypto->setMonitorDevices(QVariantList(), 0);
    crypto->removeLinkedDevice(id);
}

// 接收权限前置闸（2026-11-10 用户裁定）：报文被处理的前提是 deviceID 在本端权限范围内。
// 判据：已释放 ⇒ 拒绝；`_linkedDevices` ∪ `_monitorDevices` 内 或 本地有密钥 ⇒ 放行；其余 ⇒ 拒绝。
//
// ⚠️ 每一支都必须在**无密钥**下问，否则只能证明 ③（本地密钥），证明不了集合这一支。
void CryptoTest::_testIsDeviceAuthorized()
{
    CryptoController* const crypto = CryptoController::instance();
    DeviceKeyManager* const keyMgr = crypto->deviceKeyManager();
    const DeviceID id = makeDeviceID(0, 0, 0x77, 0x01);
    QVERIFY(hasValidSignatureBit(id));

    // 不配 gcs_server：`addLinkedDevice` / `setMonitorDevices` 对无密钥设备会触发批量拉取，
    // 空地址时静默早退（`.cc` 里那条 `qCDebug`），不产生 strict-mode 打红的警告。
    keyMgr->setServerUrl(QString());

    // 初态：两个集合都没有它、无密钥 ⇒ 拒绝。
    crypto->removeLinkedDevice(id);
    keyMgr->removeKey(id);
    // 空清单也是生效清单 ⇒ 明确"两个集合里没有它"。
    crypto->setMonitorDevices(QVariantList(), 3000);
    QVERIFY2(!crypto->isDeviceAuthorized(id), "两个集合外且无密钥必须拒绝");

    // 集合之一：`_linkedDevices`（站点接手 / 单机本地密钥源）⇒ 放行。
    crypto->addLinkedDevice(id);
    QVERIFY2(crypto->isDeviceAuthorized(id), "_linkedDevices 内必须放行（无密钥也算）");
    crypto->removeLinkedDevice(id);
    QVERIFY2(!crypto->isDeviceAuthorized(id), "移出 _linkedDevices 且无密钥 ⇒ 必须拒绝");

    // 集合之二：`_monitorDevices`（航线监控员视图）⇒ 放行；清空后 ⇒ 拒绝。
    QVariantList monitorIds;
    monitorIds.append(QVariant(static_cast<uint>(id)));
    crypto->setMonitorDevices(monitorIds, 3000);
    QVERIFY2(crypto->isDeviceAuthorized(id), "_monitorDevices 内必须放行（无密钥也算）");
    crypto->setMonitorDevices(QVariantList(), 3000);
    QVERIFY2(!crypto->isDeviceAuthorized(id), "清单清空且无密钥 ⇒ 必须拒绝");

    // ‼️ 并集判据的判别点（2026-11-10 review）：监控清单生效（`_monitorListActive` 为 true）时，
    //    `isInManifest()` 只看 `_monitorDevices`；此时站点操作员接手、但不在航线名册里的飞机
    //    **必须仍被授权**。改用 `_manifestLocked()` 判权限 ⇒ 本断言变红。
    //    （同机双角色：先开过 RomView，再在站点视图接手。）故这里必须无密钥。
    crypto->addLinkedDevice(id);
    QVERIFY2(!crypto->isInManifest(id), "前置：监控清单生效时 isInManifest 只看 _monitorDevices");
    QVERIFY2(crypto->isDeviceAuthorized(id), "监控清单生效时，站点接手的飞机仍须授权");
    crypto->removeLinkedDevice(id);

    // ③ 本地密钥本身是授权证据（无集合、无签出记号）⇒ 放行。
    keyMgr->cacheKey(id, testKey());
    QVERIFY2(crypto->isDeviceAuthorized(id), "本地有密钥必须放行");

    // 已释放 ⇒ 拒绝，且优先于「本地有密钥」这一证据；释放必须把密钥删掉。
    // （`releaseDevice` 的成员资格闸接受"仅本地有密钥"这一种本地状态。）
    crypto->releaseDevice(id);
    QVERIFY2(!crypto->isDeviceAuthorized(id), "已释放设备必须拒绝");
    QVERIFY2(!keyMgr->hasKey(id), "释放必须删密钥（否则本用例只测到了黑名单）");
    keyMgr->cacheKey(id, testKey());
    QVERIFY2(!crypto->isDeviceAuthorized(id), "已释放设备的旧密钥不得恢复授权");

    // 重新认领（站点接手 / 名册重新包含）⇒ 撤销黑名单、恢复放行。
    crypto->addLinkedDevice(id);
    QVERIFY2(crypto->isDeviceAuthorized(id), "重新认领后必须恢复");

    // 非法 deviceID 与坏签名位（incompat_flags.bit0 必须为 0）恒拒绝——即便在集合内。
    QVERIFY(!crypto->isDeviceAuthorized(kInvalidDeviceID));
    QVERIFY(!crypto->isDeviceAuthorized(static_cast<DeviceID>(id | 0x01000000u)));

    crypto->removeLinkedDevice(id);
    keyMgr->removeKey(id);
}

// 上行加密心跳节拍（2026-11-10 用户裁定）。语义三条：
//   ① 非加密部署：行为与改动前完全一致（恒放行，不看 deviceID、不看 n）；
//   ② bootstrap：本端**是该机引入方**（`isInitiatorFor`）且收到它的明文待命心跳 ⇒
//      不受 n 限制，1 Hz 放行，直到收到首条认证通过的加密下行心跳（或 10s 超时）；
//   ③ 稳态：此后累计收到 n 条加密下行心跳才上行一条加密心跳。n=0 关闭稳态上行。
// 目的：mavp2p 部署下，无指令权的 QGC（qgc1）不扰动链路；PX4 重启后可被引入方（qgc2）干净重建。
void CryptoTest::_testGcsHeartbeatTicking()
{
    CryptoController* const crypto = CryptoController::instance();

    // beginLinking / confirmLinking / returnToStandby 都会打 Debug 日志（strict mode 下算未预期）。
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |beginLinking|linking confirmed|return to standby"));

    // 设置项接线：JSON 的类型/默认值/范围在生成期校验，这里钉"运行时真的有一个名为
    // `qgcUplinkHeartbeatRatio` 的 Fact 且缺省为 1"。默认 1 是安全侧——直接加密链路下
    // PX4 的 GCS 心跳超时是 2.5s，任何 n>1 都会让它周期性判失联。
    // （`UnitTest::init()` 每格清 QSettings ⇒ 这里读到的是元数据缺省值，不是残留用户值。）
    QCOMPARE(SettingsManager::instance()->mavlinkSettings()->qgcUplinkHeartbeatRatio()->rawValue().toInt(), 1);

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    // 清空上一格残留的节拍表：`beginLinking` 会给每个目标补建一条空记录，前面几十格留下的
    // 条目不会自己消失。`setResponsibleParty(false)` 是会话边界，它清整张表。
    crypto->setResponsibleParty(false);
    // `setResponsibleParty` 顺带把起/终维打回「未确定」⇒ `isInitiatorFor` fail-open，
    // 这正是本端作为引入方的正常工作形态（站点视图还没推第一轮名单时的同一档）。
    // ‼️ 别在这里调 `setInitiatorDevices(QVariantList())`：空名单**同样生效**（fail-closed），
    //    a 立刻失去指令权，`beginLinking` 会停在 Standby。
    crypto->setResponsibleParty(true);
    crypto->setCryptoEnabled(false);

    const DeviceID a = 0x0A0B0C0Du;  // 本端要引入并操作的那一架
    const DeviceID b = 0x0A0B0C0Eu;  // 旁观的一架（本端有密钥、但不是 Active）
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 0);

    // ---- ① 非加密：恒放行 ----
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 1));
    QVERIFY2(crypto->shouldSendGcsHeartbeat(kInvalidDeviceID, 1),
             "非加密部署不得因 deviceID 无效而拦截上行心跳");
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 0));

    // ---- 加密但尚未建链：一律不放行 ----
    crypto->setCryptoEnabled(true);
    QVERIFY(!crypto->shouldSendGcsHeartbeat(a, 1));
    QVERIFY(!crypto->shouldSendGcsHeartbeat(kInvalidDeviceID, 1));

    // ---- ② bootstrap 装配 → 自动建链 → 放行 ----
    // ‼️ 这三步复现的是生产顺序（`MAVLinkProtocol.cc` 同一帧内 noteStandbyHeartbeat 紧跟
    //    beginLinking）。若 beginLinking 在锁内重置了 `bootstrapArmed`，下面两条断言全红
    //    ——那正是 review 抓到的 P0-1（引导窗口被自动建链当场抹掉，qgc2 永远发不出首帧）。
    crypto->noteStandbyHeartbeat(a);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 1);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->deviceKeyManager()->cacheKey(b, testKey());
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), a);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 1);   // 只补空条目，不重建已有状态
    QVERIFY2(crypto->shouldSendGcsHeartbeat(a, 10),
             "bootstrap 被 beginLinking 清掉了：引入方发不出首帧");
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 10, /*immediate=*/true));

    // bootstrap 不受 n 限制，也不被消费：连发多帧仍在引导窗口内。
    crypto->consumeGcsHeartbeatSlot(a);
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 10));
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 0));

    // ---- ③ 首条加密下行心跳结束 bootstrap ⇒ 稳态按 n 计数 ----
    crypto->noteDownlinkHeartbeat(a);
    QVERIFY2(!crypto->shouldSendGcsHeartbeat(a, 10), "bootstrap 应在收到加密下行心跳后结束");
    QVERIFY2(!crypto->shouldSendGcsHeartbeat(a, 10, /*immediate=*/true),
             "immediate 只允许在 bootstrap 期放行，不得绕过稳态节拍");
    for (int i = 1; i < 10; ++i) {
        crypto->noteDownlinkHeartbeat(a);
    }
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 10));
    crypto->consumeGcsHeartbeatSlot(a);
    QVERIFY2(!crypto->shouldSendGcsHeartbeat(a, 10), "消费后计数必须归零，否则会逐帧放行");

    // n=1：每条下行心跳都放行一条上行（直接加密链路部署的缺省口径）。
    crypto->noteDownlinkHeartbeat(a);
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 1));

    // ---- ④ 单槽：只有当前 Active 的飞机可上行 ----
    QVERIFY(!crypto->shouldSendGcsHeartbeat(b, 0));
    // 旁观设备的加密下行**也要**记账：晚到的非引入方（降落站）从没见过明文待命心跳，
    // 它的建链通行证就是这条记录（见 `_testIntroducerGate` 的晚到加入路径）。
    // 记账不影响上行权——`shouldSendGcsHeartbeat` 先验 Active，b 仍被拒。
    crypto->noteDownlinkHeartbeat(b);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 2);
    QVERIFY(!crypto->shouldSendGcsHeartbeat(b, 0));
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 1));   // a 的稳态计数不受 b 影响

    // ---- ④b 非引入方：即使有**新鲜**加密下行也一条不发（2026-11-10 用户裁定）----
    // PX4 把任何一条合法加密上行都当作引入 ⇒ 非引入方只要发，PX4 重启的那一刻就可能
    // 被它引入；滴答只能压低频率、关不死这个窗口。故与 ratio、immediate 均无关。
    crypto->setIntroducerDevices(QVariantList{});
    crypto->noteDownlinkHeartbeat(a);                // 计数、新鲜度都满足
    QVERIFY2(!crypto->shouldSendGcsHeartbeat(a, 1), "非引入方发了上行心跳 ⇒ PX4 重启时会被它引入");
    QVERIFY(!crypto->shouldSendGcsHeartbeat(a, 10));
    QVERIFY(!crypto->shouldSendGcsHeartbeat(a, 10, /*immediate=*/true));
    // 恢复为引入方（本用例后半段 ⑤–⑧ 都要走 bootstrap/稳态）
    crypto->setIntroducerDevices(QVariantList{ static_cast<uint>(a) });
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 1));

    // ---- ⑤ 明文待命心跳重新装配 bootstrap（PX4 重启 / 回待命的唯一信号）----
    // 当前稳态计数是 1（n=10 ⇒ 不放行）；明文心跳后必须立刻放行，不得再等下一条下行心跳。
    QVERIFY(!crypto->shouldSendGcsHeartbeat(a, 10));
    crypto->noteStandbyHeartbeat(a);
    QVERIFY(crypto->shouldSendGcsHeartbeat(a, 10));

    // ---- ⑥ 回待命 ⇒ **活跃目标**的条目清空（不得跨会话残留）----
    // 旁观设备（b）的条目留着：它是"曾收到该机加密下行"的通行证，与活跃槽位无关。
    crypto->returnToStandby();
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 1);

    // ---- ⑦ 收回指令权（责任方）⇒ 整张表清空（会话边界，含旁观条目）----
    crypto->noteStandbyHeartbeat(a);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 2);
    crypto->setResponsibleParty(false);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 0);

    // ---- ⑧ 名单缩小 ⇒ 只保留仍在名单内的 ----
    crypto->setResponsibleParty(true);
    crypto->noteStandbyHeartbeat(a);
    crypto->noteStandbyHeartbeat(b);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 2);
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 1);
    crypto->setInitiatorDevices(QVariantList());

    // 复原（单例 + 全局设置跨用例共享）
    crypto->setCryptoEnabled(false);
    crypto->returnToStandby();
    crypto->setResponsibleParty(true);
    crypto->resetIntroducerScopeForTest();
    crypto->setNowMsForTest(-1);
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
    crypto->resetReplay(a);
    crypto->resetReplay(b);
}

void CryptoTest::_testSafetyUplinkBypassesTiers()
{
    // 规范 §3.1.1 右列：红档与黄（持续）档暂停常规上行，但安全类指令（回航/备降/迫降）
    // 仍可盲发；前提是角色闸通过且**本任期已发过至少一帧**（R5 的「刚取得控制权不许盲发」）。
    CryptoController* const crypto = CryptoController::instance();

    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("beginLinking|linking confirmed|return to standby"));
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setResponsibleParty(false);
    crypto->setResponsibleParty(true);
    crypto->setCryptoEnabled(true);

    const DeviceID a = 0x0A0B0C31u;
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    crypto->setIntroducerDevices(QVariantList{ static_cast<uint>(a) });
    crypto->resetReplay(a);

    const qint64 base = QDateTime::currentMSecsSinceEpoch();
    crypto->setNowMsForTest(base);

    crypto->noteStandbyHeartbeat(a);   // 握手期：放行根帧
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QVERIFY2(!crypto->allowsSafetyUplink(a), "还没发出任何上行 ⇒ 不允许盲发（R5）");
    uint64_t root = 0;
    QVERIFY(crypto->nextOutgoingCounter(root));

    crypto->noteDownlinkHeartbeat(a);  // 链路建起来 ⇒ 握手期结束，绿档
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    QVERIFY(crypto->allowsUplink(a));
    QVERIFY(crypto->allowsSafetyUplink(a));

    crypto->setNowMsForTest(base + 6000);  // 黄（持续）
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::YellowSustained);
    QVERIFY2(!crypto->allowsUplink(a), "黄（持续）暂停常规上行");
    QVERIFY2(crypto->allowsSafetyUplink(a), "安全类指令在黄（持续）档仍可盲发");

    crypto->setNowMsForTest(base + 11000);  // 红
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Red);
    QVERIFY(!crypto->allowsUplink(a));
    QVERIFY(crypto->allowsSafetyUplink(a));

    crypto->setNowMsForTest(-1);
    crypto->releaseDevice(a);
}

void CryptoTest::_testUplinkLightMatchesGate()
{
    // 规范 §3.1.1 节末「界面灯」（2026-11-24 接线）：**灯与闸同源**。本格钉三件事：
    //   ① `tier` 逐档取自 `uplinkTier()`，且「灯 ∈ {绿, 黄}」⇔ `allowsUplink`
    //      （握手期除外——**首次**建链时 tier 还是灰，但闸因根帧豁免而放行，界面另有「握手」态）；
    //   ② 角色 / 握手两维如实报告：非指令权方的灯**不得**是绿（否则就是
    //      「灯绿却发不出去」，规范 §3.1.1「与角色闸的合成关系」）；
    //   ③ 新鲜度的**清除点**逐个钉住（回待命 / 会话边界 / 建链失败），且清完落**红**档。
    CryptoController* const crypto = CryptoController::instance();

    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("beginLinking|linking confirmed|return to standby"));
    // ③ 的最后一格会调 `failLinking`，它按设计打一条 qCWarning。
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtWarningMsg,
                     QRegularExpression("linking failed"));
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setResponsibleParty(false);
    crypto->setResponsibleParty(true);
    crypto->setCryptoEnabled(true);

    // ‼️ 用一个**别处没用过**的 deviceID：`_everLinked` 是进程级的（唯一移除点是
    //    `releaseDevice`，本格末尾才调，开头必然还在），复用别的用例用过的 id 就测不到
    //    「灰档起步」。同理**不**在开头调 `releaseDevice`：
    //    未关联的 id 会打一条告警，strict 模式下直接判失败（而它删密钥的行为又必须在
    //    装密钥之前——两头都不讨好，换个干净 id 最省事）。
    const DeviceID a = 0x0A0B0C77u;
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    crypto->setIntroducerDevices(QVariantList{ static_cast<uint>(a) });
    crypto->resetReplay(a);

    const qint64 base = QDateTime::currentMSecsSinceEpoch();
    crypto->setNowMsForTest(base);

    // 灰档：从未收到该机的加密下行 ⇒ 本表不约束，闸仍不放行（§2.5.1）。
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("crypto").toBool(), true);
        QCOMPARE(l.value("roleAllowed").toBool(), true);
        QCOMPARE(l.value("handshake").toBool(), false);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("gray"));
        QVERIFY(!crypto->allowsUplink(a));
    }

    // 握手期（**首次**建链）：`tier` 仍是灰，但闸因根帧豁免而放行 ⇒ 界面必须用 `handshake`
    // 区分，否则会出现「灯灰却发得出」这种看似矛盾的画面。
    crypto->noteStandbyHeartbeat(a);
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    uint64_t root = 0;
    QVERIFY(crypto->nextOutgoingCounter(root));
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("handshake").toBool(), true);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("gray"));
        QVERIFY2(crypto->allowsUplink(a), "握手期由根帧豁免放行——灯靠 handshake 位解释");
    }

    // 绿档：链路建起来，握手位清除。
    crypto->noteDownlinkHeartbeat(a);
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("handshake").toBool(), false);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("green"));
        QVERIFY(crypto->allowsUplink(a));
    }

    // 黄档（2–5 s）：**灯黄但常规上行仍放行**（宽限）——灯色不是"禁发"的同义词。
    crypto->setNowMsForTest(base + 3000);
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("yellow"));
        QVERIFY(crypto->allowsUplink(a));
    }

    // 黄（持续）5–10 s：暂停常规上行，安全类仍可盲发。
    crypto->setNowMsForTest(base + 6000);
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("yellowSustained"));
        QVERIFY(!crypto->allowsUplink(a));
        QVERIFY(crypto->allowsSafetyUplink(a));
    }

    // 红 > 10 s：只留安全类盲发。
    crypto->setNowMsForTest(base + 11000);
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("red"));
        QVERIFY(!crypto->allowsUplink(a));
        QVERIFY(crypto->allowsSafetyUplink(a));
    }

    // 角色闸：本端不再持有该机指令权 ⇒ 即使下行新鲜，灯也**不得**回报 roleAllowed=true
    // （界面据它把灯画成「无权限」，而不是绿）。
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkLight(a).value("tier").toString(), QStringLiteral("green"));
    crypto->setInitiatorDevices(QVariantList{});
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("roleAllowed").toBool(), false);
        QVERIFY2(!crypto->allowsUplink(a), "非指令权方任何档位都不发常规上行");
    }

    // 非法 deviceID（0 / 签名位置位，规范 §1.4 同一口径）：`roleAllowed` 为假、`tier` 回落灰；
    // 未加密部署：`crypto` 为假，界面据此**隐藏**（不是灰灯）。
    {
        const QVariantMap l = crypto->uplinkLight(kInvalidDeviceID);
        QCOMPARE(l.value("crypto").toBool(), true);
        QCOMPARE(l.value("roleAllowed").toBool(), false);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("gray"));
    }
    {
        const QVariantMap l = crypto->uplinkLight(0x01000000u);   // incompatFlag bit0 = 1
        QCOMPARE(l.value("roleAllowed").toBool(), false);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("gray"));
    }
    crypto->setCryptoEnabled(false);
    QCOMPARE(crypto->uplinkLight(a).value("crypto").toBool(), false);
    crypto->setCryptoEnabled(true);

    // ③ 三个清除点。每次都先把新鲜度点亮，判据才有判别力；清完必须是**红**档，
    //    不是灰档——「曾建过链、如今断了」与「从未建过链」是两回事。
    //
    // ① 回待命（让出上行权）。`returnToStandby` 只清**当前 Active 那一架**的条目，
    //    而上面那次 `setInitiatorDevices({})` 已经把 Active 收走了（该函数见到 Active 者
    //    不在新名单里也会让位）⇒ 先重新把 a 建到 Active，判据才作用在 a 上。
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    crypto->returnToStandby();
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Red);

    // ② 会话边界（让出上行权）：先把 a 拿回指令权并建链，再翻转责任方。
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    crypto->setResponsibleParty(false);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Red);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);   // 收回发言权当场降回待命
    crypto->setResponsibleParty(true);

    // ③ 建链失败：同上再建一次，然后让它失败。
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    crypto->failLinking(QStringLiteral("test"));
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Red);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);

    crypto->setNowMsForTest(-1);
    // 复位本格动过的全局开关（`init()` 不管这两样）：否则后续用例会继承
    // 「加密部署 + 引入方名单已生效」这两个前提。
    crypto->setCryptoEnabled(false);
    crypto->setIntroducerDevices(QVariantList{});
    crypto->releaseDevice(a);
}

void CryptoTest::_testUplinkTierSurvivesInitiatorListShrink()
{
    // 2026-11-24 用户实测：qgc1 上同一架飞机的灯**红圈、绿圈交替**。
    // 根因：`uplinkTier()` 读的新鲜度原先只存在 `_gcsHeartbeat` 条目里，而
    // `setInitiatorDevices` 在名单收窄时**删掉整条**（那是为 bootstrap 服务的、有
    // ⑦⑧ 两格钉住的设计，不能改）。监控员/非起飞站的 QGC **每 2 s** 整份重推一次
    // 空名单 ⇒ 条目被删（红档）⇒ 下一条加密心跳又插回来（绿档）⇒ 来回跳。
    // 本格钉两件事：
    //   ① 删除节拍条目**不得**改变分档（另几个清除点——回待命 / 会话边界 / 建链失败——
    //      在 `_testUplinkLightMatchesGate` 里逐格钉）；
    //   ② `_recentEncryptedDownlink()`（非引入方的「搭车」建链闸）读的是**同一个量**，
    //      因此名单重推也不能把它清掉，否则非引入方会在每次名单收缩后白等 2 s。
    CryptoController* const crypto = CryptoController::instance();

    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("beginLinking|linking confirmed|return to standby"));
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setResponsibleParty(false);
    crypto->setResponsibleParty(true);
    crypto->setCryptoEnabled(true);

    // 又一个**别处没用过**的 id（`_everLinked` 进程级、本格不调 `releaseDevice` 所以只增，
    // 同上一格的注释）。
    const DeviceID a = 0x0A0B0C78u;
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });
    crypto->setIntroducerDevices(QVariantList{ static_cast<uint>(a) });
    crypto->resetReplay(a);

    const qint64 base = QDateTime::currentMSecsSinceEpoch();
    crypto->setNowMsForTest(base);

    // 收到一条认证加密下行心跳 ⇒ 绿档，条目被建出来。
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    const int before = crypto->gcsHeartbeatEntryCountForTest();
    QVERIFY(before >= 1);

    // 名单收缩（QML 每 2 s 一次）⇒ 节拍条目被删（已有 ⑧ 格钉住这一点）……
    crypto->setInitiatorDevices(QVariantList{});
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), before - 1);
    // ……但**分档不能跟着掉成红档**：新鲜度是链路事实，与"本端此刻持不持权"无关。
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    {
        const QVariantMap l = crypto->uplinkLight(a);
        QCOMPARE(l.value("tier").toString(), QStringLiteral("green"));
        QCOMPARE(l.value("roleAllowed").toBool(), false);   // 角色如实为"无权限"
    }

    // 再推两轮（证明不是"只扛住一次"）。
    crypto->setInitiatorDevices(QVariantList{});
    crypto->setInitiatorDevices(QVariantList{});
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);

    // 时刻表确实在被"老化"：+11 s 判红（而不是永远绿）。
    crypto->setNowMsForTest(base + 11000);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Red);

    // 链路侧事件才作废新鲜度：明文待命（PX4 重启/回待命）⇒ 立刻红档。
    crypto->setNowMsForTest(base);
    crypto->noteStandbyHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Red);
    // 下一条加密下行心跳重新点亮。
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);

    // ② 搭车建链闸读同一个量：非引入方在「心跳 → 名单收缩 → 重新拿到指令权」之后，
    //    只要心跳还在 2 s 窗口内，`beginLinking` 就必须放行（判据是那条日志文案
    //    「搭车（近期加密下行已确认）」所代表的路径，这里用状态 Active 观察）。
    //    ⚠️ 旧实现读 `_gcsHeartbeat`：中间的 `setInitiatorDevices({})` 会把条目删掉 ⇒
    //    这一步会停在 Standby（本格因此在 2026-11-24 前会是红的）。
    crypto->setInitiatorDevices(QVariantList{});
    crypto->setIntroducerDevices(QVariantList{});          // 本端不是场内引入方
    crypto->setNowMsForTest(base + 1000);                  // 仍在 2 s 窗口内
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a) });   // 指令权回来
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    crypto->setNowMsForTest(-1);
    crypto->returnToStandby();                             // 别把 Active 留给后续用例
    crypto->deviceKeyManager()->removeKey(a);
    // ‼️ 不调 `releaseDevice(a)`：本格从未把这架关联进本端（无 `_linkedDevices` 条目），
    //    它会打一条「该 deviceID 未与本端关联」的告警，strict mode 直接判失败。
    //    残留的 `_everLinked` / `_lastDownlinkHbAtMs` 无害——本 id 是本格专用的。
    crypto->setIntroducerDevices(QVariantList{});
}

void CryptoTest::_testStandbyHandshakeClearsWatermarks()
{
    // 规范 §2.5.1 R1（2026-11-23）：持上行权限的一方收到明文待命 ⇒ 清双向水位，下一帧
    // 即随机根 X；节流窗口内不重复触发；窗口到期仍只见到明文时**不重新随机**（续发 +2）；
    // 本端正在飞另一架时，其它飞机的待命不得抢槽。
    CryptoController* const crypto = CryptoController::instance();

    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("beginLinking|linking confirmed|return to standby|standby heartbeat"));
    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setResponsibleParty(false);
    crypto->setResponsibleParty(true);
    crypto->setCryptoEnabled(true);

    const DeviceID a = 0x0A0B0C21u;
    const DeviceID b = 0x0A0B0C22u;
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->deviceKeyManager()->cacheKey(b, testKey());
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) });
    crypto->setIntroducerDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) });
    crypto->resetReplay(a);
    crypto->resetReplay(b);

    const qint64 base = QDateTime::currentMSecsSinceEpoch();
    crypto->setNowMsForTest(base);

    // 造一条既有会话：下行 2000、上行 2001。
    crypto->commitIncoming(a, 2000);
    crypto->noteDownlinkHeartbeat(a);
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    uint64_t c1 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c1));
    QCOMPARE(c1, 2001ull);

    // 明文待命 ⇒ 双向清零；首帧改为 62 位随机奇数根 X；同机待命不打断自己的 Active 链路。
    crypto->noteStandbyHeartbeat(a);
    QVERIFY2(crypto->isIncomingAcceptable(a, 1999), "握手必须清下行水位");
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    uint64_t x = 0;
    QVERIFY(crypto->nextOutgoingCounter(x));
    QCOMPARE(x & 1ull, 1ull);
    QVERIFY2(x >= (1ull << 40), "首帧应是随机根 X，不是 2003（旧序列续值）");

    // 节流：5 s 内的第二条待命不再清零，序列按 +2 续。
    crypto->noteStandbyHeartbeat(a);
    uint64_t c3 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c3));
    QCOMPARE(c3, x + 2);

    // 窗口到期仍只收到明文 ⇒ 不取新随机，继续 +2。
    crypto->setNowMsForTest(base + 5001); // > kHandshakeThrottleMs（5 s）
    crypto->noteStandbyHeartbeat(a);
    uint64_t c4 = 0;
    QVERIFY(crypto->nextOutgoingCounter(c4));
    QCOMPARE(c4, c3 + 2);
    crypto->setNowMsForTest(base);

    // 槽位守卫：本端正 Active 在 a 上，b 的待命不得抢槽、也不得被当成握手放行。
    crypto->noteStandbyHeartbeat(b);
    QCOMPARE(crypto->activeDeviceID(), a);
    QVERIFY2(!crypto->allowsUplink(b), "未抢到槽的待命不得给 b 打开上行许可");

    // 握手期在收到首条认证加密下行心跳后结束，改由分档治理（此处应仍为绿档）。
    crypto->noteDownlinkHeartbeat(a);
    QCOMPARE(crypto->uplinkTier(a), CryptoController::UplinkTier::Green);
    QVERIFY(crypto->allowsUplink(a));

    crypto->setNowMsForTest(-1);
    crypto->releaseDevice(a);
    crypto->releaseDevice(b);
}

void CryptoTest::_testIntroducerGate()
{
    CryptoController* const crypto = CryptoController::instance();

    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |beginLinking|linking confirmed|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);
    crypto->setResponsibleParty(false);   // 清空上一格残留（含两维名单）
    crypto->setResponsibleParty(true);
    crypto->setCryptoEnabled(true);

    const DeviceID a = 0x0A0B0C11u;       // bit24=0，签名位合法
    const DeviceID b = 0x0A0B0C12u;       // 晚到的同一站：从没见过明文待命心跳
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->deviceKeyManager()->cacheKey(b, testKey());

    // ---- qgc1 形态：有指令权、无引入权（签入后的降落站）----
    crypto->setInitiatorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) });
    crypto->setIntroducerDevices(QVariantList{});
    QVERIFY(crypto->isInitiatorFor(a));
    QVERIFY2(!crypto->isIntroducerFor(a), "降落站不应有引入权");

    // ① PX4 待命（只有明文待命心跳）⇒ 非引入方不得建链。
    crypto->noteStandbyHeartbeat(a);
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QCOMPARE(crypto->activeDeviceID(), kInvalidDeviceID);
    // ‼️ 不只是"不建链"：非引入方在无近期加密下行时，**任何**上行都必须被拒
    //    （PX4 把任何一条合法加密上行都当引入，只挡心跳挡不住）。
    QVERIFY(!crypto->allowsUplink(a));

    // ①b 晚到加入：本端启动时链路已被引入方建好，**没有**明文待命心跳可收。
    //     唯一的通行证是"收到该机的认证加密下行"。条目须由这条记录自建
    //     ——按"是否为 Active"过滤会把它永远挡在 Standby（此时它还不是 Active）。
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 1);   // 前置：只有 a 那条
    crypto->noteDownlinkHeartbeat(b);
    QCOMPARE(crypto->gcsHeartbeatEntryCountForTest(), 2);
    crypto->beginLinking(b);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), b);
    crypto->returnToStandby();

    // ② 收到该机的加密下行 ⇒ 证明链路是别人建好的，允许**搭车**（上行 counter 由下行派生）。
    crypto->noteDownlinkHeartbeat(a);
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QCOMPARE(crypto->activeDeviceID(), a);
    // ‼️ 搭车 ≠ 可以上行：非引入方**一条心跳都不发**（2026-11-10 用户裁定）。
    QVERIFY2(!crypto->shouldSendGcsHeartbeat(a, 1), "非引入方只要发心跳，PX4 重启时就会被它引入");
    QVERIFY(!crypto->shouldSendGcsHeartbeat(a, 10, /*immediate=*/true));
    // 但**有新鲜加密下行**时可以上行（搭车发命令是合法用途：监控员的回航/降落指令）。
    QVERIFY2(crypto->allowsUplink(a), "搭车时若连命令都发不出去，监控员就失去了指令能力");

    // ③ PX4 重启（明文待命心跳）⇒ 非引入方当场让出 Active，且不许再建链。
    crypto->noteStandbyHeartbeat(a);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);

    // ③b 陈旧下行**不得**再当搭车通行证：超过 kDownlinkFreshnessMs 后必须拒绝。
    //     2026-11-10 实测形状：PX4 已停 20 多秒，本端仍凭旧记录建链并发出一条上行心跳。
    //     ⚠️ 建链闸（2 s）与上行许可分档（§3.1.1：2/5/10 s）是两件事——3 s 时不能建链，
    //        但上行许可按黄档仍放行；到 5 s 以上才暂停。
    const qint64 tierBase = QDateTime::currentMSecsSinceEpoch();
    crypto->setNowMsForTest(tierBase);
    crypto->noteDownlinkHeartbeat(a);
    crypto->setNowMsForTest(tierBase + 3000);
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    QVERIFY2(crypto->allowsUplink(a), "3 s 属黄档（2–5 s）：建链闸拒绝，但常规上行仍放行");
    crypto->setNowMsForTest(tierBase + 6000);
    QVERIFY2(!crypto->allowsUplink(a), "5–10 s 属黄（持续）：暂停常规上行");
    crypto->setNowMsForTest(-1);
    crypto->noteDownlinkHeartbeat(a);               // 重新变新鲜
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QVERIFY(crypto->allowsUplink(a));
    crypto->returnToStandby();

    // ③c 会话边界**不在**明文心跳这一层。
    //     `ReplayGuard` 只比 `counter > lastNonce`、没有会话概念；PX4 重启后 counter
    //     不保证单调（2026-11-10 实测：旧会话推到 3.298e18，新会话从 1.618e18 起）
    //     ⇒ 一直运行的 qgc1 会永久拒收，新起的 qgc2 因水位为空反而能接。
    //     但明文待命心跳**无认证**（不加密、无 counter/tag）：若拿它清水位，伪造一条
    //     明文帧就能诱使本端降水位、再重放旧加密帧（密钥未变，GCM 照过）。
    //     故会话边界判据在解密侧（`MAVLinkProtocol::_processEncryptedFrame`）：被水位
    //     拦下的**加密心跳**，GCM 通过且 EXT 的 GPS UTC 与本地时间相差 ≤5s 才清水位。
    //     本格钉的是负半边：明文待命心跳**不得**清水位（正半边见
    //     `MAVLinkCryptoFrameTest::_testSessionBoundaryLowersReplayWatermark`）。
    crypto->resetReplay(a);
    const uint64_t oldSessionCounter = 0x3000000000000000ull;
    const uint64_t newSessionCounter = 0x1600000000000000ull;
    QVERIFY(crypto->isIncomingAcceptable(a, oldSessionCounter));
    crypto->commitIncoming(a, oldSessionCounter);
    QVERIFY2(!crypto->isIncomingAcceptable(a, newSessionCounter),
             "前置：新会话的低 counter 必须被旧水位拒——否则本格测不到任何东西");
    crypto->noteStandbyHeartbeat(a);
    QVERIFY2(!crypto->isIncomingAcceptable(a, newSessionCounter),
             "明文待命心跳未经认证，不得据此清水位（否则伪造一条明文帧即可重放旧加密帧）");
    crypto->resetReplay(a);

    // ---- qgc2 形态：起飞档引入方 ----
    crypto->setIntroducerDevices(QVariantList{ static_cast<uint>(a) });
    QVERIFY(crypto->isIntroducerFor(a));
    // 2026-11-23：引入权只是**资格**；§2.5.1 规定「明文待命 / 加密下行两个事件皆未到
    // ⇒ 不发任何加密上行」。收到明文待命才进握手期、才放行根帧 X。
    QVERIFY2(!crypto->allowsUplink(a), "只有资格、没有事件时不得发（§2.5.1）");
    crypto->noteStandbyHeartbeat(a);
    QVERIFY2(crypto->allowsUplink(a), "收到明文待命 ⇒ 握手期放行根帧 X");
    crypto->beginLinking(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);
    QVERIFY2(crypto->shouldSendGcsHeartbeat(a, 10), "引入方在 bootstrap 期应放行");
    // 引入方在 Active 中再次收到明文待命心跳 ⇒ 保留 Active（重新引导），不让位。
    crypto->noteStandbyHeartbeat(a);
    QCOMPARE(crypto->state(), CryptoController::State::Active);

    // ④ 引入名单缩小 ⇒ 已装填的 bootstrap 当场失效（否则还能靠 10s 宽限继续发）。
    crypto->setIntroducerDevices(QVariantList{});
    QVERIFY(!crypto->shouldSendGcsHeartbeat(a, 10));

    // ⑤ 会话边界两维一起回「未确定」⇒ fail-open（单机模式不跑站点视图）。
    crypto->setResponsibleParty(false);
    QCOMPARE(crypto->state(), CryptoController::State::Standby);
    crypto->setResponsibleParty(true);
    QVERIFY2(crypto->isIntroducerFor(a), "信息不可得时必须 fail-open，否则单机模式一架都建不了");
    QVERIFY(crypto->isInitiatorFor(a));

    // 复原（单例跨用例共享）
    crypto->setCryptoEnabled(false);
    QVERIFY2(crypto->allowsUplink(a), "非加密部署必须完全放行（零变化）");
    crypto->returnToStandby();
    crypto->setInitiatorDevices(QVariantList());
    crypto->resetIntroducerScopeForTest();   // ‼️ 不要留空名单：那会让后续用例全变"非引入方"
    crypto->setNowMsForTest(-1);
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
    crypto->resetReplay(a);
    crypto->resetReplay(b);
}

// 监控清单**内容变化**时，只对尚无本地密钥的 ID 触发一次批量拉取（主动时机之二）。
void CryptoTest::_testSetMonitorDevicesFetchesOnlyMissing()
{
    CryptoController* crypto = CryptoController::instance();
    DeviceKeyManager* keyMgr = crypto->deviceKeyManager();

    const DeviceID cached = 10001048;
    const DeviceID missingA = 10000385;
    const DeviceID missingB = 10000030;

    // ‼️ 判据落在 `keysRequested` 上，而该信号在 `fetchKeys` 里**排在 `isConfigured()` 早退
    //    之后**（Task 6 的 Ruling AD）⇒ 不配 `_serverUrl` 时它**永远不会发**，"没收到"就同时
    //    意味着"没配服务器"，观测整体失效（本用例的 RED 阶段实测踩到过：把 `_serverUrl` 留空
    //    时三条断言全红，且红法与"实现没写"不可区分）。故必须配一个必然被拒的端口，只为让信号
    //    可达；**不发真实流量**（127.0.0.1:1 上没有任何监听）。
    // ⚠️ 显式设一遍而不依赖"Task 6 那个用例复原过"——本文件用例按 `.h` 的声明顺序执行，
    //    但顺序依赖是能免则免的东西。
    keyMgr->setServerUrl(QStringLiteral("http://127.0.0.1:1"));
    keyMgr->clearCache();
    keyMgr->cacheKey(cached, testKey());

    // 先把清单清空 ⇒ 下面那次非空推送**必定**是"内容变化"，与前面跑过什么无关。
    // （空清单 ⇒ `missing` 为空 ⇒ 本行本身一次 HTTP 都不发。）
    crypto->setMonitorDevices(QVariantList(), 5000);

    QList<DeviceID> requested;
    // ⚠️ context 必须是**能析构**的对象：`CryptoController` 是 `Q_APPLICATION_STATIC` 单例、
    //    进程内永不析构，拿它当 context 会让这个捕获 `&requested` 的 lambda 活过本栈帧。
    QObject guard;
    // ⚠️ 本仓禁用了 contextless connect（`qobject.h` 那个候选只收 5 参）。
    QObject::connect(keyMgr, &DeviceKeyManager::keysRequested, &guard,
                     [&requested](const QList<DeviceID>& ids) { requested += ids; });

    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(cached),
                                            static_cast<uint>(missingA),
                                            static_cast<uint>(missingB) }, 5000);

    // 顺序也要对：`_monitorDevices` 的顺序就是推上来的顺序。
    QCOMPARE(requested, QList<DeviceID>({ missingA, missingB }));

    // 收尾：把那次拉取的 HTTP 副作用在**本用例内**消化掉，并复原单例的 `_serverUrl`
    // （它是 `CryptoController` 的值成员，本用例改了就一直在）。
    ignoreLogMessage("MAVLink.Crypto.DeviceKeyManager", QtWarningMsg,
                     QRegularExpression("fetchKeys failed"));
    absorbPendingKeyFetches(crypto, 1);
    crypto->setMonitorDevices(QVariantList(), 5000);
    keyMgr->removeKey(cached);
    keyMgr->setServerUrl(QString());
}

// ‼️ 清单内容**没变**时不得重复拉：`routeTasksUpdated` 每轮都推，不判 `changed` 就是每轮一次 HTTP。
void CryptoTest::_testSetMonitorDevicesUnchangedDoesNotRefetch()
{
    CryptoController* crypto = CryptoController::instance();
    DeviceKeyManager* keyMgr = crypto->deviceKeyManager();

    const DeviceID first = 10000385;
    const DeviceID second = 10000030;

    keyMgr->setServerUrl(QStringLiteral("http://127.0.0.1:1")); // 理由同上一格
    keyMgr->clearCache();

    // 首推（**不**捕获）：把清单撑成 {first}。⚠️ `first` 刻意**不**预置密钥——若预置了，
    // 下面"删掉 `changed` 判据"的变异体在第二次推送时算出的 `missing` 仍为空 ⇒ 变异体也会
    // 全绿，本用例就退化成了装饰。
    crypto->setMonitorDevices(QVariantList(), 5000);
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(first) }, 5000);

    QList<DeviceID> requested;
    QObject guard;
    QObject::connect(keyMgr, &DeviceKeyManager::keysRequested, &guard,
                     [&requested](const QList<DeviceID>& ids) { requested += ids; });

    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(first) }, 5000);
    QVERIFY2(requested.isEmpty(), "集合未变不得重复触发拉取");

    // ‼️ **阳性对照**：把"没收到"与"这套观测整体是死的"分开。只断言"什么都没发生"的用例，
    //    在 `keysRequested` 压根没接上、或 `changed` 恒为 false 时**照样全绿**。
    // ⚠️ 期望值是**两个**不是 `{second}`：上面那次拉取发的是 127.0.0.1:1，必然失败 ⇒
    //    `first` 至今仍无本地密钥 ⇒ 两个都要拉。
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(first), static_cast<uint>(second) }, 5000);
    QCOMPARE(requested, QList<DeviceID>({ first, second }));

    ignoreLogMessage("MAVLink.Crypto.DeviceKeyManager", QtWarningMsg,
                     QRegularExpression("fetchKeys failed"));
    absorbPendingKeyFetches(crypto, 2); // 首推 1 次 + 阳性对照 1 次
    crypto->setMonitorDevices(QVariantList(), 5000);
    keyMgr->setServerUrl(QString());
}

// 清单为空 ⇒ 一次 HTTP 都不发（Review Focus #1）。
void CryptoTest::_testSetMonitorDevicesEmptyFetchesNothing()
{
    CryptoController* crypto = CryptoController::instance();
    DeviceKeyManager* keyMgr = crypto->deviceKeyManager();

    const DeviceID first = 10000385;
    const DeviceID second = 10000030;

    keyMgr->setServerUrl(QStringLiteral("http://127.0.0.1:1")); // 理由同上
    keyMgr->clearCache();

    // 先撑开成非空，让下面那次空推送**必定**是"内容变化"（否则 `changed` 为 false，
    // 空清单不发请求就成了假绿——那判的压根不是空清单这一格）。
    crypto->setMonitorDevices(QVariantList(), 5000);
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(first) }, 5000);

    QList<DeviceID> requested;
    QObject guard;
    QObject::connect(keyMgr, &DeviceKeyManager::keysRequested, &guard,
                     [&requested](const QList<DeviceID>& ids) { requested += ids; });

    crypto->setMonitorDevices(QVariantList(), 5000);
    QVERIFY2(requested.isEmpty(), "空清单必须一次 HTTP 都不发");

    // ‼️ **阳性对照**：紧接一次非空推送必须真的拉。否则"空清单不发"与"这套路径整个是死的"
    //    在断言上无法区分——而后者恰恰是最可能的实现错误（比如把拉取写进了错误的 `if`）。
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(second) }, 5000);
    QCOMPARE(requested, QList<DeviceID>({ second }));

    ignoreLogMessage("MAVLink.Crypto.DeviceKeyManager", QtWarningMsg,
                     QRegularExpression("fetchKeys failed"));
    absorbPendingKeyFetches(crypto, 2); // 撑开时 1 次 + 阳性对照 1 次
    crypto->setMonitorDevices(QVariantList(), 5000);
    keyMgr->setServerUrl(QString());
}

// ============================================================================================
// 监控员视图「任务完成 ⇒ 释出」（2026-11-24 定，规范 §2.7.2 i）
//
// 判据：某 deviceID 连续 `kMonitorReleaseConfirmPushes`（=2）次**成功推送**都不在 ③ 名册里
// ⇒ 它的任务已结束（服务端 Park 一次事务写 task→COMPLETED、uav→PARKED，后者不在在航白名单）
// ⇒ 走 `releaseDevice`（删密钥、清双向水位、移出登记集合、让出上行权）。
// 与站点视图「离开 view=site ⇒ 释出」是同一原语的两个判据，差异只在时机。
//
// 本组用例的判别力来自三处：
//   · 第一轮缺席**必须不释出**（否则「一次即释出」的实现也能过）；
//   · 第二轮缺席**必须释出**，且判据落在密钥真的被删（不是只看计数）；
//   · 中间回返必须清零（否则「缺席计数永不归零」的实现也能过）。
// ============================================================================================
void CryptoTest::_testMonitorRosterReleaseAfterConfirmPushes()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |linked device|released device|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID a = makeDeviceID(0, 0, 0xB2, 0x01);
    const DeviceID b = makeDeviceID(0, 0, 0xB2, 0x02);
    // 两架都先给密钥：没有密钥时 `releaseDevice` 的成员资格闸会早退，
    // 「密钥被删」这条判据就成了假绿（不是因为被释出，而是本来就没有）。
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->deviceKeyManager()->cacheKey(b, testKey());

    QSignalSpy releasedSpy(crypto, &CryptoController::monitorDeviceReleased);

    // 前提：两架都在名册里。
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) }, 3000);
    QCOMPARE(crypto->monitorDeviceCount(), 2);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 0);

    // ---- 第一轮缺席：只计数，不释出 ----
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a) }, 3000);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 1);
    QVERIFY2(crypto->deviceKeyManager()->hasKey(b),
             "第一轮缺席就删密钥 ⇒ 单轮脏响应会打断在飞链路（确认轮形同虚设）");
    QCOMPARE(releasedSpy.count(), 0);

    // ---- 第二轮缺席：释出 ----
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a) }, 3000);
    QVERIFY2(!crypto->deviceKeyManager()->hasKey(b), "连续两轮缺席必须释出（密钥被删）");
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 0);
    QCOMPARE(crypto->monitorDeviceCount(), 1);
    // 在名册的那一架不得被误释出。
    QVERIFY(crypto->deviceKeyManager()->hasKey(a));
    // 信号恰好一次、且带的是 b（视图侧据此关载具、清轨迹）。
    QCOMPARE(releasedSpy.count(), 1);
    QCOMPARE(releasedSpy.at(0).at(0).toUInt(), static_cast<uint>(b));

    // 复原：清名册 + 撤销 b 的「已释出」记号（撤销点是接手，不是 `removeLinkedDevice`）。
    crypto->setMonitorDevices(QVariantList(), 3000);
    crypto->addLinkedDevice(b);
    crypto->removeLinkedDevice(b);
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
}

void CryptoTest::_testMonitorRosterReturnCancelsRelease()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |linked device|released device|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID a = makeDeviceID(0, 0, 0xB4, 0x01);
    const DeviceID b = makeDeviceID(0, 0, 0xB4, 0x02);
    crypto->deviceKeyManager()->cacheKey(a, testKey());
    crypto->deviceKeyManager()->cacheKey(b, testKey());

    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) }, 3000);
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a) }, 3000);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 1);

    // ---- 回返：计数清零，不释出 ----
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a), static_cast<uint>(b) }, 3000);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 0);
    QVERIFY2(crypto->deviceKeyManager()->hasKey(b), "回返后计数没清零 ⇒ 下一次缺席会立刻触发释出");

    // ---- 再次缺席：必须重新从 1 数起（说明上一轮确实没留下半截计数） ----
    crypto->setMonitorDevices(QVariantList{ static_cast<uint>(a) }, 3000);
    QCOMPARE(crypto->monitorAbsentPushCountForTest(b), 1);
    QVERIFY2(crypto->deviceKeyManager()->hasKey(b), "第二次缺席的第一轮不得释出");

    crypto->setMonitorDevices(QVariantList(), 3000);
    crypto->deviceKeyManager()->removeKey(a);
    crypto->deviceKeyManager()->removeKey(b);
}

// ============================================================================================
// 释出必须清「握手期」标记（2026-11-24 补）
//
// `releaseDevice` 此前清 `_gcsHeartbeat` / `_everLinked` / `_lastHandshakeMs`，**漏了
// `_handshakeArmed`**。残留的置位会让该机日后重新认领时，`noteStandbyHeartbeat` 走
// 「已置位 ⇒ 不清水位」的重试分支 ⇒ 旧纪元双向水位原样保留 ⇒ 新纪元下行被判重放拒收
// （与 2026-11-24 观测到的「PX4 重新拉起后监控员迟到约 30 s」同一形态）。
// `returnToStandby` 一直清它，两条释出路径行为不一致——本格钉的就是这条缝。
// ============================================================================================
void CryptoTest::_testReleaseDeviceClearsHandshakeArmed()
{
    CryptoController* const crypto = CryptoController::instance();
    ignoreLogMessage("MAVLink.Crypto.CryptoController", QtDebugMsg,
                     QRegularExpression("registration |linked device|released device|return to standby"));

    crypto->returnToStandby();
    crypto->setRegistrationEnabled(false);

    const DeviceID dev = makeDeviceID(0, 0, 0xB3, 0x01);
    // 不给密钥：`noteStandbyHeartbeat` 的引入方分支在 `hasKey` 未命中时只置位、不建链，
    // 让本格的观测点只剩「握手期标记」一件事。
    crypto->deviceKeyManager()->removeKey(dev);
    // 先成为本端关联设备，否则 `releaseDevice` 的成员资格闸会早退、根本走不到清理段。
    crypto->addLinkedDevice(dev);

    // 前提：`init()` 已把责任方置 true，且引入名单处于 fail-open（`_introducerScopeValid=false`）
    // ⇒ 这条明文待命心跳会走引入方分支、置上握手期标记。
    crypto->noteStandbyHeartbeat(dev);
    QVERIFY2(crypto->handshakeArmedForTest(dev), "前提：握手期标记没置上 ⇒ 本格必假绿");

    crypto->releaseDevice(dev);
    QVERIFY2(!crypto->handshakeArmedForTest(dev),
             "释出后残留握手期标记 ⇒ 该机日后重新认领时，下一次握手会跳过「清双向水位」");

    // 复原：撤销「已释出」记号（撤销点是接手）。
    crypto->addLinkedDevice(dev);
    crypto->removeLinkedDevice(dev);
}

UT_REGISTER_TEST_LIGHTWEIGHT(CryptoTest, TestLabel::Unit)
