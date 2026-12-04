#include "DeviceStatusManager.h"

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QVariantMap>
#include <algorithm>

#include "Extensions/VTOLSafetyMessages.h"
#include "QGCLoggingCategory.h"
#include "Vehicle.h"
#include "VehicleLinkManager.h"

QGC_LOGGING_CATEGORY(DeviceStatusManagerLog, "Vehicle.DeviceStatus")

namespace {

constexpr int kSummaryV1Len = 23;  // type=0：29 类 × 3 bit = 11 B 位图
constexpr int kSummaryV2Len = 24;  // type=2：30 类 × 3 bit = 12 B 位图（含虚拟类 015）
constexpr int kVirtualClassBit = 29;

// 2026-12-04 用户裁定：类别 100（通信链路）需要一条显示层变通（见 `devices()`）。
constexpr int kCommLinkCode = 100;
constexpr int kStatusFail = 1;  // 字符串 `100`（b0 在左），数值 1
constexpr int kStatusOk = 7;    // 字符串 `111`

constexpr int kRespHeaderLen = 15;
constexpr int kPayloadLen = 227;
constexpr quint8 kInstanceAll = 0xFF;

// SUMMARY flags（03 §3.2）。只有 FULL_SNAPSHOT 参与重启判定；
// CHANGE_EVENT/MANIFEST_CHANGED 不再驱动查询（2026-12-02 裁定，见类头注释）。
constexpr quint8 kFlagFullSnapshot = 0x01;

// 记录公共头 flags（02 §1.11）：bit0 STATUS_IS_CLASS_LEVEL / bit1 TIMESTAMP_VALID /
// bit2 VALUE_INVALID / bit3 DEVICE_ID_VALID。
// ‼️ `VALUE_INVALID` 是 **bit2（0x04）**，不是 bit0：bit0 是「该记录没有实例级健康源、
//    status 沿用类别状态」。两者取反的后果是「数值不可用」提示正好打在了相反的那批记录上
//    （2026-12-01 审查发现，原实现按 0x01 读）。
constexpr quint8 kRecFlagValueInvalid = 0x04;
constexpr quint8 kRecFlagTimestampValid = 0x02;

quint16 leU16(const uint8_t* p)
{
    return static_cast<quint16>(p[0]) | (static_cast<quint16>(p[1]) << 8);
}

quint32 leU32(const uint8_t* p)
{
    return static_cast<quint32>(p[0]) | (static_cast<quint32>(p[1]) << 8) | (static_cast<quint32>(p[2]) << 16) |
           (static_cast<quint32>(p[3]) << 24);
}

QString resultText(int result)
{
    switch (result) {
        case 1:
            return QStringLiteral("未知设备类别");
        case 2:
            return QStringLiteral("实例越界");
        case 3:
            return QStringLiteral("设备清单未配置");
        case 4:
            return QStringLiteral("飞控组包失败");
        case 5:
            return QStringLiteral("当前固件不支持");
        case 6:
            return QStringLiteral("缺少 query_id");
        default:
            return QStringLiteral("未知错误 %1").arg(result);
    }
}

}  // namespace

DeviceStatusManager::DeviceStatusManager(Vehicle* vehicle, QObject* parent) : QObject(parent), _vehicle(vehicle)
{
    // 静态目录：名称/分组/H-C 类别/位序/实例上限的唯一来源（01 §5.4）。
    // 由 dc 工具生成后拷入本仓库；改名或调整类别只改这一份 JSON，QML 不写裸文案。
    QFile catalogFile(QStringLiteral(":/json/Vehicle/device_catalog.json"));
    if (!catalogFile.open(QIODevice::ReadOnly)) {
        qCWarning(DeviceStatusManagerLog) << "device_catalog.json missing from resources;"
                                          << "device status UI will stay empty";
    } else {
        const QJsonDocument doc = QJsonDocument::fromJson(catalogFile.readAll());
        const QJsonArray devices = doc.object().value(QStringLiteral("devices")).toArray();
        _catalog.reserve(devices.size());
        for (const QJsonValue& value : devices) {
            const QJsonObject obj = value.toObject();
            CatalogEntry entry;
            entry.code = obj.value(QStringLiteral("code")).toString().toInt();
            entry.key = obj.value(QStringLiteral("key")).toString();
            entry.name = obj.value(QStringLiteral("name_zh")).toString();
            entry.group = obj.value(QStringLiteral("group")).toString();
            entry.category = obj.value(QStringLiteral("category")).toString();
            entry.bit = obj.value(QStringLiteral("bit")).toInt(-1);
            entry.maxInstances = obj.value(QStringLiteral("max_instances")).toInt(1);
            entry.virtualDevice = obj.value(QStringLiteral("virtual")).toBool(false);
            if ((entry.code > 0) && (entry.bit >= 0)) {
                _catalog.append(entry);
            }
        }
        std::sort(_catalog.begin(), _catalog.end(),
                  [](const CatalogEntry& a, const CatalogEntry& b) { return a.bit < b.bit; });
        if (_catalog.size() != 30) {
            qCWarning(DeviceStatusManagerLog) << "device_catalog.json has" << _catalog.size() << "entries, expected 30";
        }
    }

    // SUMMARY 1 Hz：界面新鲜度 + 长期失联时的关键类兜底查询。
    _uiTimer.setInterval(1000);
    connect(&_uiTimer, &QTimer::timeout, this, &DeviceStatusManager::_uiTick);
    _uiTimer.start();

    // 查询队列（≤10 次/s）+ 分页/无响应超时扫描。
    _queryTimer.setInterval(kQueryIntervalMs);
    connect(&_queryTimer, &QTimer::timeout, this, &DeviceStatusManager::_queryTick);
    _queryTimer.start();
}

