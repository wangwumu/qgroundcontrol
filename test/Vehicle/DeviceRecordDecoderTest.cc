#include "DeviceRecordDecoderTest.h"

#include <QtCore/QByteArray>
#include <QtCore/QList>
#include <QtCore/QString>
#include <cmath>
#include <cstring>
#include <limits>

#include "DeviceRecordDecoder.h"

namespace {

/// 把值按内存布局写入记录（本机/QGC 目标平台为小端，与协议一致）。
template <typename T>
void put(QByteArray& record, int offset, T value)
{
    Q_ASSERT((offset >= 0) && ((offset + static_cast<int>(sizeof(T))) <= record.size()));
    std::memcpy(record.data() + offset, &value, sizeof(T));
}

QList<DeviceField> decodeRecord(int code, const QByteArray& record)
{
    return DeviceRecordDecoder::decode(code, reinterpret_cast<const uint8_t*>(record.constData()), record.size());
}

DeviceField fieldNamed(const QList<DeviceField>& fields, const char* name)
{
    for (const DeviceField& f : fields) {
        if (f.name == QLatin1String(name)) {
            return f;
        }
    }
    return {};
}

/// 02 §3 汇总表：每个类别的 `record_size` / `record_format_ver`。
struct LayoutExpect
{
    int code;
    int size;
    int ver;
};

constexpr LayoutExpect kLayoutTable[] = {
    {1, 35, 1},   {2, 35, 1},   {3, 31, 1},   {4, 23, 1},   {5, 85, 1},   {6, 39, 1},   {7, 61, 1},   {8, 24, 2},
    {9, 11, 1},   {10, 35, 1},  {11, 21, 1},  {12, 45, 1},  {13, 99, 1},  {14, 11, 1},  {100, 30, 2}, {101, 51, 1},
    {102, 11, 1}, {103, 60, 1}, {104, 21, 1}, {105, 10, 1}, {106, 31, 1}, {107, 55, 1}, {108, 16, 1}, {109, 29, 1},
    {110, 35, 1}, {111, 19, 1}, {200, 10, 1}, {201, 17, 1}, {202, 10, 1},
};

}  // namespace

void DeviceRecordDecoderTest::_testLayoutTable()
{
    for (const LayoutExpect& expect : kLayoutTable) {
        int size = 0;
        int ver = 0;
        QVERIFY2(DeviceRecordDecoder::layout(expect.code, &size, &ver),
                 qPrintable(QStringLiteral("类别 %1 应有布局").arg(expect.code)));
        QCOMPARE(size, expect.size);
        QCOMPARE(ver, expect.ver);

        // 每类的全零记录都必须能解出非空字段表（偏移累加不越界）。
        QVERIFY(!decodeRecord(expect.code, QByteArray(expect.size, '\0')).isEmpty());
    }

    // 预留/未装备/越界类别没有布局。
    QVERIFY(!DeviceRecordDecoder::layout(0));
    QVERIFY(!DeviceRecordDecoder::layout(15));
    QVERIFY(!DeviceRecordDecoder::layout(99));
    QVERIFY(!DeviceRecordDecoder::layout(300));

    // 参数可省略。
    QVERIFY(DeviceRecordDecoder::layout(1));
}

void DeviceRecordDecoderTest::_testHeaderWidths()
{
    // 陀螺仪是 A 型：公共头 11 B。把 99 写进公共头区间，`x` 仍取偏移 11。
    QByteArray gyro(35, '\0');
    put<float>(gyro, 7, 99.0f);
    put<float>(gyro, 11, 1.5f);
    const QList<DeviceField> gyroFields = decodeRecord(1, gyro);
    QCOMPARE(gyroFields.size(), 7);
    QCOMPARE(gyroFields.at(0).name, QStringLiteral("x"));
    QCOMPARE(gyroFields.at(0).value, QStringLiteral("1.5"));

    // 电池是 B 型：公共头 7 B，`battery_id` 紧接其后。
    QByteArray battery(39, '\0');
    put<quint8>(battery, 7, 2);
    put<float>(battery, 9, 12.6f);
    const QList<DeviceField> batteryFields = decodeRecord(6, battery);
    QCOMPARE(batteryFields.size(), 13);
    QCOMPARE(fieldNamed(batteryFields, "battery_id").value, QStringLiteral("2"));
    QCOMPARE(fieldNamed(batteryFields, "voltage_v").value, QStringLiteral("12.6"));
    QCOMPARE(fieldNamed(batteryFields, "voltage_v").unit, QStringLiteral("V"));
    QVERIFY(fieldNamed(batteryFields, "voltage_v").valid);
}

