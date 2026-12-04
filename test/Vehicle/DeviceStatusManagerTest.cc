#include "DeviceStatusManagerTest.h"

#include <QtCore/QByteArray>
#include <QtCore/QRegularExpression>
#include <QtCore/QVariantMap>
#include <cstring>

#include "DeviceStatusManager.h"
#include "Extensions/VTOLSafetyMessages.h"

// ---- 夹具：按 03 §3.2 / §5.1 的固定偏移构造线上 payload ----

namespace {

constexpr int kPayloadLen = 227;

QByteArray makeSummary(int manifest, quint32 tsMs, quint16 seq, quint8 flags, int installedBit = -1, int status = 7)
{
    QByteArray payload(kPayloadLen, '\0');
    payload[0] = 0;  // SUMMARY
    if (installedBit >= 0) {
        // 位图从 payload[1] 起（11 B）；bit 3k 可跨字节（如 bit 5 ⇒ 相对字节 1、位移 7）。
        const quint16 word = static_cast<quint16>((status & 0x7) << (3 * installedBit % 8));
        const int byteIndex = 1 + (3 * installedBit) / 8;
        payload[byteIndex] = static_cast<char>(payload.at(byteIndex) | (word & 0xFF));
        // V1 位图只占 payload[1..11]，payload[12] 起是 manifest。
        // bit29 的 b1/b2 会溢出到 payload[12]——V1 **表达不了** 015 的完整 3 bit
        // （这正是 V2 存在的原因），夹具不得越界改写 manifest。
        if ((3 * installedBit % 8) > 5 && (byteIndex + 1) < 12) {
            payload[byteIndex + 1] = static_cast<char>(payload.at(byteIndex + 1) | (word >> 8));
        }
    }
    const quint32 manifestValue = static_cast<quint32>(manifest);
    payload[12] = static_cast<char>(manifestValue & 0xFF);
    payload[13] = static_cast<char>((manifestValue >> 8) & 0xFF);
    payload[14] = static_cast<char>((manifestValue >> 16) & 0xFF);
    payload[15] = static_cast<char>((manifestValue >> 24) & 0xFF);
    payload[16] = static_cast<char>(tsMs & 0xFF);
    payload[17] = static_cast<char>((tsMs >> 8) & 0xFF);
    payload[18] = static_cast<char>((tsMs >> 16) & 0xFF);
    payload[19] = static_cast<char>((tsMs >> 24) & 0xFF);
    payload[20] = static_cast<char>(seq & 0xFF);
    payload[21] = static_cast<char>((seq >> 8) & 0xFF);
    payload[22] = static_cast<char>(flags);
    return payload;
}

// SUMMARY_V2（type=2，03 §3.2.1）：30 类 × 3 bit = 12 B 位图，manifest 从 13 起。
QByteArray makeSummaryV2(int manifest, quint32 tsMs, quint16 seq, quint8 flags, int installedBit = -1,
                         int status = 7)
{
    QByteArray payload(kPayloadLen, '\0');
    payload[0] = 2;  // SUMMARY_V2
    if (installedBit >= 0) {
        const int bitOffset = 3 * installedBit;
        const int byteIndex = 1 + bitOffset / 8;
        const int shift = bitOffset % 8;
        const quint16 word = static_cast<quint16>((status & 0x7) << shift);
        payload[byteIndex] = static_cast<char>(payload.at(byteIndex) | (word & 0xFF));
        if ((shift > 5) && ((byteIndex + 1) < 13)) {  // 位图占 payload[1..12]
            payload[byteIndex + 1] = static_cast<char>(payload.at(byteIndex + 1) | (word >> 8));
        }
    }
    const quint32 manifestValue = static_cast<quint32>(manifest);
    payload[13] = static_cast<char>(manifestValue & 0xFF);
    payload[14] = static_cast<char>((manifestValue >> 8) & 0xFF);
    payload[15] = static_cast<char>((manifestValue >> 16) & 0xFF);
    payload[16] = static_cast<char>((manifestValue >> 24) & 0xFF);
    payload[17] = static_cast<char>(tsMs & 0xFF);
    payload[18] = static_cast<char>((tsMs >> 8) & 0xFF);
    payload[19] = static_cast<char>((tsMs >> 16) & 0xFF);
    payload[20] = static_cast<char>((tsMs >> 24) & 0xFF);
    payload[21] = static_cast<char>(seq & 0xFF);
    payload[22] = static_cast<char>((seq >> 8) & 0xFF);
    payload[23] = static_cast<char>(flags);
    return payload;
}

QByteArray makeRespPage(int count, int code, int recordSize, int formatVer, quint16 queryId, int pageIndex,
                        int pageCount, int pageRecords, const QByteArray& records)
{
    QByteArray payload(kPayloadLen, '\0');
    payload[0] = static_cast<char>(count);
    payload[1] = static_cast<char>(code);
    payload[2] = 0;                     // result OK
    payload[3] = static_cast<char>(7);  // class_status
    payload[4] = static_cast<char>(formatVer);
    payload[5] = static_cast<char>(recordSize);
    payload[6] = 0x40;  // timestamp_ms：任意非零
    payload[10] = static_cast<char>(queryId & 0xFF);
    payload[11] = static_cast<char>((queryId >> 8) & 0xFF);
    payload[12] = static_cast<char>(pageIndex);
    payload[13] = static_cast<char>(pageCount);
    payload[14] = static_cast<char>(pageRecords);
    for (int i = 0; i < records.size() && (15 + i) < kPayloadLen; ++i) {
        payload[15 + i] = records.at(i);
    }
    return payload;
}

QByteArray makeRecord(int recordSize, int instance, int status, quint32 tsMs)
{
    QByteArray record(recordSize, '\0');
    record[0] = static_cast<char>(instance);
    record[1] = static_cast<char>(status);
    record[2] = 0x02;  // TIMESTAMP_VALID
    record[3] = static_cast<char>(tsMs & 0xFF);
    record[4] = static_cast<char>((tsMs >> 8) & 0xFF);
    record[5] = static_cast<char>((tsMs >> 16) & 0xFF);
    record[6] = static_cast<char>((tsMs >> 24) & 0xFF);
    return record;
}

bool sendNotify(DeviceStatusManager& manager, const QByteArray& payload)
{
    mavlink_message_t message{};
    if (mavlink_msg_device_notify_pack(1, 1, &message, reinterpret_cast<const uint8_t*>(payload.constData())) == 0) {
        return false;
    }
    manager.handleNotify(message);
    return true;
}

bool sendResponse(DeviceStatusManager& manager, const QByteArray& payload)
{
    mavlink_message_t message{};
    if (mavlink_msg_device_query_resp_pack(1, 1, &message, reinterpret_cast<const uint8_t*>(payload.constData())) ==
        0) {
        return false;
    }
    manager.handleQueryResponse(message);
    return true;
}

QVariantMap rowForCode(const QVariantList& rows, int code)
{
    for (const QVariant& value : rows) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("code")).toInt() == code) {
            return row;
        }
    }
    return {};
}

}  // namespace