DeviceStatusManager::~DeviceStatusManager() = default;

// ---------------------------------------------------------------------------
// 纯解析（单测入口）
// ---------------------------------------------------------------------------

bool DeviceStatusManager::parseSummary(const uint8_t* payload, int payloadLen, Summary* out)
{
    if ((payload == nullptr) || (out == nullptr) || (payloadLen <= 0)) {
        return false;
    }

    // 两种类型位图长度不同，manifest 之后的字段整体错开 1 B（03 §3.2 / §3.2.1）。
    // ‼️ 先校验后写字段：返回 false 时调用方的 `Summary` 保持原值（单测会复用同一个对象）。
    int devStatusLen = 0;
    int manifestOffset = 0;
    int requiredLen = 0;
    bool isV2 = false;
    switch (payload[0]) {
        case 0:  // SUMMARY：29 类
            devStatusLen = 11;
            manifestOffset = 12;
            requiredLen = kSummaryV1Len;
            break;
        case 2:  // SUMMARY_V2：30 类（第 30 类＝虚拟类 015）
            devStatusLen = 12;
            manifestOffset = 13;
            requiredLen = kSummaryV2Len;
            isV2 = true;
            break;
        default:
            return false;  // CLASS_SNAPSHOT（type=1）属 v1.1，v1 不解码（03 §3.1）
    }

    if (payloadLen < requiredLen) {
        return false;
    }

    out->isV2 = isV2;
    out->devStatus = QByteArray(reinterpret_cast<const char*>(payload + 1), devStatusLen);
    out->manifestVersion = leU32(payload + manifestOffset);
    out->timestampMs = leU32(payload + manifestOffset + 4);
    out->seq = leU16(payload + manifestOffset + 8);
    out->flags = payload[manifestOffset + 10];
    return true;
}

bool DeviceStatusManager::parseResponseHeader(const uint8_t* payload, int payloadLen, ResponseHeader* out)
{
    if ((payload == nullptr) || (out == nullptr) || (payloadLen < kRespHeaderLen)) {
        return false;
    }
    out->count = payload[0];
    out->deviceCode = payload[1];
    out->result = payload[2];
    out->classStatus = payload[3];
    out->recordFormatVer = payload[4];
    out->recordSize = payload[5];
    out->timestampMs = leU32(payload + 6);
    out->queryId = leU16(payload + 10);
    out->pageIndex = payload[12];
    out->pageCount = payload[13];
    out->pageRecords = payload[14];
    return true;
}

DeviceStatusManager::Record DeviceStatusManager::parseRecordCommon(const uint8_t* record)
{
    Record r;
    if (record == nullptr) {
        return r;
    }
    r.instance = record[0];
    r.status = static_cast<quint8>(normalizeStatus(record[1]));
    r.flags = record[2];
    r.tsMs = leU32(record + 3);
    return r;
}

bool DeviceStatusManager::classLayout(int code, int* recordSize, int* formatVer)
{
    // 02 §2 的静态目录放在 DeviceRecordDecoder：布局与字段解码必须同源。
    return DeviceRecordDecoder::layout(code, recordSize, formatVer);
}

int DeviceStatusManager::normalizeStatus(int status)
{
    // 合法码只有 0/1/3/5/7；保留码 001/010/011（数值 2/4/6）按 100(1) 处理（01 §2.5）。
    switch (status) {
        case 0:
        case 1:
        case 3:
        case 5:
        case 7:
            return status;
        default:
            return 1;
    }
}

int DeviceStatusManager::classStatusFromBitmap(const QByteArray& devStatus, int bit)
{
    if (bit < 0) {
        return 0;
    }
    const int bitOffset = 3 * bit;
    const int byteIndex = bitOffset / 8;
    const int shift = bitOffset % 8;
    if (byteIndex >= devStatus.size()) {
        return 0;
    }
    quint16 word = static_cast<quint8>(devStatus.at(byteIndex));
    if ((shift > 5) && ((byteIndex + 1) < devStatus.size())) {
        word |= static_cast<quint16>(static_cast<quint8>(devStatus.at(byteIndex + 1))) << 8;
    }
    return normalizeStatus((word >> shift) & 0x7);
}