void DeviceRecordDecoderTest::_testGyroAccelFields()
{
    QByteArray record(35, '\0');
    put<float>(record, 11, 1.5f);
    put<float>(record, 15, -2.25f);
    put<float>(record, 19, 3.0f);
    put<float>(record, 23, 42.5f);
    put<quint32>(record, 27, 7u);
    put<quint8>(record, 31, 1);
    put<quint8>(record, 32, 2);
    put<quint8>(record, 33, 3);
    put<quint8>(record, 34, 9);

    const QList<DeviceField> fields = decodeRecord(1, record);
    QCOMPARE(fields.size(), 7);
    QCOMPARE(fields.at(1).value, QStringLiteral("-2.25"));
    QCOMPARE(fields.at(2).value, QStringLiteral("3"));
    QCOMPARE(fields.at(3).name, QStringLiteral("temperature"));
    QCOMPARE(fields.at(3).value, QStringLiteral("42.5"));
    QCOMPARE(fields.at(3).unit, QStringLiteral("°C"));
    QCOMPARE(fields.at(4).name, QStringLiteral("error_count"));
    QCOMPARE(fields.at(4).value, QStringLiteral("7"));
    QCOMPARE(fields.at(5).name, QStringLiteral("clip_counter"));
    QCOMPARE(fields.at(5).value, QStringLiteral("1, 2, 3"));
    QCOMPARE(fields.at(6).name, QStringLiteral("samples"));
    QCOMPARE(fields.at(6).value, QStringLiteral("9"));
}

void DeviceRecordDecoderTest::_testEscAndCommLink()
{
    // ESC（008）：B 型头 7 B，`record_format_ver=2`。
    QByteArray esc(24, '\0');
    put<quint8>(esc, 7, 3);
    put<float>(esc, 8, 35.5f);
    put<float>(esc, 12, 22.2f);
    put<float>(esc, 16, 5.5f);
    put<qint32>(esc, 20, 1234);
    const QList<DeviceField> escFields = decodeRecord(8, esc);
    QCOMPARE(escFields.size(), 5);
    QCOMPARE(escFields.at(0).name, QStringLiteral("actuator_function"));
    QCOMPARE(escFields.at(0).value, QStringLiteral("3"));
    QCOMPARE(escFields.at(1).value, QStringLiteral("35.5"));
    QCOMPARE(escFields.at(2).value, QStringLiteral("22.2"));
    QCOMPARE(escFields.at(3).value, QStringLiteral("5.5"));
    QCOMPARE(escFields.at(4).name, QStringLiteral("rpm"));
    QCOMPARE(escFields.at(4).value, QStringLiteral("1234"));
    QCOMPARE(escFields.at(4).unit, QStringLiteral("RPM"));

    // 通信链路（100）：B 型头 7 B，尾部两个速率是 f32。
    QByteArray link(30, '\0');
    put<quint8>(link, 7, 1);
    put<quint8>(link, 8, 2);
    put<quint8>(link, 9, 0x05);
    put<float>(link, 10, 1250.0f);
    put<float>(link, 14, 100.5f);
    put<float>(link, 18, 200.5f);
    put<float>(link, 22, 0.5f);
    put<float>(link, 26, 0.25f);
    const QList<DeviceField> linkFields = decodeRecord(100, link);
    QCOMPARE(linkFields.size(), 8);
    QCOMPARE(linkFields.at(2).name, QStringLiteral("link_flags"));
    QCOMPARE(linkFields.at(2).value, QStringLiteral("0x05"));
    QCOMPARE(linkFields.at(3).name, QStringLiteral("data_rate"));
    QCOMPARE(linkFields.at(3).value, QStringLiteral("1250"));
    QCOMPARE(linkFields.at(3).unit, QStringLiteral("B/s"));
    QCOMPARE(linkFields.at(7).name, QStringLiteral("rx_message_lost_rate"));
    QCOMPARE(linkFields.at(7).value, QStringLiteral("0.25"));
}

