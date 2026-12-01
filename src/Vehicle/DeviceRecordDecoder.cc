#include "DeviceRecordDecoder.h"

#include <QtCore/QStringList>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace {

enum class Type : quint8
{
    U8,
    I8,
    U16,
    I16,
    U32,
    I32,
    U64,
    F32,
    F64
};

enum : quint8
{
    Unavail255 = 1u << 0,    ///< u8 255 = 不可用（百分比/错误码/未知态）
    ZeroInvalid = 1u << 1,   ///< 0 = 不可用（time_utc_usec）
    Hex = 1u << 2,           ///< 位图/原始字节，按 0x… 显示
    Unavail32Max = 1u << 3,  ///< u32 0xFFFFFFFF = 不可用（last_report_age_ms）
    DegE7 = 1u << 4,         ///< i32 degE7 → 度（7 位小数）
    /// -1 = 无效/未知（02 §2.5 `current_a`/`remaining`、§2.6 `link_quality`、
    /// §2.10 `signal_quality`）。02 §1.9 要求上线值用类型最小值，但 §2 的字段表
    /// 仍写 -1；这里按字段表兜底，**只对声明了本标志的字段生效**（-1 在
    /// landing_gear.state 等字段是合法值）。
    NegOneInvalid = 1u << 5,
    /// 负值 = 未定义（02 §2.6 `rssi`：0..100；<0 未定义）。
    NegativeInvalid = 1u << 6,
};

struct FieldDef
{
    const char* name;
    Type type;
    quint8 count;  ///< 元素个数（数组；1 = 标量）
    const char* unit;
    quint8 flags;
};

struct Layout
{
    bool headerA;  ///< true = A 型公共头 11 B；false = B 型 7 B
    quint16 size;  ///< 含公共头的 record_size
    quint8 ver;    ///< record_format_ver
    const FieldDef* fields;
    int count;
};

constexpr int typeWidth(Type t)
{
    switch (t) {
        case Type::U8:
        case Type::I8:
            return 1;
        case Type::U16:
        case Type::I16:
            return 2;
        case Type::U32:
        case Type::I32:
        case Type::F32:
            return 4;
        case Type::U64:
        case Type::F64:
            return 8;
    }
    return 0;
}

// ---- 29 类字段定义（02 §2；顺序即记录内顺序，偏移由解码器累加）----
// 001/002 共用同一组字段，只有 x/y/z 的单位不同（02 §2.1：rad/s；§2.2：m/s²），
// 因此各有一张表 —— 不要合并后把单位留空。

constexpr FieldDef kGyro[] = {
    {"x", Type::F32, 1, "rad/s", 0},        {"y", Type::F32, 1, "rad/s", 0},
    {"z", Type::F32, 1, "rad/s", 0},        {"temperature", Type::F32, 1, "°C", 0},
    {"error_count", Type::U32, 1, "次", 0}, {"clip_counter", Type::U8, 3, "", 0},
    {"samples", Type::U8, 1, "", 0},
};

constexpr FieldDef kAccel[] = {
    {"x", Type::F32, 1, "m/s²", 0},         {"y", Type::F32, 1, "m/s²", 0},
    {"z", Type::F32, 1, "m/s²", 0},         {"temperature", Type::F32, 1, "°C", 0},
    {"error_count", Type::U32, 1, "次", 0}, {"clip_counter", Type::U8, 3, "", 0},
    {"samples", Type::U8, 1, "", 0},
};

constexpr FieldDef kMag[] = {
    {"x", Type::F32, 1, "Gauss", 0},        {"y", Type::F32, 1, "Gauss", 0},        {"z", Type::F32, 1, "Gauss", 0},
    {"temperature", Type::F32, 1, "°C", 0}, {"error_count", Type::U32, 1, "次", 0},
};

constexpr FieldDef kBaro[] = {
    {"pressure", Type::F32, 1, "Pa", 0},
    {"temperature", Type::F32, 1, "°C", 0},
    {"error_count", Type::U32, 1, "次", 0},
};