// ---------------------------------------------------------------------------
// 用例
// ---------------------------------------------------------------------------

void DeviceStatusManagerTest::_testParseSummaryOffsets()
{
    QByteArray payload = makeSummary(7, 4242, 9, 0x01, 0, 7);
    DeviceStatusManager::Summary summary;
    QVERIFY(DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), payload.size(),
                                              &summary));
    QCOMPARE(summary.manifestVersion, 7u);
    QCOMPARE(summary.timestampMs, 4242u);
    QCOMPARE(summary.seq, quint16(9));
    QCOMPARE(summary.flags, quint8(0x01));
    QCOMPARE(summary.devStatus.size(), 11);

    // CLASS_SNAPSHOT（type=1）属 v1.1，v1 必须忽略
    payload[0] = 1;
    QVERIFY(!DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), payload.size(),
                                               &summary));

    // 不足 23 B
    payload[0] = 0;
    QVERIFY(!DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), 22, &summary));
}

void DeviceStatusManagerTest::_testParseSummaryV2Offsets()
{
    QByteArray payload = makeSummaryV2(11, 7777, 33, 0x02, 29 /*虚拟类*/, 7);
    DeviceStatusManager::Summary summary;
    QVERIFY(DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), payload.size(),
                                              &summary));
    QVERIFY(summary.isV2);
    QCOMPARE(summary.manifestVersion, 11u);
    QCOMPARE(summary.timestampMs, 7777u);
    QCOMPARE(summary.seq, quint16(33));
    QCOMPARE(summary.flags, quint8(0x02));
    QCOMPARE(summary.devStatus.size(), 12);
    QCOMPARE(DeviceStatusManager::classStatusFromBitmap(summary.devStatus, 29), 7);

    // 24 B 是合法的**最短** V2（MAVLink v2 会裁掉尾部零字节，接收端补零到 227 B 后
    // 长度仍可能只有 24）⇒ 必须接受。把 requiredLen 写成 25 会让合法帧被拒。
    QVERIFY(DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), 24, &summary));
    QVERIFY(summary.isV2);

    // V2 的字段比 V1 整体后移 1 B：不足 24 B 必须拒绝，不能按 23 B 静默读错。
    DeviceStatusManager::Summary untouched;
    untouched.isV2 = false;
    untouched.manifestVersion = 12345u;
    untouched.timestampMs = 67890u;
    untouched.seq = 99;
    untouched.flags = 0x5A;
    untouched.devStatus = QByteArray(11, '\x11');
    QVERIFY(!DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), 23, &untouched));
    // 「先校验、后写字段」是全字段承诺：只断 isV2 时，其它字段被提前写进去照样绿。
    QCOMPARE(untouched.isV2, false);
    QCOMPARE(untouched.manifestVersion, 12345u);
    QCOMPARE(untouched.timestampMs, 67890u);
    QCOMPARE(untouched.seq, quint16(99));
    QCOMPARE(untouched.flags, quint8(0x5A));
    QCOMPARE(untouched.devStatus, (QByteArray(11, '\x11')));
}

void DeviceStatusManagerTest::_testClassStatusBitmap()
{
    // 字符串码写入约定：b0 在左，但打包后 b0 是最低位（01 §2.1）。
    QByteArray bitmap(11, '\0');
    bitmap[0] = static_cast<char>(0x07);                        // class0 = 111（正常）
    bitmap[0] = static_cast<char>(bitmap.at(0) | (0x03 << 3));  // class1 = 110（预警）
    bitmap[0] = static_cast<char>(bitmap.at(0) | (0x02 << 6));  // class2 = 保留码 010 ⇒ 归一为 100(1)
    DeviceStatusManager::Summary summary;
    QByteArray payload = makeSummary(1, 1, 1, 0);
    payload.replace(1, 11, bitmap);
    QVERIFY(DeviceStatusManager::parseSummary(reinterpret_cast<const uint8_t*>(payload.constData()), payload.size(),
                                              &summary));

    QCOMPARE(DeviceStatusManager::classStatusFromBitmap(summary.devStatus, 0), 7);
    QCOMPARE(DeviceStatusManager::classStatusFromBitmap(summary.devStatus, 1), 3);
    QCOMPARE(DeviceStatusManager::classStatusFromBitmap(summary.devStatus, 2), 1);
}