void DeviceRecordDecoderTest::_testDistanceFields()
{
    QByteArray record(21, '\0');
    put<quint16>(record, 11, 20);
    put<quint16>(record, 13, 300);
    put<quint16>(record, 15, 150);
    put<qint8>(record, 17, -5);
    put<quint8>(record, 18, 1);
    put<quint8>(record, 19, 2);
    put<quint8>(record, 20, 3);

    const QList<DeviceField> fields = decodeRecord(11, record);
    QCOMPARE(fields.size(), 7);
    QCOMPARE(fields.at(0).name, QStringLiteral("min_distance_cm"));
    QCOMPARE(fields.at(0).value, QStringLiteral("20"));
    QCOMPARE(fields.at(0).unit, QStringLiteral("cm"));
    QCOMPARE(fields.at(2).value, QStringLiteral("150"));
    QCOMPARE(fields.at(3).name, QStringLiteral("signal_quality"));
    QCOMPARE(fields.at(3).value, QStringLiteral("-5"));
    QCOMPARE(fields.at(3).unit, QStringLiteral("%"));
    QCOMPARE(fields.at(6).name, QStringLiteral("mode"));
    QCOMPARE(fields.at(6).value, QStringLiteral("3"));
}

void DeviceRecordDecoderTest::_testGpsFields()
{
    QByteArray record(85, '\0');
    put<double>(record, 11, 39.9043795);
    put<double>(record, 19, 116.4074);
    put<float>(record, 27, 50.5f);
    put<quint8>(record, 31, 3);
    put<quint8>(record, 32, 12);
    put<quint8>(record, 69, 0x0A);
    put<quint64>(record, 70, 0);      // time_utc_usec = 0 ⇒ 不可用
    put<quint32>(record, 81, 0x100);  // system_error 位图

    const QList<DeviceField> fields = decodeRecord(5, record);
    QCOMPARE(fields.size(), 20);
    QCOMPARE(fields.at(0).name, QStringLiteral("latitude_deg"));
    QCOMPARE(fields.at(0).value, QStringLiteral("39.9043795"));
    QCOMPARE(fields.at(1).value, QStringLiteral("116.4074000"));
    QCOMPARE(fields.at(2).value, QStringLiteral("50.5"));
    QCOMPARE(fields.at(3).name, QStringLiteral("fix_type"));
    QCOMPARE(fields.at(3).value, QStringLiteral("3"));
    QCOMPARE(fields.at(4).name, QStringLiteral("satellites_used"));
    QCOMPARE(fields.at(4).value, QStringLiteral("12"));
    QCOMPARE(fields.at(14).name, QStringLiteral("flags"));
    QCOMPARE(fields.at(14).value, QStringLiteral("0x0A"));
    QCOMPARE(fields.at(15).name, QStringLiteral("time_utc_usec"));
    QVERIFY(!fields.at(15).valid);
    QCOMPARE(fields.at(15).value, QStringLiteral("—"));
    QCOMPARE(fields.at(19).name, QStringLiteral("system_error"));
    QCOMPARE(fields.at(19).value, QStringLiteral("0x00000100"));

    // 非零 UTC 正常显示。
    put<quint64>(record, 70, 1700000000000000ull);
    QCOMPARE(fieldNamed(decodeRecord(5, record), "time_utc_usec").value, QStringLiteral("1700000000000000"));
}

void DeviceRecordDecoderTest::_testUnavailableSentinels()
{
    // f32 NaN（电池电压）。
    QByteArray battery(39, '\0');
    put<float>(battery, 9, std::numeric_limits<float>::quiet_NaN());
    const DeviceField voltage = fieldNamed(decodeRecord(6, battery), "voltage_v");
    QCOMPARE(voltage.value, QStringLiteral("—"));
    QVERIFY(!voltage.valid);

    // u8 255（燃油百分比，02 §1.9）。
    QByteArray tank(29, '\0');
    put<quint8>(tank, 12, 255);
    const DeviceField percent = fieldNamed(decodeRecord(109, tank), "percent_remaining");
    QCOMPARE(percent.value, QStringLiteral("—"));
    QCOMPARE(percent.unit, QStringLiteral("%"));
    QVERIFY(!percent.valid);

    // u32 0xFFFFFFFF（ADS-B 最近报文年龄）。
    QByteArray adsb(16, '\0');
    put<quint32>(adsb, 9, 0xFFFFFFFFu);
    const DeviceField age = fieldNamed(decodeRecord(108, adsb), "last_report_age_ms");
    QCOMPARE(age.value, QStringLiteral("从未收到"));
    QVERIFY(!age.valid);

    // i8 最小值（距离传感器信号质量）。
    QByteArray distance(21, '\0');
    put<qint8>(distance, 17, std::numeric_limits<qint8>::min());
    const DeviceField quality = fieldNamed(decodeRecord(11, distance), "signal_quality");
    QCOMPARE(quality.value, QStringLiteral("—"));
    QVERIFY(!quality.valid);

    // u8 255 只对声明了该哨兵的字段生效：无该标志的 255 原样显示。
    QByteArray camera(11, '\0');
    put<quint8>(camera, 9, 255);   // state
    put<quint8>(camera, 10, 255);  // error（声明了 Unavail255）
    const QList<DeviceField> cameraFields = decodeRecord(102, camera);
    QCOMPARE(fieldNamed(cameraFields, "state").value, QStringLiteral("255"));
    QVERIFY(fieldNamed(cameraFields, "state").valid);
    QCOMPARE(fieldNamed(cameraFields, "error").value, QStringLiteral("—"));
    QVERIFY(!fieldNamed(cameraFields, "error").valid);
}