constexpr FieldDef kGps[] = {
    {"latitude_deg", Type::F64, 1, "deg", 0},
    {"longitude_deg", Type::F64, 1, "deg", 0},
    {"altitude_msl_m", Type::F32, 1, "m", 0},
    {"fix_type", Type::U8, 1, "", 0},
    {"satellites_used", Type::U8, 1, "颗", 0},
    {"eph", Type::F32, 1, "m", 0},
    {"epv", Type::F32, 1, "m", 0},
    {"vel_n_m_s", Type::F32, 1, "m/s", 0},
    {"vel_e_m_s", Type::F32, 1, "m/s", 0},
    {"vel_d_m_s", Type::F32, 1, "m/s", 0},
    {"heading", Type::F32, 1, "rad", 0},
    {"heading_accuracy", Type::F32, 1, "rad", 0},
    {"s_variance_m_s", Type::F32, 1, "m/s", 0},
    {"c_variance_rad", Type::F32, 1, "rad", 0},
    {"flags", Type::U8, 1, "", Hex},
    {"time_utc_usec", Type::U64, 1, "µs", ZeroInvalid},
    {"jamming_state", Type::U8, 1, "", 0},
    {"spoofing_state", Type::U8, 1, "", 0},
    {"authentication_state", Type::U8, 1, "", 0},
    {"system_error", Type::U32, 1, "", Hex},
};

constexpr FieldDef kBattery[] = {
    {"battery_id", Type::U8, 1, "", 0},
    {"connected", Type::U8, 1, "", 0},
    {"voltage_v", Type::F32, 1, "V", 0},
    {"current_a", Type::F32, 1, "A", NegOneInvalid},
    {"remaining", Type::F32, 1, "", NegOneInvalid},
    {"temperature", Type::F32, 1, "°C", 0},
    {"capacity", Type::U16, 1, "mAh", 0},
    {"cell_count", Type::U8, 1, "节", 0},
    {"warning", Type::U8, 1, "", 0},
    {"faults", Type::U16, 1, "", Hex},
    {"cycle_count", Type::U16, 1, "次", 0},
    {"state_of_health", Type::U16, 1, "%", 0},
    {"max_cell_voltage_delta", Type::F32, 1, "V", 0},
};

constexpr FieldDef kRc[] = {
    {"channel_count", Type::U8, 1, "", 0},
    {"values", Type::U16, 18, "µs", 0},
    {"rssi", Type::I32, 1, "", NegativeInvalid},
    {"rc_lost_frame_count", Type::U16, 1, "帧", 0},
    {"rc_total_frame_count", Type::U16, 1, "帧", 0},
    {"rc_ppm_frame_length", Type::U16, 1, "µs", 0},
    {"input_source", Type::U8, 1, "", 0},
    {"link_quality", Type::I8, 1, "%", NegOneInvalid},
    {"rssi_dbm", Type::F32, 1, "dBm", 0},
    {"flags", Type::U8, 1, "", Hex},
};

constexpr FieldDef kEsc[] = {
    {"actuator_function", Type::U8, 1, "", 0}, {"temperature", Type::F32, 1, "°C", 0},
    {"voltage", Type::F32, 1, "V", 0},         {"current", Type::F32, 1, "A", 0},
    {"rpm", Type::I32, 1, "RPM", 0},
};

constexpr FieldDef kServo[] = {
    {"control", Type::F32, 1, "", 0},
};

constexpr FieldDef kAirspeed[] = {
    {"indicated_airspeed_m_s", Type::F32, 1, "m/s", 0},
    {"true_airspeed_m_s", Type::F32, 1, "m/s", 0},
    {"confidence", Type::F32, 1, "", 0},
    {"differential_pressure_pa", Type::F32, 1, "Pa", 0},
    {"temperature", Type::F32, 1, "°C", 0},
    {"error_count", Type::U32, 1, "次", 0},
};

constexpr FieldDef kDistance[] = {
    {"min_distance_cm", Type::U16, 1, "cm", 0},
    {"max_distance_cm", Type::U16, 1, "cm", 0},
    {"current_distance_cm", Type::U16, 1, "cm", 0},
    {"signal_quality", Type::I8, 1, "%", NegOneInvalid},
    {"type", Type::U8, 1, "", 0},
    {"orientation", Type::U8, 1, "", 0},
    {"mode", Type::U8, 1, "", 0},
};