void DeviceStatusManagerTest::_testSinglePageRecords()
{
    DeviceStatusManager manager(nullptr);

    QVERIFY(sendNotify(manager, makeSummary(3, 100, 1, 0x01, 5 /*battery*/, 7)));

    const QByteArray record = makeRecord(39, 0, 7, 5555);
    QVERIFY(sendResponse(manager, makeRespPage(1, 6, 39, 1, 0x1234, 0, 1, 1, record)));

    const QVariantList rows = manager.devices();
    const QVariantMap battery = rowForCode(rows, 6);
    QVERIFY(!battery.isEmpty());
    QCOMPARE(battery.value(QStringLiteral("recordCount")).toInt(), 1);
    // battery 是 C 类：同一个 111 在 C 类读作「满」（01 §2.1）
    QCOMPARE(battery.value(QStringLiteral("statusText")).toString(), QStringLiteral("满"));

    const QVariantList records = battery.value(QStringLiteral("records")).toList();
    QCOMPARE(records.size(), 1);
    const QVariantMap recordRow = records.first().toMap();
    QCOMPARE(recordRow.value(QStringLiteral("instance")).toInt(), 0);
    QCOMPARE(recordRow.value(QStringLiteral("timestampMs")).toInt(), 5555);
    QVERIFY(recordRow.value(QStringLiteral("timestampValid")).toBool());
}

void DeviceStatusManagerTest::_testRecordFieldsExposed()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5 /*battery*/, 7)));

    // 电池是 B 型头（7 B）：battery_id @7、connected @8、voltage_v @9。
    QByteArray record = makeRecord(39, 0, 7, 1);
    const float voltage = 12.6f;
    std::memcpy(record.data() + 9, &voltage, sizeof(voltage));
    QVERIFY(sendResponse(manager, makeRespPage(1, 6, 39, 1, 0x1234, 0, 1, 1, record)));

    const QVariantList records = rowForCode(manager.devices(), 6).value(QStringLiteral("records")).toList();
    QCOMPARE(records.size(), 1);
    const QVariantList fields = records.first().toMap().value(QStringLiteral("fields")).toList();
    QCOMPARE(fields.size(), 13);

    // 0=battery_id、1=connected、2=voltage_v
    const QVariantMap voltageRow = fields.at(2).toMap();
    QCOMPARE(voltageRow.value(QStringLiteral("name")).toString(), QStringLiteral("voltage_v"));
    QCOMPARE(voltageRow.value(QStringLiteral("value")).toString(), QStringLiteral("12.6"));
    QCOMPARE(voltageRow.value(QStringLiteral("unit")).toString(), QStringLiteral("V"));
    QVERIFY(voltageRow.value(QStringLiteral("valid")).toBool());

    // 末尾字段也钉一个，防止中间宽度笔误后字段数仍对、后段整体错位。
    const QVariantMap capacityRow = fields.at(6).toMap();  // capacity @25（u16）
    QCOMPARE(capacityRow.value(QStringLiteral("name")).toString(), QStringLiteral("capacity"));
    QCOMPARE(capacityRow.value(QStringLiteral("unit")).toString(), QStringLiteral("mAh"));
}

void DeviceStatusManagerTest::_testTimestampInvalidRecord()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5 /*battery*/, 7)));

    // flags = TIMESTAMP_VALID(0) | VALUE_INVALID(1)：单实例占位记录（02 §1.7）。
    QByteArray record = makeRecord(39, 0, 1, 0);
    record[2] = static_cast<char>(0x04);
    QVERIFY(sendResponse(manager, makeRespPage(1, 6, 39, 1, 0x1234, 0, 1, 1, record)));

    const QVariantMap recordRow =
        rowForCode(manager.devices(), 6).value(QStringLiteral("records")).toList().first().toMap();
    QVERIFY(!recordRow.value(QStringLiteral("timestampValid")).toBool());
    QVERIFY(recordRow.value(QStringLiteral("valueInvalid")).toBool());
}

void DeviceStatusManagerTest::_testUnknownRecordLayoutRejected()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5 /*battery*/, 7)));

    QSignalSpy spy(&manager, &DeviceStatusManager::classQueryFinished);
    // 电池应为 39 B；发 38 B 的响应头 ⇒ 不得猜测解析，整次查询失败。
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("unknown record layout")));
    QVERIFY(sendResponse(manager, makeRespPage(1, 6, 38, 1, 0x1234, 0, 1, 1, QByteArray(38, '\0'))));
    verifyExpectedLogMessage();

    const QVariantMap row = rowForCode(manager.devices(), 6);
    QCOMPARE(row.value(QStringLiteral("recordCount")).toInt(), 0);
    QCOMPARE(row.value(QStringLiteral("queryState")).toString(), QStringLiteral("failed"));
    QVERIFY(!row.value(QStringLiteral("queryError")).toString().isEmpty());
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.first().at(0).toInt(), 6);
    QCOMPARE(spy.first().at(1).toBool(), false);
}