void DeviceRecordDecoderTest::_testOdidDegE7()
{
    QByteArray record(55, '\0');
    record[7] = 0x01;
    record[8] = 0x02;
    record[9] = 0x03;
    put<qint32>(record, 27, 399043795);    // operator_latitude
    put<qint32>(record, 31, -1164074000);  // operator_longitude

    const QList<DeviceField> fields = decodeRecord(107, record);
    QCOMPARE(fields.size(), 12);
    QCOMPARE(fields.at(0).name, QStringLiteral("id_or_mac"));
    QVERIFY(fields.at(0).value.startsWith(QStringLiteral("0x010203")));
    QCOMPARE(fields.at(0).value.size(), 2 + 40);
    QCOMPARE(fields.at(1).name, QStringLiteral("operator_latitude"));
    QCOMPARE(fields.at(1).value, QStringLiteral("39.9043795"));
    QCOMPARE(fields.at(1).unit, QStringLiteral("deg"));
    QCOMPARE(fields.at(2).value, QStringLiteral("-116.4074000"));
}

void DeviceRecordDecoderTest::_testUnknownAndMismatchedSize()
{
    // 未知类别：空表。
    QVERIFY(decodeRecord(0, QByteArray(23, '\0')).isEmpty());
    QVERIFY(decodeRecord(300, QByteArray(23, '\0')).isEmpty());

    // 记录长度与布局不符：空表，不越界读。
    QVERIFY(decodeRecord(5, QByteArray(84, '\0')).isEmpty());
    QVERIFY(decodeRecord(5, QByteArray(86, '\0')).isEmpty());

    // 空指针：空表。
    QVERIFY(DeviceRecordDecoder::decode(5, nullptr, 85).isEmpty());
}

void DeviceRecordDecoderTest::_testNegativeSentinels()
{
    // 电池：current_a / remaining 的 -1 是无效（02 §2.5），电压仍是真值。
    QByteArray battery(39, '\0');
    put<float>(battery, 9, 12.6f);
    put<float>(battery, 13, -1.0f);
    put<float>(battery, 17, -1.0f);
    const QList<DeviceField> batteryFields = decodeRecord(6, battery);
    QCOMPARE(fieldNamed(batteryFields, "voltage_v").value, QStringLiteral("12.6"));
    QVERIFY(fieldNamed(batteryFields, "voltage_v").valid);
    QCOMPARE(fieldNamed(batteryFields, "current_a").value, QStringLiteral("—"));
    QVERIFY(!fieldNamed(batteryFields, "current_a").valid);
    QCOMPARE(fieldNamed(batteryFields, "remaining").value, QStringLiteral("—"));
    QVERIFY(!fieldNamed(batteryFields, "remaining").valid);

    // 遥控：link_quality=-1 无效；rssi<0 未定义（02 §2.6）。rssi=0 仍有效。
    QByteArray rc(61, '\0');
    put<qint32>(rc, 44, -2);
    put<qint8>(rc, 55, -1);
    const QList<DeviceField> rcFields = decodeRecord(7, rc);
    QCOMPARE(fieldNamed(rcFields, "rssi").value, QStringLiteral("—"));
    QVERIFY(!fieldNamed(rcFields, "rssi").valid);
    QCOMPARE(fieldNamed(rcFields, "link_quality").value, QStringLiteral("—"));
    QVERIFY(!fieldNamed(rcFields, "link_quality").valid);

    put<qint32>(rc, 44, 0);
    put<qint8>(rc, 55, 80);
    const QList<DeviceField> rcValid = decodeRecord(7, rc);
    QCOMPARE(fieldNamed(rcValid, "rssi").value, QStringLiteral("0"));
    QVERIFY(fieldNamed(rcValid, "rssi").valid);
    QCOMPARE(fieldNamed(rcValid, "link_quality").value, QStringLiteral("80"));
    QVERIFY(fieldNamed(rcValid, "link_quality").valid);

    // 测距：signal_quality=-1 未知；其他负值不声明该哨兵，照常显示。
    QByteArray distance(21, '\0');
    put<qint8>(distance, 17, -1);
    const DeviceField unknown = fieldNamed(decodeRecord(11, distance), "signal_quality");
    QCOMPARE(unknown.value, QStringLiteral("—"));
    QVERIFY(!unknown.valid);
    put<qint8>(distance, 17, -5);
    const DeviceField negative = fieldNamed(decodeRecord(11, distance), "signal_quality");
    QCOMPARE(negative.value, QStringLiteral("-5"));
    QVERIFY(negative.valid);
}