constexpr FieldDef kOpticalFlow[] = {
    {"pixel_flow", Type::F32, 2, "rad", 0},
    {"delta_angle", Type::F32, 3, "rad", 0},
    {"distance_m", Type::F32, 1, "m", 0},
    {"quality", Type::U8, 1, "", 0},
    {"integration_timespan_us", Type::U32, 1, "µs", 0},
    {"error_count", Type::U32, 1, "次", 0},
    {"flags", Type::U8, 1, "", Hex},
};

constexpr FieldDef kVision[] = {
    {"pose_frame", Type::U8, 1, "", 0},
    {"position", Type::F32, 3, "m", 0},
    {"q", Type::F32, 4, "", 0},
    {"velocity_frame", Type::U8, 1, "", 0},
    {"velocity", Type::F32, 3, "m/s", 0},
    {"angular_velocity", Type::F32, 3, "rad/s", 0},
    {"position_variance", Type::F32, 3, "m²", 0},
    {"orientation_variance", Type::F32, 3, "rad²", 0},
    {"velocity_variance", Type::F32, 3, "(m/s)²", 0},
    {"reset_counter", Type::U8, 1, "次", 0},
    {"quality", Type::I8, 1, "", 0},
};

constexpr FieldDef kParachute[] = {
    {"present", Type::U8, 1, "", 0},
    {"healthy", Type::U8, 1, "", 0},
    {"deployed", Type::U8, 1, "", Unavail255},
    {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kCommLink[] = {
    {"link_type", Type::U8, 1, "", 0},
    {"mode", Type::U8, 1, "", 0},
    {"link_flags", Type::U8, 1, "", Hex},
    {"data_rate", Type::F32, 1, "B/s", 0},
    {"tx_rate_avg", Type::F32, 1, "B/s", 0},
    {"rx_rate_avg", Type::F32, 1, "B/s", 0},
    {"tx_error_rate_avg", Type::F32, 1, "B/s", 0},
    {"rx_message_lost_rate", Type::F32, 1, "", 0},
};

constexpr FieldDef kGimbal[] = {
    {"gimbal_device_id", Type::U8, 1, "", 0},
    {"q", Type::F32, 4, "", 0},
    {"angular_velocity_x", Type::F32, 1, "rad/s", 0},
    {"angular_velocity_y", Type::F32, 1, "rad/s", 0},
    {"angular_velocity_z", Type::F32, 1, "rad/s", 0},
    {"failure_flags", Type::U32, 1, "", Hex},
    {"delta_yaw", Type::F32, 1, "rad", 0},
    {"delta_yaw_velocity", Type::F32, 1, "rad/s", 0},
    {"device_flags", Type::U16, 1, "", Hex},
    {"received_from_mavlink", Type::U8, 1, "", 0},
};

constexpr FieldDef kCamera[] = {
    {"active_sys_id", Type::U8, 1, "", 0},
    {"active_comp_id", Type::U8, 1, "", 0},
    {"state", Type::U8, 1, "", 0},
    {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kPayload[] = {
    {"payload_type", Type::U16, 1, "", 0}, {"state", Type::U8, 1, "", 0},   {"error", Type::U8, 1, "", Unavail255},
    {"data_len", Type::U8, 1, "", 0},      {"data", Type::U8, 48, "", Hex},
};

constexpr FieldDef kStorage[] = {
    {"total_kb", Type::U32, 1, "KB", 0}, {"used_kb", Type::U32, 1, "KB", 0},     {"free_kb", Type::U32, 1, "KB", 0},
    {"state", Type::U8, 1, "", 0},       {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kLandingGear[] = {
    {"state", Type::I8, 1, "", 0},
    {"deployed", Type::U8, 1, "", Unavail255},
    {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kCompanion[] = {
    {"type", Type::U8, 1, "", 0},
    {"uptime_ms", Type::U32, 1, "ms", 0},
    {"cpu_avg", Type::U8, 1, "%", 0},
    {"gpu_avg", Type::U8, 1, "%", 0},
    {"board_temp", Type::I8, 1, "°C", 0},
    {"ram_usage_mb", Type::U32, 1, "MB", 0},
    {"ram_total_mb", Type::U32, 1, "MB", 0},
    {"storage_usage_mb", Type::U32, 1, "MB", 0},
    {"storage_total_mb", Type::U32, 1, "MB", 0},
};

constexpr FieldDef kOdid[] = {
    {"id_or_mac", Type::U8, 20, "", Hex},
    {"operator_latitude", Type::I32, 1, "deg", DegE7},
    {"operator_longitude", Type::I32, 1, "deg", DegE7},
    {"operator_altitude_geo", Type::F32, 1, "m", 0},
    {"area_count", Type::U16, 1, "", 0},
    {"area_radius", Type::U16, 1, "m", 0},
    {"area_ceiling", Type::F32, 1, "m", 0},
    {"area_floor", Type::F32, 1, "m", 0},
    {"category_eu", Type::U8, 1, "", 0},
    {"class_eu", Type::U8, 1, "", 0},
    {"healthy", Type::U8, 1, "", 0},
    {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kAdsb[] = {
    {"present", Type::U8, 1, "", 0},
    {"healthy", Type::U8, 1, "", 0},
    {"last_report_age_ms", Type::U32, 1, "ms", Unavail32Max},
    {"traffic_count", Type::U16, 1, "", 0},
    {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kFuelTank[] = {
    {"fuel_tank_id", Type::U8, 1, "", 0},
    {"fuel_type", Type::U32, 1, "", 0},
    {"percent_remaining", Type::U8, 1, "%", Unavail255},
    {"remaining_fuel", Type::F32, 1, "", 0},
    {"maximum_fuel_capacity", Type::F32, 1, "", 0},
    {"fuel_consumption_rate", Type::F32, 1, "/s", 0},
    {"temperature", Type::F32, 1, "K", 0},
};

constexpr FieldDef kIce[] = {
    {"state", Type::U8, 1, "", 0},
    {"flags", Type::U32, 1, "", Hex},
    {"engine_load_percent", Type::U8, 1, "%", 0},
    {"engine_speed_rpm", Type::U32, 1, "RPM", 0},
    {"coolant_temperature", Type::F32, 1, "K", 0},
    {"oil_pressure", Type::F32, 1, "kPa", 0},
    {"fuel_pressure", Type::F32, 1, "kPa", 0},
    {"fuel_consumption_rate_cm3pm", Type::F32, 1, "cm³/min", 0},
    {"throttle_position_percent", Type::U8, 1, "%", 0},
    {"ecu_index", Type::U8, 1, "", 0},
};

constexpr FieldDef kHygrometer[] = {
    {"temperature", Type::F32, 1, "°C", 0},
    {"humidity", Type::F32, 1, "%", 0},
};

constexpr FieldDef kGripper[] = {
    {"state", Type::U8, 1, "", 0},
    {"error", Type::U8, 1, "", Unavail255},
    {"position_pct", Type::U8, 1, "%", Unavail255},
};

constexpr FieldDef kWinch[] = {
    {"state", Type::U8, 1, "", 0},
    {"length_m", Type::F32, 1, "m", 0},
    {"tension_n", Type::F32, 1, "N", 0},
    {"error", Type::U8, 1, "", Unavail255},
};

constexpr FieldDef kIlluminator[] = {
    {"on", Type::U8, 1, "", 0},
    {"brightness_pct", Type::U8, 1, "%", Unavail255},
    {"error", Type::U8, 1, "", Unavail255},
};

// ‼️ 宏参数不要命名为 `size`：`std::size(arr)` 里的 `size` 也会被替换。
#define ROW(c, h, sz, v, f)                             \
    {                                                   \
        c, Layout                                       \
        {                                               \
            h, sz, v, f, static_cast<int>(std::size(f)) \
        }                                               \
    }

struct Row
{
    int code;
    Layout layout;
};

constexpr Row kRows[] = {
    ROW(1, true, 35, 1, kGyro),
    ROW(2, true, 35, 1, kAccel),
    ROW(3, true, 31, 1, kMag),
    ROW(4, true, 23, 1, kBaro),
    ROW(5, true, 85, 1, kGps),
    ROW(6, false, 39, 1, kBattery),
    ROW(7, false, 61, 1, kRc),
    ROW(8, false, 24, 2, kEsc),
    ROW(9, false, 11, 1, kServo),
    ROW(10, true, 35, 1, kAirspeed),
    ROW(11, true, 21, 1, kDistance),
    ROW(12, true, 45, 1, kOpticalFlow),
    ROW(13, false, 99, 1, kVision),
    ROW(14, false, 11, 1, kParachute),
    ROW(100, false, 30, 2, kCommLink),
    ROW(101, false, 51, 1, kGimbal),
    ROW(102, false, 11, 1, kCamera),
    ROW(103, false, 60, 1, kPayload),
    ROW(104, false, 21, 1, kStorage),
    ROW(105, false, 10, 1, kLandingGear),
    ROW(106, false, 31, 1, kCompanion),
    ROW(107, false, 55, 1, kOdid),
    ROW(108, false, 16, 1, kAdsb),
    ROW(109, false, 29, 1, kFuelTank),
    ROW(110, false, 35, 1, kIce),
    ROW(111, true, 19, 1, kHygrometer),
    ROW(200, false, 10, 1, kGripper),
    ROW(201, false, 17, 1, kWinch),
    ROW(202, false, 10, 1, kIlluminator),
};

#undef ROW

constexpr int fieldBytes(const FieldDef* fields, int count)
{
    int total = 0;
    for (int i = 0; i < count; ++i) {
        total += typeWidth(fields[i].type) * fields[i].count;
    }
    return total;
}

constexpr bool layoutsConsistent()
{
    for (const Row& row : kRows) {
        if (((row.layout.headerA ? 11 : 7) + fieldBytes(row.layout.fields, row.layout.count)) != row.layout.size) {
            return false;
        }
    }
    return true;
}

// `record_size` 是手写常量；与字段表累加宽度不一致时，decode() 会静默截断尾部字段。
// 把它挡在编译期，而不是让界面少显示几行却毫无提示。
static_assert(layoutsConsistent(), "record_size 与字段表宽度不一致");

const Layout* findLayout(int code)
{
    for (const Row& row : kRows) {
        if (row.code == code) {
            return &row.layout;
        }
    }
    return nullptr;
}

quint64 readLE(const uint8_t* p, int width)
{
    quint64 v = 0;
    for (int i = width - 1; i >= 0; --i) {
        v = (v << 8) | p[i];
    }
    return v;
}

QString hexBytes(const uint8_t* p, int count)
{
    QString s = QStringLiteral("0x");
    s.reserve(2 + count * 2);
    for (int i = 0; i < count; ++i) {
        s += QStringLiteral("%1").arg(p[i], 2, 16, QLatin1Char('0')).toUpper();
    }
    return s;
}

QString formatFloat(double v)
{
    if (!std::isfinite(v)) {
        return QStringLiteral("—");
    }
    return QString::number(v, 'g', 6);
}

/// 单个标量/数组元素 → 文本 + 有效性。
struct Scalar
{
    QString text;
    bool valid = true;
};

Scalar readScalar(const uint8_t* p, Type type, quint8 flags)
{
    Scalar s;

    switch (type) {
        case Type::U8: {
            const quint8 v = *p;

            if ((flags & Unavail255) && (v == 255)) {
                s.text = QStringLiteral("—");
                s.valid = false;

            } else if (flags & Hex) {
                // 只把十六进制数字转大写：`0x%1`.toUpper() 会连前缀一起变成 `0X`。
                s.text = QStringLiteral("0x") + QStringLiteral("%1").arg(v, 2, 16, QLatin1Char('0')).toUpper();

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::I8: {
            const qint8 v = static_cast<qint8>(*p);

            if ((v == std::numeric_limits<qint8>::min()) || ((flags & NegOneInvalid) && (v == -1))) {
                s.text = QStringLiteral("—");
                s.valid = false;

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::U16: {
            const quint16 v = static_cast<quint16>(readLE(p, 2));

            if (flags & Hex) {
                s.text = QStringLiteral("0x") + QStringLiteral("%1").arg(v, 4, 16, QLatin1Char('0')).toUpper();

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::I16: {
            const qint16 v = static_cast<qint16>(readLE(p, 2));

            if (v == std::numeric_limits<qint16>::min()) {
                s.text = QStringLiteral("—");
                s.valid = false;

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::U32: {
            const quint32 v = static_cast<quint32>(readLE(p, 4));

            if ((flags & Unavail32Max) && (v == 0xFFFFFFFFu)) {
                s.text = QStringLiteral("从未收到");
                s.valid = false;

            } else if (flags & Hex) {
                s.text = QStringLiteral("0x") + QStringLiteral("%1").arg(v, 8, 16, QLatin1Char('0')).toUpper();

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::I32: {
            const qint32 v = static_cast<qint32>(readLE(p, 4));

            if (v == std::numeric_limits<qint32>::min()) {
                s.text = QStringLiteral("—");
                s.valid = false;

            } else if ((flags & NegativeInvalid) && (v < 0)) {
                s.text = QStringLiteral("—");
                s.valid = false;

            } else if (flags & DegE7) {
                s.text = QString::number(v / 1e7, 'f', 7);

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::U64: {
            const quint64 v = readLE(p, 8);

            if ((flags & ZeroInvalid) && (v == 0)) {
                s.text = QStringLiteral("—");
                s.valid = false;

            } else {
                s.text = QString::number(v);
            }

            break;
        }

        case Type::F32: {
            float v;
            std::memcpy(&v, p, sizeof(v));
            // ‼️ 用数值判有限性，不要拿文本与「—」比较：`QLatin1String("—")` 会把
            // UTF-8 的 3 个字节当成 3 个 Latin-1 字符，与 QString 的单个 U+2014 永不相等。
            s.valid = std::isfinite(v);
            if (s.valid && (flags & NegOneInvalid) && (v == -1.0f)) {
                s.valid = false;
            }
            s.text = s.valid ? formatFloat(v) : QStringLiteral("—");
            break;
        }

        case Type::F64: {
            double v;
            std::memcpy(&v, p, sizeof(v));
            s.valid = std::isfinite(v);
            s.text = s.valid ? QString::number(v, 'f', 7) : QStringLiteral("—");
            break;
        }
    }

    return s;
}

}  // namespace

namespace DeviceRecordDecoder {

bool layout(int code, int* recordSize, int* formatVer)
{
    const Layout* l = findLayout(code);
    if (l == nullptr) {
        return false;
    }
    if (recordSize) {
        *recordSize = l->size;
    }
    if (formatVer) {
        *formatVer = l->ver;
    }
    return true;
}

QList<DeviceField> decode(int code, const uint8_t* record, int recordSize)
{
    QList<DeviceField> out;
    const Layout* l = findLayout(code);
    if ((l == nullptr) || (record == nullptr) || (recordSize != l->size)) {
        return out;
    }

    int offset = l->headerA ? 11 : 7;
    out.reserve(l->count);

    for (int i = 0; i < l->count; ++i) {
        const FieldDef& def = l->fields[i];
        const int width = typeWidth(def.type);
        const int total = width * def.count;

        if ((width <= 0) || (offset + total > recordSize)) {
            break;  // 布局表与 record_size 不一致：宁可少显示，不越界读
        }

        DeviceField field;
        field.name = QString::fromUtf8(def.name);
        field.unit = QString::fromUtf8(def.unit);
        field.valid = true;

        if ((def.count > 1) && (def.flags & Hex)) {
            field.value = hexBytes(record + offset, def.count);

        } else if (def.count > 1) {
            QStringList parts;
            parts.reserve(def.count);
            for (int k = 0; k < def.count; ++k) {
                const Scalar s = readScalar(record + offset + k * width, def.type, def.flags);
                parts.append(s.text);
                field.valid = field.valid && s.valid;
            }
            field.value = parts.join(QStringLiteral(", "));

        } else {
            const Scalar s = readScalar(record + offset, def.type, def.flags);
            field.value = s.text;
            field.valid = s.valid;
        }

        out.append(field);
        offset += total;
    }

    return out;
}

}  // namespace DeviceRecordDecoder