void DeviceStatusManagerTest::_testATypeRecordFields()
{
    DeviceStatusManager manager(nullptr);
    // 温湿度 111：A 型公共头 11 B，bit 25。
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 25 /*hygrometer*/, 7)));

    QByteArray record = makeRecord(19, 0, 7, 1);
    const float temperature = 25.5f;
    const float humidity = 60.0f;
    std::memcpy(record.data() + 11, &temperature, sizeof(temperature));
    std::memcpy(record.data() + 15, &humidity, sizeof(humidity));
    QVERIFY(sendResponse(manager, makeRespPage(1, 111, 19, 1, 0x1234, 0, 1, 1, record)));

    const QVariantList fields = rowForCode(manager.devices(), 111)
                                    .value(QStringLiteral("records"))
                                    .toList()
                                    .first()
                                    .toMap()
                                    .value(QStringLiteral("fields"))
                                    .toList();
    QCOMPARE(fields.size(), 2);
    QCOMPARE(fields.at(0).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("temperature"));
    QCOMPARE(fields.at(0).toMap().value(QStringLiteral("value")).toString(), QStringLiteral("25.5"));
    QCOMPARE(fields.at(1).toMap().value(QStringLiteral("name")).toString(), QStringLiteral("humidity"));
    QCOMPARE(fields.at(1).toMap().value(QStringLiteral("value")).toString(), QStringLiteral("60"));
}

void DeviceStatusManagerTest::_testValueInvalidRecordHidesFields()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5 /*battery*/, 7)));

    // flags = TIMESTAMP_VALID | VALUE_INVALID；字段是全零占位（电压故意写有效值，
    // 证明遮蔽来自记录级标志，而不是逐字段哨兵）。
    QByteArray record = makeRecord(39, 0, 7, 1);
    record[2] = static_cast<char>(0x02 | 0x04);  // TIMESTAMP_VALID | VALUE_INVALID
    const float voltage = 12.6f;
    std::memcpy(record.data() + 9, &voltage, sizeof(voltage));
    QVERIFY(sendResponse(manager, makeRespPage(1, 6, 39, 1, 0x1234, 0, 1, 1, record)));

    const QVariantList records = rowForCode(manager.devices(), 6).value(QStringLiteral("records")).toList();
    QCOMPARE(records.size(), 1);
    const QVariantMap recordRow = records.first().toMap();
    QVERIFY(recordRow.value(QStringLiteral("valueInvalid")).toBool());

    const QVariantList fields = recordRow.value(QStringLiteral("fields")).toList();
    QCOMPARE(fields.size(), 13);
    for (const QVariant& value : fields) {
        const QVariantMap field = value.toMap();
        QVERIFY(!field.value(QStringLiteral("valid")).toBool());
        QCOMPARE(field.value(QStringLiteral("value")).toString(), QStringLiteral("—"));
    }
}

void DeviceStatusManagerTest::_testMultiPageAssembly()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link bit*/, 7)));

    // comm_link：30 B 记录，10 条 → 7+3 两页（03 §5.6）
    QByteArray all;
    for (int i = 0; i < 10; ++i) {
        all.append(makeRecord(30, i, 7, static_cast<quint32>(100 + i)));
    }

    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xBEEF, 0, 2, 7, all.left(7 * 30))));
    QCOMPARE(rowForCode(manager.devices(), 100).value(QStringLiteral("recordCount")).toInt(), 0);

    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xBEEF, 1, 2, 3, all.mid(7 * 30))));
    const QVariantMap row = rowForCode(manager.devices(), 100);
    QCOMPARE(row.value(QStringLiteral("recordCount")).toInt(), 10);
    QCOMPARE(row.value(QStringLiteral("records")).toList().size(), 10);
    // 按 instance 升序拼接
    QCOMPARE(row.value(QStringLiteral("records")).toList().first().toMap().value(QStringLiteral("instance")).toInt(),
             0);
    QCOMPARE(row.value(QStringLiteral("records")).toList().last().toMap().value(QStringLiteral("instance")).toInt(), 9);
}

void DeviceStatusManagerTest::_testMetadataMismatchDrops()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14, 7)));

    QByteArray record = makeRecord(30, 0, 7, 1);
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 7, 0, 2, 7, QByteArray(7 * 30, '\0'))));
    // 第二页 count 不一致 ⇒ 整次查询丢弃
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("页间元数据不一致")));
    QVERIFY(sendResponse(manager, makeRespPage(9, 100, 30, 2, 7, 1, 2, 3, QByteArray(3 * 30, '\0'))));
    verifyExpectedLogMessage();
    QCOMPARE(rowForCode(manager.devices(), 100).value(QStringLiteral("recordCount")).toInt(), 0);
}

void DeviceStatusManagerTest::_testManifestChangeClearsRecords()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5, 7)));
    QVERIFY(sendResponse(manager, makeRespPage(1, 6, 39, 1, 1, 0, 1, 1, makeRecord(39, 0, 7, 1))));
    QCOMPARE(rowForCode(manager.devices(), 6).value(QStringLiteral("recordCount")).toInt(), 1);

    // manifest 变化 ⇒ 记录缓存清空（03 §7），位图按新目录保留
    QVERIFY(sendNotify(manager, makeSummary(2, 2, 2, 0x05, 5, 7)));
    QCOMPARE(rowForCode(manager.devices(), 6).value(QStringLiteral("recordCount")).toInt(), 0);
}

void DeviceStatusManagerTest::_testResultErrorProducesNoRecords()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5, 7)));

    QByteArray payload = makeRespPage(0, 6, 39, 1, 0, 0, 1, 0, QByteArray());
    payload[2] = 2;  // INSTANCE_OUT_OF_RANGE
    QVERIFY(sendResponse(manager, payload));

    const QVariantMap row = rowForCode(manager.devices(), 6);
    QCOMPARE(row.value(QStringLiteral("recordCount")).toInt(), 0);
    // 失败原因进界面（非重试类错误）
    QVERIFY(!row.value(QStringLiteral("queryError")).toString().isEmpty());
}