void DeviceRecordDecoderTest::_testU16HexFlags()
{
    // 电池 faults（u16 位图）@29。
    QByteArray battery(39, '\0');
    put<quint16>(battery, 29, 0x0102);
    QCOMPARE(fieldNamed(decodeRecord(6, battery), "faults").value, QStringLiteral("0x0102"));

    // 云台 device_flags（u16 位图）@48。
    QByteArray gimbal(51, '\0');
    put<quint16>(gimbal, 48, 0x00A5);
    const DeviceField flags = fieldNamed(decodeRecord(101, gimbal), "device_flags");
    QCOMPARE(flags.value, QStringLiteral("0x00A5"));
    QVERIFY(flags.valid);
}

void DeviceRecordDecoderTest::_testArrayElementValidity()
{
    // 光流 pixel_flow[2] @11：第二个元素 NaN ⇒ 整行不可用，文本保留第一个元素。
    QByteArray flow(45, '\0');
    put<float>(flow, 11, 0.5f);
    put<float>(flow, 15, std::numeric_limits<float>::quiet_NaN());
    const QList<DeviceField> fields = decodeRecord(12, flow);
    QCOMPARE(fields.at(0).name, QStringLiteral("pixel_flow"));
    QCOMPARE(fields.at(0).value, QStringLiteral("0.5, —"));
    QVERIFY(!fields.at(0).valid);
    QCOMPARE(fields.at(1).name, QStringLiteral("delta_angle"));
    QCOMPARE(fields.at(1).value, QStringLiteral("0, 0, 0"));
    QVERIFY(fields.at(1).valid);
}

void DeviceRecordDecoderTest::_testI32MinAndF64NaN()
{
    // ESC rpm：i32 最小值 = 不可用（02 §2.7）。
    QByteArray esc(24, '\0');
    put<float>(esc, 12, 22.2f);
    put<qint32>(esc, 20, std::numeric_limits<qint32>::min());
    const QList<DeviceField> escFields = decodeRecord(8, esc);
    QCOMPARE(fieldNamed(escFields, "voltage").value, QStringLiteral("22.2"));
    QCOMPARE(fieldNamed(escFields, "rpm").value, QStringLiteral("—"));
    QVERIFY(!fieldNamed(escFields, "rpm").valid);

    // GPS 纬度 NaN ⇒ 不可用；经度仍有效。
    QByteArray gps(85, '\0');
    put<double>(gps, 11, std::numeric_limits<double>::quiet_NaN());
    put<double>(gps, 19, 116.4074);
    const QList<DeviceField> gpsFields = decodeRecord(5, gps);
    QCOMPARE(gpsFields.at(0).value, QStringLiteral("—"));
    QVERIFY(!gpsFields.at(0).valid);
    QCOMPARE(gpsFields.at(1).value, QStringLiteral("116.4074000"));
    QVERIFY(gpsFields.at(1).valid);
}

void DeviceRecordDecoderTest::_testFieldCounts()
{
    struct CountExpect
    {
        int code;
        int fields;
    };

    // 02 §2 各类字段数（001/002 共用 7 项）。
    constexpr CountExpect kCounts[] = {
        {1, 7},   {2, 7},    {3, 5},   {4, 3},   {5, 20},   {6, 13},   {7, 10},  {8, 5},   {9, 1},   {10, 6},
        {11, 7},  {12, 7},   {13, 11}, {14, 4},  {100, 8},  {101, 10}, {102, 4}, {103, 5}, {104, 5}, {105, 3},
        {106, 9}, {107, 12}, {108, 5}, {109, 7}, {110, 10}, {111, 2},  {200, 3}, {201, 4}, {202, 3},
    };

    for (const CountExpect& expect : kCounts) {
        int size = 0;
        QVERIFY(DeviceRecordDecoder::layout(expect.code, &size));
        const QList<DeviceField> fields = decodeRecord(expect.code, QByteArray(size, '\0'));
        QVERIFY2(
            fields.size() == expect.fields,
            qPrintable(
                QStringLiteral("类别 %1 字段数 %2，期望 %3").arg(expect.code).arg(fields.size()).arg(expect.fields)));
    }
}