QString DeviceStatusManager::statusText(int code, int status) const
{
    status = normalizeStatus(status);

    const CatalogEntry* entry = _catalogEntry(code);
    if (entry && entry->virtualDevice) {
        // 虚拟类只有设备完好性语义，不能套「正常/失效」的通用措辞；0 在有效清单下不出现，
        // 真收到（清单无效/V1 帧）只能按未知处理，不得显示「未安装」（01 §6.4）。
        switch (status) {
            case 7:
                return QStringLiteral("完好");
            case 1:
                return QStringLiteral("危机");
            case 3:
                return QStringLiteral("无法评估");
            default:
                return QStringLiteral("未知");
        }
    }

    if (status == 0) {
        return QStringLiteral("未安装");
    }

    const bool capacityClass = entry && (entry->category == QLatin1String("C"));
    if (capacityClass) {
        switch (status) {
            case 1:
                return QStringLiteral("空/不可用");
            case 5:
                return QStringLiteral("较低");
            case 3:
                return QStringLiteral("较高");
            case 7:
                return QStringLiteral("满");
            default:
                break;
        }
    } else {
        switch (status) {
            case 1:
                return QStringLiteral("故障/不可用");
            case 5:
                return QStringLiteral("严重降级");
            case 3:
                return QStringLiteral("预警");
            case 7:
                return QStringLiteral("正常");
            default:
                break;
        }
    }
    return QStringLiteral("未知");
}

QString DeviceStatusManager::statusLevel(int code, int status)
{
    Q_UNUSED(code)
    switch (normalizeStatus(status)) {
        case 7:
            return QStringLiteral("ok");
        case 3:
        case 5:
            return QStringLiteral("warn");
        case 1:
            return QStringLiteral("bad");
        default:
            return QStringLiteral("off");
    }
}

int DeviceStatusManager::integrityStatus() const
{
    // 只收到 type=0 / 概要过期 / 没收到：无法判断，返回 -1（未知）。
    // 11 B 位图没有 bit29 的第 3 位，按 000 读会得出「未安装」——正是要避免的误读。
    if (!_haveSummary || !_haveV2 || summaryStale()) {
        return -1;
    }
    const int status = classStatusFromBitmap(_devStatus, kVirtualClassBit);
    return (status == 0) ? -1 : status;  // 有效清单下不输出 000；真收到按未知
}

QString DeviceStatusManager::integrityText() const
{
    const int status = integrityStatus();
    return (status < 0) ? QStringLiteral("未知") : statusText(15, status);
}

QString DeviceStatusManager::integrityLevel() const
{
    const int status = integrityStatus();
    return (status < 0) ? QStringLiteral("off") : statusLevel(15, status);
}