void DeviceStatusManagerTest::_testClassQueryFinishedSignal()
{
    // 界面「点击色块 → 查询 → 弹框」的时机判据：**多页组合完成**才弹，不是收到第一页就弹。
    // 故这里的判据不是「有没有信号」，而是「第几页之后才有」。
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link*/, 7)));

    QSignalSpy spy(&manager, &DeviceStatusManager::classQueryFinished);
    QVERIFY(spy.isValid());

    QByteArray all;
    for (int i = 0; i < 10; ++i) {
        all.append(makeRecord(30, i, 7, static_cast<quint32>(100 + i)));
    }

    // 第一页（7/10）：还差一页 ⇒ 不得发信号
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xBEEF, 0, 2, 7, all.left(7 * 30))));
    QCOMPARE(spy.count(), 0);

    // 第二页凑齐 ⇒ 恰发一次，ok=true
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xBEEF, 1, 2, 3, all.mid(7 * 30))));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 100);
    QCOMPARE(spy.at(0).at(1).toBool(), true);

    // 记录数与响应头不符 ⇒ 终结但 ok=false（不弹「成功」框）
    spy.clear();
    QByteArray short9;
    for (int i = 0; i < 9; ++i) {
        short9.append(makeRecord(30, i, 7, static_cast<quint32>(200 + i)));
    }
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xC0DE, 0, 2, 7, short9.left(7 * 30))));
    QCOMPARE(spy.count(), 0);
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg,
                     QRegularExpression(QStringLiteral("record count mismatch for code")));
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xC0DE, 1, 2, 2, short9.mid(7 * 30))));
    verifyExpectedLogMessage();
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 100);
    QCOMPARE(spy.at(0).at(1).toBool(), false);

    // count=0 是**合法空结果**（已安装但零实例）⇒ 查询完成，ok=true，对话框显示 0 条
    spy.clear();
    QVERIFY(sendResponse(manager, makeRespPage(0, 100, 30, 2, 0xFEED, 0, 1, 0, QByteArray())));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toInt(), 100);
    QCOMPARE(spy.at(0).at(1).toBool(), true);
}

void DeviceStatusManagerTest::_testRowCarriesCatalogKey()
{
    // 图标路径 = `/res/device_icons/<编号>-<key>.svg`，由界面按行里的 `code` + `key` 拼装。
    // catalog 新增字段会被 dc 工具的下次生成冲掉，所以图标名只能从这里来；
    // 若 `key` 没透传，界面上每块都会是一张不存在的图（静默空白），不会报错。
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link bit*/, 7)));

    const QVariantMap row = rowForCode(manager.devices(), 100);
    QCOMPARE(row.value(QStringLiteral("code")).toInt(), 100);
    QCOMPARE(row.value(QStringLiteral("key")).toString(), QStringLiteral("comm_link"));
}

void DeviceStatusManagerTest::_testCommLinkFailShownAsOk()
{
    // 2026-12-04 用户裁定（显示层变通，不是协议改动）：
    //   类别 100 的 FAIL（字符串 `100`，数值 1）只表示「PX4 没收到 GCS 心跳」。
    //   在本架构里这是 §2.5 的**结构性恒假**（建链后网关强制拦截 QGC 加密心跳），
    //   而 QGC 能收到这一帧 80010 本身已证明链路是通的 ⇒ 显示为 OK（`111`）。
    //   只改写 FAIL：WARN（`110`）/CRITICAL（`101`）携带真实降级/解锁阻断信息，必须保留。
    auto set3 = [](QByteArray& bitmap, int bit, int value) {
        const int bitOffset = 3 * bit;
        const int byteIndex = bitOffset / 8;
        const int shift = bitOffset % 8;
        const quint16 word = static_cast<quint16>((value & 0x7) << shift);
        bitmap[byteIndex] = static_cast<char>(bitmap.at(byteIndex) | (word & 0xFF));
        if ((shift > 5) && ((byteIndex + 1) < bitmap.size())) {
            bitmap[byteIndex + 1] = static_cast<char>(bitmap.at(byteIndex + 1) | (word >> 8));
        }
    };
    auto sendBitmap = [](DeviceStatusManager& manager, const QByteArray& bitmap) {
        QByteArray payload = makeSummary(1, 1, 1, 0);
        payload.replace(1, 11, bitmap);
        return sendNotify(manager, payload);
    };

    // 1) 100 = FAIL，同时电池(bit5)也是 FAIL：只改写 100，不能波及其他类别。
    {
        QByteArray bitmap(11, '\0');
        set3(bitmap, 14, 1);  // comm_link FAIL
        set3(bitmap, 5, 1);   // battery FAIL

        DeviceStatusManager manager(nullptr);
        QVERIFY(sendBitmap(manager, bitmap));

        const QVariantList rows = manager.devices();
        const QVariantMap commLink = rowForCode(rows, 100);
        QCOMPARE(commLink.value(QStringLiteral("statusCode")).toInt(), 7);
        QCOMPARE(commLink.value(QStringLiteral("statusText")).toString(), QStringLiteral("正常"));
        QCOMPARE(commLink.value(QStringLiteral("statusLevel")).toString(), QStringLiteral("ok"));

        const QVariantMap battery = rowForCode(rows, 6);
        QCOMPARE(battery.value(QStringLiteral("statusCode")).toInt(), 1);
        // 电池是 C 类：数值 1 读作「空/不可用」（01 §2.1），不是 H 类的「故障/不可用」。
        QCOMPARE(battery.value(QStringLiteral("statusText")).toString(), QStringLiteral("空/不可用"));
    }

    // 2) 100 = WARN / CRITICAL：原样保留（这两种不是本条变通的目标）。
    for (const int code : {3, 5}) {
        QByteArray bitmap(11, '\0');
        set3(bitmap, 14, code);

        DeviceStatusManager manager(nullptr);
        QVERIFY(sendBitmap(manager, bitmap));

        const QVariantMap commLink = rowForCode(manager.devices(), 100);
        QCOMPARE(commLink.value(QStringLiteral("statusCode")).toInt(), code);
    }
}