void DeviceRecordDecoderTest::_testTailFieldOffsets()
{
    // rc：values[18] 的首尾元素钉住 36 B 数组的起止，flags 在最后一字节。
    QByteArray rc(61, '\0');
    put<quint16>(rc, 8, 1000);
    put<quint16>(rc, 42, 2000);  // 8 + 17 * 2
    put<quint8>(rc, 60, 0x03);   // flags
    const QList<DeviceField> rcFields = decodeRecord(7, rc);
    const QStringList rcValues = fieldNamed(rcFields, "values").value.split(QStringLiteral(", "));
    QCOMPARE(rcValues.size(), 18);
    QCOMPARE(rcValues.first(), QStringLiteral("1000"));
    QCOMPARE(rcValues.last(), QStringLiteral("2000"));
    QCOMPARE(rcFields.last().name, QStringLiteral("flags"));
    QCOMPARE(rcFields.last().value, QStringLiteral("0x03"));

    // 光流：最后一个字段 flags @44。
    QByteArray flow(45, '\0');
    put<quint8>(flow, 44, 0x07);
    const QList<DeviceField> flowFields = decodeRecord(12, flow);
    QCOMPARE(flowFields.last().name, QStringLiteral("flags"));
    QCOMPARE(flowFields.last().value, QStringLiteral("0x07"));
    QCOMPARE(flowFields.at(4).name, QStringLiteral("integration_timespan_us"));

    // 视觉：最后两个字段 reset_counter @97、quality @98。
    QByteArray vision(99, '\0');
    put<quint8>(vision, 97, 2);
    put<qint8>(vision, 98, 9);
    const QList<DeviceField> visionFields = decodeRecord(13, vision);
    QCOMPARE(visionFields.at(9).name, QStringLiteral("reset_counter"));
    QCOMPARE(visionFields.at(9).value, QStringLiteral("2"));
    QCOMPARE(visionFields.at(10).name, QStringLiteral("quality"));
    QCOMPARE(visionFields.at(10).value, QStringLiteral("9"));

    // 云台：device_flags @48（u16）、received_from_mavlink @50。
    QByteArray gimbal(51, '\0');
    put<quint16>(gimbal, 48, 0x00A5);
    put<quint8>(gimbal, 50, 1);
    const QList<DeviceField> gimbalFields = decodeRecord(101, gimbal);
    QCOMPARE(gimbalFields.at(8).name, QStringLiteral("device_flags"));
    QCOMPARE(gimbalFields.at(8).value, QStringLiteral("0x00A5"));
    QCOMPARE(gimbalFields.at(9).name, QStringLiteral("received_from_mavlink"));
    QCOMPARE(gimbalFields.at(9).value, QStringLiteral("1"));

    // 载荷：data[48] 从 @12 起，十六进制数组。
    QByteArray payload(60, '\0');
    payload[12] = static_cast<char>(0xAB);
    payload[13] = static_cast<char>(0xCD);
    const DeviceField data = fieldNamed(decodeRecord(103, payload), "data");
    QVERIFY(data.value.startsWith(QStringLiteral("0xABCD")));
    QCOMPARE(data.value.size(), 2 + 48 * 2);

    // 伴飞计算机：board_temp @14（i8）、storage_total_mb @27（u32）。
    QByteArray companion(31, '\0');
    put<qint8>(companion, 14, -20);
    put<quint32>(companion, 27, 64000u);
    const QList<DeviceField> companionFields = decodeRecord(106, companion);
    QCOMPARE(fieldNamed(companionFields, "board_temp").value, QStringLiteral("-20"));
    QCOMPARE(companionFields.at(8).name, QStringLiteral("storage_total_mb"));
    QCOMPARE(companionFields.at(8).value, QStringLiteral("64000"));
}

UT_REGISTER_TEST(DeviceRecordDecoderTest, TestLabel::Unit, TestLabel::Vehicle)