const DeviceStatusManager::CatalogEntry* DeviceStatusManager::_catalogEntry(int code) const
{
    for (const CatalogEntry& entry : _catalog) {
        if (entry.code == code) {
            return &entry;
        }
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// 界面行
// ---------------------------------------------------------------------------

QVariantList DeviceStatusManager::devices() const
{
    QVariantList rows;
    if (!_haveSummary) {
        return rows;  // 还没收到 SUMMARY：页面显示「等待设备概要」，不画假行
    }

    for (const CatalogEntry& entry : _catalog) {
        if (entry.virtualDevice) {
            continue;  // 虚拟类无实例/无查询入口；完好性单独经 integrity* 属性给状态条与应急判据
        }

        int status = classStatusFromBitmap(_devStatus, entry.bit);
        if (status == 0) {
            continue;  // 未安装隐藏（01 §6.5）
        }

        // 2026-12-04 用户裁定（**显示层变通，不是协议/飞控改动**）：
        // 类别 100（通信链路）的 FAIL（字符串 `100`，数值 1）只表示「PX4 没收到 GCS 心跳」。
        // 在本架构里这是 §2.5 的**结构性恒假**——建链后 mavp2p 强制拦截 QGC 的加密心跳，
        // 80005 登记心跳又只到网关、不转发给 PX4 ⇒ 握手窗口一过，PX4 必然报 FAIL。
        // 而 QGC 能收到这一帧 80010 本身已证明链路是通的，该 FAIL 不携带其他信息 ⇒ 显示为 OK。
        // ‼️ 只改写 FAIL：WARN/CRITICAL（真降级 / `NAV_DLL_ACT > 0` 时的解锁阻断）必须原样保留。
        // 原始位图与落库值不动；PX4 侧仍是 001。
        if ((entry.code == kCommLinkCode) && (status == kStatusFail)) {
            status = kStatusOk;
        }

        QVariantMap row;
        row.insert(QStringLiteral("code"), entry.code);
        row.insert(QStringLiteral("key"), entry.key);
        row.insert(QStringLiteral("name"), entry.name);
        row.insert(QStringLiteral("group"), entry.group);
        row.insert(QStringLiteral("category"), entry.category);
        row.insert(QStringLiteral("statusCode"), status);
        row.insert(QStringLiteral("statusText"), statusText(entry.code, status));
        row.insert(QStringLiteral("statusLevel"), statusLevel(entry.code, status));

        const QList<Record> records = _records.value(entry.code);
        row.insert(QStringLiteral("recordCount"), records.size());

        QString queryState = QStringLiteral("idle");
        for (auto it = _activeQueries.cbegin(); it != _activeQueries.cend(); ++it) {
            if (it->code == entry.code) {
                queryState = QStringLiteral("querying");
                break;
            }
        }
        if ((queryState == QLatin1String("idle")) && _queryError.contains(entry.code)) {
            queryState = QStringLiteral("failed");
        }
        row.insert(QStringLiteral("queryState"), queryState);
        row.insert(QStringLiteral("queryError"),
                   queryState == QLatin1String("failed") ? _queryError.value(entry.code) : QString());

        QVariantList recordRows;
        recordRows.reserve(records.size());
        for (const Record& record : records) {
            QVariantMap recordRow;
            recordRow.insert(QStringLiteral("instance"), record.instance);
            recordRow.insert(QStringLiteral("statusCode"), record.status);
            recordRow.insert(QStringLiteral("statusText"), statusText(entry.code, record.status));
            recordRow.insert(QStringLiteral("statusLevel"), statusLevel(entry.code, record.status));
            recordRow.insert(QStringLiteral("valueInvalid"), (record.flags & kRecFlagValueInvalid) != 0);
            recordRow.insert(QStringLiteral("timestampValid"), (record.flags & kRecFlagTimestampValid) != 0);
            recordRow.insert(QStringLiteral("timestampMs"), record.tsMs);

            QVariantList fieldRows;
            fieldRows.reserve(record.fields.size());
            for (const DeviceField& field : record.fields) {
                QVariantMap fieldRow;
                fieldRow.insert(QStringLiteral("name"), field.name);
                fieldRow.insert(QStringLiteral("value"), field.value);
                fieldRow.insert(QStringLiteral("unit"), field.unit);
                fieldRow.insert(QStringLiteral("valid"), field.valid);
                fieldRows.append(fieldRow);
            }
            recordRow.insert(QStringLiteral("fields"), fieldRows);
            recordRows.append(recordRow);
        }
        row.insert(QStringLiteral("records"), recordRows);
        rows.append(row);
    }
    return rows;
}

// ---------------------------------------------------------------------------
// 80010 SUMMARY
// ---------------------------------------------------------------------------

void DeviceStatusManager::handleNotify(const mavlink_message_t& message)
{
    // 02 §1.2 / 03 §2.6：应用层 payload 长度为 0 是加密层退化帧，必须先丢弃并告警。
    // mavlink decode 会把缓冲补零，零填的 SUMMARY 会被当成 manifest 0/seq 0 的有效摘要，
    // 进而触发清缓存甚至「重启」判定。
    if (message.len == 0) {
        qCWarning(DeviceStatusManagerLog) << "80010 empty payload (degraded frame), drop";
        return;
    }

    mavlink_device_notify_t notify{};
    mavlink_msg_device_notify_decode(&message, &notify);

    Summary summary;
    if (!parseSummary(notify.payload, kPayloadLen, &summary)) {
        return;  // 非 SUMMARY / 过短：v1 不处理
    }

    // 核对日志：--logging Vehicle.DeviceStatus 时与 PX4 侧 SUMMARY 行逐字段比对。
    qCDebug(DeviceStatusManagerLog) << "80010 rx len" << message.len << "manifest" << summary.manifestVersion << "seq"
                                    << summary.seq << "flags" << summary.flags << "ts_ms" << summary.timestampMs
                                    << "bitmap" << summary.devStatus.toHex();

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const bool first = !_haveSummary;
    // 同一快照的配对帧（PX4 先发 type=0、紧接着发 type=2，两帧 notify_seq 相同）。
    // 用来把「配对的另一帧」与「真正的重启（seq 从高位跳回 1）」区分开：
    // 若只看 FULL_SNAPSHOT + seq==1，V2 之后迟到的配对 V1 会被误判成重启。
    const bool sameSnapshotSeq = !first && (summary.seq == _lastSeq);
    const bool restart = !first && !sameSnapshotSeq && (summary.flags & kFlagFullSnapshot) && (summary.seq == 1);
    const bool manifestChanged = !first && (summary.manifestVersion != _manifestVersion);

    // 过渡期 PX4 双发同一快照（同一 notify_seq，且 **V1 在前、V2 在后**，见
    // `DEVICE_NOTIFY.hpp`）。若已按 V2 的 12 B 位图工作，type=0 不得把位图降回 11 B
    // —— 那会让虚拟类 015 从 111/100 变成「未知」。
    // ‼️ 不能对 V1 加 `seq == _lastSeq` 判据：V1 先到，此时 _lastSeq 还是上一帧的，
    //    加了会让每一轮配对 V1 都被当成新状态、出现降级闪烁。
    // 清单变化/重启时例外：新清单必须以随后到达的 V2 为准。
    const bool staleV1 = !first && !summary.isV2 && _haveV2 && !manifestChanged && !restart;
    const bool bitmapChanged = first || (!staleV1 && (summary.devStatus != _devStatus));

    // 双发两帧 seq 相同（V1→V2），同一快照不算缺口。本实现只有一个 `_lastSeq`，
    // 它依赖「双发同 seq」这一**过渡期发送约定**。
    // ‼️ 规范（03 §3.2.1）**要求**按 notify_type 独立计序；PX4 一旦照做，两条计数流
    //    会交错，必须把 `_lastSeq` 改为按类型分列，否则会持续误报缺口。
    if (!first && !restart && (summary.seq != _lastSeq) && (summary.seq != static_cast<quint16>(_lastSeq + 1))) {
        // 丢帧只影响「变化事件」的及时性，状态仍由当前帧表达；不告警到界面。
        qCDebug(DeviceStatusManagerLog) << "SUMMARY seq gap" << _lastSeq << "->" << summary.seq;
    }
    if (restart) {
        qCInfo(DeviceStatusManagerLog) << "vehicle restarted (FULL_SNAPSHOT with seq=1);"
                                       << "clearing device caches";
        _clearRecords();
    }
    if (manifestChanged) {
        // 位图按新目录解释；旧记录/分页缓存全部作废，不得混用（03 §7）。
        qCInfo(DeviceStatusManagerLog) << "manifest_version changed" << _manifestVersion << "->"
                                       << summary.manifestVersion << "; clearing caches";
        _clearRecords();
    }

    _haveSummary = true;
    if (!staleV1) {
        _devStatus = summary.devStatus;
        _haveV2 = summary.isV2;
        // ‼️ 只有**被采纳**的帧才刷新「概要年龄」：位图没变的 V2 心跳也刷新（它证明
        //    V2 仍在发）；配对的陈旧 V1（`staleV1`）**不**刷新。
        //    若陈旧 V1 也刷新，一旦 V2 停发（固件回退/配置变更），年龄永远回到 0
        //    ⇒ `summaryStale()` 永不成立 ⇒ 完好性被冻结在最后一次 V2 的取值，
        //    状态条与应急按钮都会撒谎。
        //    过期后 `integrityStatus()` 返回 -1（未知），按钮 fail-closed 置灰。
        _lastSummaryMs = nowMs;
        _summaryAgeSec = 0;
    }
    _manifestVersion = summary.manifestVersion;
    _lastSeq = summary.seq;

    emit summaryChanged();

    if (bitmapChanged || manifestChanged || restart) {
        emit devicesChanged();
    }

    // ‼️ 这里**不再**按首帧/CHANGE_EVENT/MANIFEST_CHANGED 自动入队查询（2026-12-02 用户裁定）：
    //    持续故障会在每个变化事件上反复触发，而查询结果只落在设备状态页/记录缓存里，
    //    没有展示渠道时完全是空转；详细值一律由界面按需查询（`queryDeviceClass`）。
}

// ---------------------------------------------------------------------------
// 80012 DEVICE_QUERY_RESP
// ---------------------------------------------------------------------------

void DeviceStatusManager::handleQueryResponse(const mavlink_message_t& message)
{
    // 02 §1.2 / 03 §2.6：应用层 payload 长度为 0 是加密层退化帧，必须先丢弃并告警。
    // mavlink decode 会把缓冲补零，零填的响应头恰好是 count=0 / result=0，
    // 会被当成「合法的空结果」清掉该类记录缓存。
    if (message.len == 0) {
        qCWarning(DeviceStatusManagerLog) << "80012 empty payload (degraded frame), drop";
        return;
    }

    mavlink_device_query_resp_t resp{};
    mavlink_msg_device_query_resp_decode(&message, &resp);

    ResponseHeader header;
    if (!parseResponseHeader(resp.payload, kPayloadLen, &header)) {
        return;
    }

    // 核对日志：与 PX4 侧 RESP 行逐字段比对。
    qCDebug(DeviceStatusManagerLog) << "80012 rx len" << message.len << "code" << header.deviceCode << "result"
                                    << header.result << "qid" << header.queryId << "page" << header.pageIndex << "/"
                                    << header.pageCount << "count" << header.count << "records" << header.pageRecords
                                    << "class_status" << header.classStatus;

    const int code = header.deviceCode;

    // 迟到响应防护（03 §7「重试用新 query_id，旧缓存丢弃」）：同一类别已有更新的在途
    // 查询时，旧 query_id 的响应一律丢弃。QGC 自身对同一类别串行查询（`_enqueueQuery`
    // 拒绝重复在途），旧 qid 只可能是上一轮超时查询的迟到页；照常处理会清空/覆盖新
    // 查询刚取到的记录，并提前发出 `classQueryFinished`，让界面把旧结果当成这次点击的结果。
    for (auto it = _activeQueries.cbegin(); it != _activeQueries.cend(); ++it) {
        if ((it->code == code) && (it.key() != header.queryId)) {
            qCWarning(DeviceStatusManagerLog)
                << "ignore stale 80012 code" << code << "qid" << header.queryId << "newer qid" << it.key();
            return;
        }
    }

    if (header.result != 0) {
        // result!=0：不按记录解析，record_format_ver 也不校验（03 §5.3）。
        const bool hadActive = _activeQueries.contains(header.queryId);
        const ActiveQuery active = _activeQueries.take(header.queryId);
        _queryError.insert(code, resultText(header.result));
        const bool willRetry = (header.result == 4) && hadActive && (active.attempts < kMaxRetries);
        if (willRetry) {
            // 内部组包失败可重试（03 §7），按 03 §6.2 退避
            _retryAttempts.insert(code, active.attempts + 1);
            _enqueueQuery(code, retryBackoffMs(active.attempts));
        }
        emit devicesChanged();
        if (!willRetry) {
            emit classQueryFinished(code, false);
        }
        return;
    }

    if (header.count == 0) {
        // 合法空结果：未安装 / 已安装但零实例（class_status 由 SUMMARY 表达）
        _activeQueries.remove(header.queryId);
        _records.remove(code);
        _queryError.remove(code);
        emit devicesChanged();
        emit classQueryFinished(code, true);  // 零记录也是「查询完成」，界面显示 0 条
        return;
    }

    int expectedSize = 0;
    int expectedVer = 0;
    if (!classLayout(code, &expectedSize, &expectedVer)) {
        // 目录（device_catalog.json）与解码器布局表不同源：界面会列出该类，
        // 但这里无布局可解。必须给出终结信号，否则界面永远停在「查询中」。
        _activeQueries.remove(header.queryId);
        qCWarning(DeviceStatusManagerLog) << "query response for unknown device code" << code;
        _queryError.insert(code, QStringLiteral("未知设备类别（%1）").arg(code));
        emit devicesChanged();
        emit classQueryFinished(code, false);
        return;
    }
    if ((header.recordSize != expectedSize) || (header.recordFormatVer != expectedVer)) {
        // 未知布局：不得猜测解析（03 §2.4）。清缓存等的处置留给 manifest 变化。
        _activeQueries.remove(header.queryId);
        qCWarning(DeviceStatusManagerLog) << "unknown record layout for code" << code << "size" << header.recordSize
                                          << "fmt" << header.recordFormatVer;
        _queryError.insert(code, QStringLiteral("记录格式不认识（长度 %1 字节，格式版本 %2）")
                                     .arg(header.recordSize)
                                     .arg(header.recordFormatVer));
        emit devicesChanged();
        emit classQueryFinished(code, false);
        return;
    }
    if ((header.pageCount == 0) ||
        (static_cast<int>(header.pageRecords) * header.recordSize) > (kPayloadLen - kRespHeaderLen)) {
        _dropBurst(burstKey(header.queryId, static_cast<quint8>(code)), QStringLiteral("响应页非法"), true);
        return;
    }

    const quint32 key = burstKey(header.queryId, static_cast<quint8>(code));
    if (header.pageIndex == 0) {
        _bursts.remove(key);  // page 0 开始新一轮 burst（03 §5.4）
    }

    if (!_bursts.contains(key)) {
        if (header.pageIndex != 0) {
            return;  // 首屏丢失，无法拼齐
        }
        Burst burst;
        burst.createdMs = QDateTime::currentMSecsSinceEpoch();
        burst.count = header.count;
        burst.recordSize = header.recordSize;
        burst.formatVer = header.recordFormatVer;
        burst.classStatus = header.classStatus;
        burst.pageCount = header.pageCount;
        _bursts.insert(key, burst);
    }

    Burst& burst = _bursts[key];
    // 03 §5.4 / 02 §1.8 只要求各页 count / record_size / record_format_ver 一致；
    // class_status 一致性是 QGC 侧更严的附加校验（借用 §3.3 快照拼装的口径）。
    // 若某页换了 class_status，说明混进了另一次查询或 PX4 侧状态在分页期间变化，
    // 拼出来的记录会带着不一致的类别状态展示，整份丢弃。
    if ((burst.count != header.count) || (burst.recordSize != header.recordSize) ||
        (burst.formatVer != header.recordFormatVer) || (burst.classStatus != header.classStatus) ||
        (burst.pageCount != header.pageCount)) {
        _dropBurst(key, QStringLiteral("页间元数据不一致"), true);
        return;
    }
    if (burst.pages.contains(header.pageIndex)) {
        return;  // 重复页只保留第一份
    }

    const int recordBytes = static_cast<int>(header.pageRecords) * header.recordSize;
    burst.pages.insert(header.pageIndex,
                       QByteArray(reinterpret_cast<const char*>(resp.payload + kRespHeaderLen), recordBytes));

    if (burst.pages.size() < burst.pageCount) {
        return;
    }

    _finishBurst(header.queryId, static_cast<quint8>(code));
}

void DeviceStatusManager::_finishBurst(quint16 queryId, quint8 code)
{
    const quint32 key = burstKey(queryId, code);
    _activeQueries.remove(queryId);
    const Burst burst = _bursts.take(key);

    QList<Record> records;
    records.reserve(burst.count);
    for (quint8 page = 0; page < burst.pageCount; ++page) {
        if (!burst.pages.contains(page)) {
            qCWarning(DeviceStatusManagerLog) << "burst missing page" << page << "code" << code;
            _queryError.insert(code, QStringLiteral("响应缺页"));
            emit devicesChanged();
            emit classQueryFinished(code, false);
            return;
        }
        const QByteArray& block = burst.pages.value(page);
        for (int offset = 0; (offset + burst.recordSize) <= block.size(); offset += burst.recordSize) {
            const uint8_t* rec = reinterpret_cast<const uint8_t*>(block.constData()) + offset;
            Record record = parseRecordCommon(rec);
            record.fields = DeviceRecordDecoder::decode(code, rec, burst.recordSize);
            // 02 §1.11 bit2：VALUE_INVALID=1 表示关键字段是 NaN/哨兵/**全零占位**
            // （未实现的**单实例**类别就发这种占位记录；多实例类回 count=0），
            // 不能当真实测量。逐项展示时统一按不可用呈现，否则占位记录的 0 会被当成有效值。
            if ((record.flags & kRecFlagValueInvalid) != 0) {
                for (DeviceField& field : record.fields) {
                    field.valid = false;
                    field.value = QStringLiteral("—");
                }
            }
            records.append(record);
        }
    }

    if (records.size() != burst.count) {
        qCWarning(DeviceStatusManagerLog)
            << "record count mismatch for code" << code << "got" << records.size() << "want" << burst.count;
        _queryError.insert(code, QStringLiteral("记录数与响应头不符"));
        emit devicesChanged();
        emit classQueryFinished(code, false);
        return;
    }

    _records.insert(code, records);
    _queryError.remove(code);
    emit devicesChanged();
    emit classQueryFinished(code, true);
}

void DeviceStatusManager::_dropBurst(quint32 key, const QString& reason, bool retry)
{
    const quint16 queryId = static_cast<quint16>(key >> 8);
    const int code = static_cast<int>(key & 0xFFu);

    qCWarning(DeviceStatusManagerLog) << "device query dropped code" << code << "queryId" << queryId << "reason"
                                      << reason;
    _bursts.remove(key);

    const bool hadActive = _activeQueries.contains(queryId);
    const ActiveQuery active = _activeQueries.take(queryId);
    const bool willRetry = retry && hadActive && (active.attempts < kMaxRetries);
    _queryError.insert(code, reason);
    if (willRetry) {
        // 记录次数由 ActiveQuery 承载：下一次发送时 attempts+1（见 _queryTick）。
        _retryAttempts.insert(code, active.attempts + 1);
        _enqueueQuery(code, retryBackoffMs(active.attempts));
    }
    emit devicesChanged();
    // ‼️ 只有**这次查询自己的** burst 才谈得上「终结」：active 超时（在 `_sweepBursts`
    //    里先于 burst 超时发生）已经把该 queryId 的登记摘掉，迟到的孤立 burst 再超时
    //    时 `hadActive==false`。若照样发信号，界面会把这条陈旧失败当成用户点击的结果
    //    弹框，而重试其实还在途。
    if (hadActive && !willRetry) {
        emit classQueryFinished(code, false);
    }
}

void DeviceStatusManager::_sweepBursts()
{
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    for (auto it = _bursts.begin(); it != _bursts.end(); ++it) {
        if ((nowMs - it->createdMs) > _pageTimeoutMs) {
            _dropBurst(it.key(), QStringLiteral("分页超时"), true);
            return;  // 一次只处理一个，避免迭代器失效
        }
    }

    // 完全无响应的查询（连 page 0 都没到）：同样要超时，否则 ActiveQuery 泄漏，
    // 关键类 1 Hz 兜底查询会被永久挡在队列外。
    for (auto it = _activeQueries.begin(); it != _activeQueries.end(); ++it) {
        if ((nowMs - it->sentAtMs) > _pageTimeoutMs) {
            const int code = it->code;
            const int attempts = it->attempts;
            // ‼️ 同 queryId 下可能已有「page0 已到、余页未到」的 burst：它的超时从 page0
            //    到达算起，晚于 active 的「从发出算起」。这里不删，它就会活过本分支成为
            //    孤立 burst，迟一步在 `_dropBurst` 里被当作一次真实失败。
            _bursts.remove(burstKey(it.key(), static_cast<quint8>(code)));
            _activeQueries.erase(it);
            const bool willRetry = attempts < kMaxRetries;
            _queryError.insert(code, QStringLiteral("查询超时"));
            if (willRetry) {
                _retryAttempts.insert(code, attempts + 1);
                _enqueueQuery(code, retryBackoffMs(attempts));
            }
            emit devicesChanged();
            if (!willRetry) {
                emit classQueryFinished(code, false);
            }
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// 查询调度
// ---------------------------------------------------------------------------

void DeviceStatusManager::refreshAll()
{
    if (!_haveSummary) {
        return;
    }
    for (const CatalogEntry& entry : _catalog) {
        if (!entry.virtualDevice && (classStatusFromBitmap(_devStatus, entry.bit) != 0)) {
            _enqueueQuery(entry.code);
        }
    }
}

void DeviceStatusManager::queryDeviceClass(int code)
{
    _enqueueQuery(code);
}

int DeviceStatusManager::retryBackoffMs(int failedAttempts)
{
    // 03 §6.2：失败退避 1 s → 2 s → 5 s。`failedAttempts` 是刚失败的那次尝试（首次为 0）；
    // 第三次及以后保持在 5 s 上限（kMaxRetries=2 时不会走到，但退避表不随重试上限变化）。
    static constexpr int kBackoffMs[] = {1000, 2000, 5000};
    return kBackoffMs[qBound(0, failedAttempts, 2)];
}

void DeviceStatusManager::trackActiveQueryForTest(int code, quint16 queryId, int attempts)
{
    ActiveQuery active;
    active.code = code;
    active.attempts = attempts;
    active.sentAtMs = QDateTime::currentMSecsSinceEpoch();
    _activeQueries.insert(queryId, active);
}

void DeviceStatusManager::setSummaryAgeForTest(int seconds)
{
    if (seconds < 0) {
        seconds = 0;
    }
    _lastSummaryMs = QDateTime::currentMSecsSinceEpoch() - static_cast<qint64>(seconds) * 1000;
    _uiTick();
}

void DeviceStatusManager::tickSummaryAgeForTest()
{
    _uiTick();
}

void DeviceStatusManager::_enqueueQuery(int code, int delayMs)
{
    const CatalogEntry* entry = _catalogEntry(code);
    if (entry && entry->virtualDevice) {
        return;  // 虚拟类 015 没有实例/记录，不发 80011（PX4 会回 result=1）
    }
    if (!classLayout(code, nullptr, nullptr)) {
        return;  // 没有 80012 记录布局的类别不查（含虚拟类 015；PX4 会回 result=1）
    }
    if (_queryQueue.contains(code)) {
        return;
    }
    for (auto it = _activeQueries.cbegin(); it != _activeQueries.cend(); ++it) {
        if (it->code == code) {
            return;  // 已有在途查询
        }
    }
    if (delayMs > 0) {
        _retryNotBefore.insert(code, QDateTime::currentMSecsSinceEpoch() + delayMs);
    } else {
        _retryNotBefore.remove(code);
    }
    _queryQueue.append(code);
}

void DeviceStatusManager::_queryTick()
{
    _sweepBursts();

    if (_queryQueue.isEmpty()) {
        return;
    }

    // 队列是 FIFO，但退避中的类别不能挡住后面的类别：取**第一个已到期**的条目。
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (int i = 0; i < _queryQueue.size(); ++i) {
        const int code = _queryQueue.at(i);
        if (_retryNotBefore.value(code, 0) > nowMs) {
            continue;  // 退避未到期，留队（03 §6.2）
        }
        _queryQueue.removeAt(i);
        _retryNotBefore.remove(code);
        const int attempts = _retryAttempts.take(code);
        _sendQuery(code, attempts);
        return;
    }
}

void DeviceStatusManager::_sendQuery(int code, int attempts)
{
    if (!_vehicle) {
        return;  // 单测/未连链路
    }
    const SharedLinkInterfacePtr link = _vehicle->vehicleLinkManager()->primaryLink().lock();
    if (!link) {
        _retryAttempts.insert(code, attempts);
        _enqueueQuery(code);
        return;
    }
    _retryAttempts.remove(code);

    // query_id 必须非 0（多页查询靠它关联；03 §4.2）。0 保留。
    const quint16 queryId = _nextQueryId;
    _nextQueryId = static_cast<quint16>(_nextQueryId + 1);
    if (_nextQueryId == 0) {
        _nextQueryId = 1;
    }

    uint8_t payload[8] = {};
    payload[0] = 0;             // target_system：0=不限（加密链路按 deviceID 定向）
    payload[1] = 0;             // target_component
    payload[2] = static_cast<uint8_t>(code);
    payload[3] = kInstanceAll;  // 全部实例
    payload[4] = static_cast<uint8_t>(queryId & 0xFFu);
    payload[5] = static_cast<uint8_t>(queryId >> 8);
    payload[6] = 0;  // req_flags（v1 全 0）
    payload[7] = 0;  // reserved

    mavlink_message_t message{};
    // seq 必须取自这条链路自己的计数器：与 Vehicle 的其他上行（心跳、COMMAND_LONG…）
    // 共用同一信道，接收端才不会把两条交错计数流当成回退缺口
    // （PX4 解密后所有上行帧同属一个 sysid/compid；见 PX4 device_status §2.14）。
    mavlink_msg_device_query_req_pack_chan(link->mavlinkChannel(), static_cast<uint8_t>(_vehicle->id()),
                                           static_cast<uint8_t>(_vehicle->defaultComponentId()), &message, payload);
    // 上行咽喉：LinkInterface 负责加密、上行许可（角色/分档）与丢弃留痕。
    _vehicle->sendMessageOnLinkThreadSafe(link.get(), message);

    qCDebug(DeviceStatusManagerLog) << "80011 tx code" << code << "qid" << queryId << "attempt" << attempts;

    ActiveQuery active;
    active.code = code;
    active.attempts = attempts;
    active.sentAtMs = QDateTime::currentMSecsSinceEpoch();
    _activeQueries.insert(queryId, active);
}

void DeviceStatusManager::_uiTick()
{
    if (!_haveSummary) {
        return;
    }

    const int ageSec = static_cast<int>((QDateTime::currentMSecsSinceEpoch() - _lastSummaryMs) / 1000);
    if (ageSec != _summaryAgeSec) {
        _summaryAgeSec = ageSec;
        emit summaryChanged();
    }

    // 概要过期只把 `integrityStatus()` 变成 -1（未知，起飞闸 fail-closed），
    // 不自动发查询：查询换不回 SUMMARY，反而在故障持续时无限滚动（2026-12-02 裁定）。
}

void DeviceStatusManager::_clearRecords()
{
    _records.clear();
    _queryError.clear();
    _bursts.clear();
    _activeQueries.clear();
    _queryQueue.clear();
    _retryNotBefore.clear();
    _retryAttempts.clear();
}