void DeviceStatusManagerTest::_testRecordFlagBits()
{
    // 02 §1.11：bit0 STATUS_IS_CLASS_LEVEL / bit1 TIMESTAMP_VALID / bit2 VALUE_INVALID。
    // 原实现把 VALUE_INVALID 当 bit0 读 —— 这条用例就是那一处的判据：
    //   · flags=0x06（TIMESTAMP_VALID|VALUE_INVALID）⇒ valueInvalid=true
    //   · flags=0x03（TIMESTAMP_VALID|STATUS_IS_CLASS_LEVEL）⇒ valueInvalid=**false**
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 5 /*battery bit*/, 7)));

    auto record = [](int instance, quint8 flags) {
        QByteArray r(39, '\0');
        r[0] = static_cast<char>(instance);
        r[1] = static_cast<char>(7);
        r[2] = static_cast<char>(flags);
        return r;
    };
    QByteArray records = record(0, 0x02 | 0x04);
    records.append(record(1, 0x02 | 0x01));
    QVERIFY(sendResponse(manager, makeRespPage(2, 6, 39, 1, 0x1234, 0, 1, 2, records)));

    const QVariantList rows = rowForCode(manager.devices(), 6).value(QStringLiteral("records")).toList();
    QCOMPARE(rows.size(), 2);
    QCOMPARE(rows.at(0).toMap().value(QStringLiteral("valueInvalid")).toBool(), true);
    QCOMPARE(rows.at(1).toMap().value(QStringLiteral("valueInvalid")).toBool(), false);
    QCOMPARE(rows.at(1).toMap().value(QStringLiteral("timestampValid")).toBool(), true);
}

void DeviceStatusManagerTest::_testOrphanBurstProducesNoSignal()
{
    // 本用例里没有任何 active 查询（不发上行），只喂一页 80012 让 burst 建起来 ——
    // 这正是「active 已被超时摘掉、burst 还没到期」之后的状态。
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link*/, 7)));
    // -1（不是 0）：判据是 `now - created > timeout`，同一毫秒内差值为 0，`0 > 0` 不成立。
    manager.setPageTimeoutMs(-1);

    QSignalSpy spy(&manager, &DeviceStatusManager::classQueryFinished);
    QVERIFY(spy.isValid());

    QByteArray all;
    for (int i = 0; i < 10; ++i) {
        all.append(makeRecord(30, i, 7, static_cast<quint32>(100 + i)));
    }
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 0xBEEF, 0, 2, 7, all.left(7 * 30))));
    QCOMPARE(spy.count(), 0);

    // `_queryTick` 先扫超时：burst 超过 0 ms ⇒ `_dropBurst`，但该 queryId 没有 active
    // ⇒ 属孤立 burst，不得终结用户还没等到的那次查询。
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("分页超时")));
    QVERIFY(QMetaObject::invokeMethod(&manager, "_queryTick", Qt::DirectConnection));
    verifyExpectedLogMessage();

    QCOMPARE(spy.count(), 0);
}

void DeviceStatusManagerTest::_testQueryReqPackUsesGivenChannel()
{
    constexpr uint8_t kLinkChan = MAVLINK_COMM_1;
    mavlink_reset_channel_status(kLinkChan);

    const uint8_t payload[MAVLINK_MSG_ID_DEVICE_QUERY_REQ_LEN] = {0, 0, 8, 0xFF, 1, 0, 0, 0};
    mavlink_status_t* const status = mavlink_get_channel_status(kLinkChan);
    const uint8_t expected = status->current_tx_seq;

    mavlink_message_t msg{};
    (void) mavlink_msg_device_query_req_pack_chan(kLinkChan, 1, 1, &msg, payload);

    QCOMPARE(msg.seq, expected);
    QCOMPARE(status->current_tx_seq, static_cast<uint8_t>(expected + 1));

    // 兼容入口（COMM_0）保持原有行为，供测试/回放构造帧。
    mavlink_status_t* const status0 = mavlink_get_channel_status(MAVLINK_COMM_0);
    const uint8_t expected0 = status0->current_tx_seq;
    mavlink_message_t msg0{};
    (void) mavlink_msg_device_query_req_pack(1, 1, &msg0, payload);
    QCOMPARE(msg0.seq, expected0);
    QCOMPARE(status0->current_tx_seq, static_cast<uint8_t>(expected0 + 1));
}

void DeviceStatusManagerTest::_testClassStatusMismatchDrops()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link*/, 7)));

    QByteArray all;
    for (int i = 0; i < 10; ++i) {
        all.append(makeRecord(30, i, 7, static_cast<quint32>(100 + i)));
    }
    QVERIFY(sendResponse(manager, makeRespPage(10, 100, 30, 2, 7, 0, 2, 7, all.left(7 * 30))));

    // 第二页 class_status 与首屏不同（7 → 3）⇒ 整份 burst 丢弃（03 §3.3 / §5.4）
    QByteArray page1 = makeRespPage(10, 100, 30, 2, 7, 1, 2, 3, all.mid(7 * 30));
    page1[3] = 3;
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("页间元数据不一致")));
    QVERIFY(sendResponse(manager, page1));
    verifyExpectedLogMessage();
    QCOMPARE(rowForCode(manager.devices(), 100).value(QStringLiteral("recordCount")).toInt(), 0);
}

void DeviceStatusManagerTest::_testRetryBackoffLadder()
{
    // 03 §6.2：首次失败后 1 s，第二次后 2 s，第三次起 5 s（上限）。
    QCOMPARE(DeviceStatusManager::retryBackoffMs(0), 1000);
    QCOMPARE(DeviceStatusManager::retryBackoffMs(1), 2000);
    QCOMPARE(DeviceStatusManager::retryBackoffMs(2), 5000);
    QCOMPARE(DeviceStatusManager::retryBackoffMs(9), 5000);
    // 负数（防御性：不应发生）按首次处理，不得越界读退避表。
    QCOMPARE(DeviceStatusManager::retryBackoffMs(-1), 1000);
}

void DeviceStatusManagerTest::_testZeroLengthDegradedFrameDropped()
{
    DeviceStatusManager manager(nullptr);
    const QByteArray zeros(kPayloadLen, '\0');

    // MAVLink v2 打包时 payload 至少保留 1 B（`_mav_trim_payload` 的条件是 `length > 1`），
    // 所以长度为 0 的帧不可能由 pack 产生——它只来自加密层「超过 227 B 退化为空 payload」
    // （02 §1.2）。这里 pack 后把 len 置 0，构造接收侧看到的退化帧形状。
    mavlink_message_t notifyMsg{};
    (void) mavlink_msg_device_notify_pack(1, 1, &notifyMsg, reinterpret_cast<const uint8_t*>(zeros.constData()));
    QCOMPARE(notifyMsg.len, uint8_t(1));
    notifyMsg.len = 0;

    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("80010 empty payload")));
    manager.handleNotify(notifyMsg);
    verifyExpectedLogMessage();
    QVERIFY(!manager.summaryReceived());

    mavlink_message_t respMsg{};
    (void) mavlink_msg_device_query_resp_pack(1, 1, &respMsg, reinterpret_cast<const uint8_t*>(zeros.constData()));
    QCOMPARE(respMsg.len, uint8_t(1));
    respMsg.len = 0;

    QSignalSpy devicesSpy(&manager, &DeviceStatusManager::devicesChanged);
    QSignalSpy finishedSpy(&manager, &DeviceStatusManager::classQueryFinished);
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("80012 empty payload")));
    manager.handleQueryResponse(respMsg);
    verifyExpectedLogMessage();
    QCOMPARE(devicesSpy.count(), 0);
    QCOMPARE(finishedSpy.count(), 0);
}

void DeviceStatusManagerTest::_testStaleResponseIgnoredWhileNewerActive()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link*/, 7)));

    // 旧查询 qid=7 超时后重试：新 qid=8 在途。
    manager.trackActiveQueryForTest(100, 8);
    QSignalSpy finishedSpy(&manager, &DeviceStatusManager::classQueryFinished);

    // 旧 qid 的迟到完整响应：若照常处理会写入记录并提前发「完成」。
    expectLogMessage("Vehicle.DeviceStatus", QtWarningMsg, QRegularExpression(QStringLiteral("ignore stale 80012")));
    QVERIFY(sendResponse(manager, makeRespPage(1, 100, 30, 2, 7, 0, 1, 1, makeRecord(30, 0, 7, 1))));
    verifyExpectedLogMessage();

    QCOMPARE(finishedSpy.count(), 0);
    QCOMPARE(rowForCode(manager.devices(), 100).value(QStringLiteral("recordCount")).toInt(), 0);

    // 新查询自己的响应照常完成。
    QVERIFY(sendResponse(manager, makeRespPage(1, 100, 30, 2, 8, 0, 1, 1, makeRecord(30, 0, 7, 2))));
    QCOMPARE(finishedSpy.count(), 1);
    QCOMPARE(rowForCode(manager.devices(), 100).value(QStringLiteral("recordCount")).toInt(), 1);
}

void DeviceStatusManagerTest::_testIntegrityRequiresSummaryV2()
{
    DeviceStatusManager manager(nullptr);

    // 只收到 type=0：11 B 位图没有 bit29 的完整 3 bit，必须按「未知」而非「未安装」。
    // ‼️ 夹具必须让位图**自己**说「已安装」：真实 V1 帧里 015 的 b0（byte10/bit7）
    //    常态为 1。若夹具全 0，删掉 `_haveV2` 判据后 `integrityStatus()` 仍因
    //    「位图 000」返回 -1 ⇒ 假绿（评审实测）。
    QByteArray v1 = makeSummary(1, 1, 1, 0x01);
    v1[11] = static_cast<char>(v1.at(11) | 0x80); // bit29 b0 = 1（V1 只能表达这一位）
    QVERIFY(sendNotify(manager, v1));
    QCOMPARE(manager.integrityStatus(), -1);
    QCOMPARE(manager.integrityText(), QStringLiteral("未知"));
    QCOMPARE(manager.integrityLevel(), QStringLiteral("off"));
    QVERIFY(rowForCode(manager.devices(), 15).isEmpty());
    // 夹具自证：位图本身读出来是 001（危机）——证明上面那个 -1 确实来自「不是 V2」。
    QCOMPARE(DeviceStatusManager::classStatusFromBitmap(v1.mid(1, 11), 29), 1);

    // 111：常态完好
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 2, 2, 0x01, 29 /*虚拟类*/, 7)));
    QCOMPARE(manager.integrityStatus(), 7);
    QCOMPARE(manager.integrityText(), QStringLiteral("完好"));
    QCOMPARE(manager.integrityLevel(), QStringLiteral("ok"));
    QVERIFY(rowForCode(manager.devices(), 15).isEmpty());  // 虚拟类不进普通设备行

    // 100：危机
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 3, 3, 0x01, 29, 1)));
    QCOMPARE(manager.integrityStatus(), 1);
    QCOMPARE(manager.integrityText(), QStringLiteral("危机"));
    QCOMPARE(manager.integrityLevel(), QStringLiteral("bad"));

    // 可选 110：无法评估
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 4, 4, 0x01, 29, 3)));
    QCOMPARE(manager.integrityText(), QStringLiteral("无法评估"));
    QCOMPARE(manager.integrityLevel(), QStringLiteral("warn"));
}

void DeviceStatusManagerTest::_testLateV1DoesNotDowngradeV2()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 1, 1, 0x01, 29, 7)));
    QCOMPARE(manager.integrityStatus(), 7);

    // 同一快照的 type=0 迟到（双发、seq 相同、非重启）：不得把 12 B 位图降回 11 B。
    // ‼️ 真实顺序是 V1→V2（`DEVICE_NOTIFY.hpp`）；这里先 V2 后 V1 模拟乱序/重传。
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0)));
    QCOMPARE(manager.integrityStatus(), 7);

    // 乱序配对帧带 FULL_SNAPSHOT + seq=1 时也不得被误判成「重启」清掉 V2：
    // 判据是 `sameSnapshotSeq`（seq 与上一帧相同），不是单独的 seq==1。
    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01)));
    QCOMPARE(manager.integrityStatus(), 7);
}

void DeviceStatusManagerTest::_testCompanionV1DoesNotKeepSummaryFresh()
{
    DeviceStatusManager manager(nullptr);
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 1, 1, 0x01, 29, 7)));
    QCOMPARE(manager.integrityStatus(), 7);

    // V2 停发（固件回退/配置变更），只剩 V1。V1 继续被当作过渡期帧忽略，
    // 但**不得刷新概要年龄**——否则 `summaryStale()` 永不成立，完好性会永久冻结在 7。
    QVERIFY(sendNotify(manager, makeSummary(1, 2, 2, 0)));
    QVERIFY(sendNotify(manager, makeSummary(1, 3, 3, 0)));
    manager.setSummaryAgeForTest(6);  // 6 s > kSummaryStaleSec(5)
    QCOMPARE(manager.integrityStatus(), -1);
    QCOMPARE(manager.integrityText(), QStringLiteral("未知"));

    // 过期之后再收到陈旧 V1：年龄**不得**被刷新回 0（生产里由 1 s 定时器重算）。
    QVERIFY(sendNotify(manager, makeSummary(1, 4, 4, 0)));
    manager.tickSummaryAgeForTest();
    QVERIFY2(manager.summaryStale(), "陈旧 V1 不得刷新概要年龄");
    QCOMPARE(manager.integrityStatus(), -1);

    // 新 V2 到达 ⇒ 年龄归零、完好性恢复。
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 5, 5, 0x01, 29, 7)));
    QCOMPARE(manager.integrityStatus(), 7);
}

void DeviceStatusManagerTest::_testIntegrityZeroBitmapIsUnknown()
{
    DeviceStatusManager manager(nullptr);
    // V2 已收到，但 bit29 = 000（有效清单下不出现，01 §6.4）⇒ 未知，不是「未安装」。
    QVERIFY(sendNotify(manager, makeSummaryV2(1, 1, 1, 0x01, -1 /*不写安装位*/, 0)));
    QCOMPARE(manager.integrityStatus(), -1);
    QCOMPARE(manager.integrityText(), QStringLiteral("未知"));
}

void DeviceStatusManagerTest::_testSummaryDoesNotAutoQuery()
{
    // 2026-12-02 用户裁定：SUMMARY 只更新状态灯，不自动发 80011。
    // 旧实现在首帧与 CHANGE_EVENT 上会把「关键类」入队；概要过期还会 1 Hz 兜底。
    // 这里用 comm_link（bit14）证明三条路径都不再入队 —— 否则这个用例在旧实现上必红。
    DeviceStatusManager manager(nullptr);

    QVERIFY(sendNotify(manager, makeSummary(1, 1, 1, 0x01, 14 /*comm_link*/, 7)));  // 首帧
    QCOMPARE(manager.pendingQueryCountForTest(), 0);

    QVERIFY(sendNotify(manager, makeSummary(1, 2, 2, 0x02, 14 /*comm_link*/, 3)));  // CHANGE_EVENT
    QCOMPARE(manager.pendingQueryCountForTest(), 0);

    // 概要过期：只把完好性变成未知（起飞闸 fail-closed），不得兜底查询。
    manager.setSummaryAgeForTest(10);  // 10 s > kSummaryStaleSec(5)
    QCOMPARE(manager.pendingQueryCountForTest(), 0);
}

UT_REGISTER_TEST(DeviceStatusManagerTest, TestLabel::Unit, TestLabel::Vehicle)
