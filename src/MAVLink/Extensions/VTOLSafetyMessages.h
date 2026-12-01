#pragma once

/// @file VTOLSafetyMessages.h
/// @brief Custom MAVLink messages (msg_id 80000-80012) for VTOL flight safety management.
///
/// These messages are defined in docs/mavlink_extension_protocol.md and are
/// transparent to PX4 (silently dropped). As task frames they are **encrypted**
/// (docs/10_deviceID与payload加密公共规范.md §2.2): QGC encrypts with deviceID=D +
/// odd counter, mavros Router transparently forwards, and mavlink_crypto_node
/// decrypts on the companion computer.
///
/// 字段按 MAVLink 规范「类型大小降序」排序（pymavlink 强制），与接收端
/// `mavlink_custom_receiver`（pymavlink 解析 vtol_safety.xml）的 wire 布局一致。
/// CRC_EXTRA 由 pymavlink `message_checksum` 算法计算（已对 HEARTBEAT=50 校验）。

#include <mavlink_types.h>
#include <mavlink_helpers.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Message ID Constants
// ============================================================================

#define MAVLINK_MSG_ID_WEATHER_FORECAST  80000
#define MAVLINK_MSG_ID_ALTERNATE_LANDING 80001
#define MAVLINK_MSG_ID_SENSOR_CTRL       80002
#define MAVLINK_MSG_ID_VIDEO_CTRL        80003

// ============================================================================
// 80000: WEATHER_FORECAST
// ============================================================================

MAVPACKED(
typedef struct __mavlink_weather_forecast_t {
    int32_t  latitude;          ///< WGS84 latitude (degE7, x 10^7)
    int32_t  longitude;         ///< WGS84 longitude (degE7, x 10^7)
    int32_t  altitude;          ///< MSL altitude (mm)
    uint32_t valid_from;        ///< Forecast valid start (UTC seconds)
    uint32_t valid_to;          ///< Forecast valid end (UTC seconds)
    uint16_t wind_speed;        ///< Wind speed (cm/s)
    uint16_t wind_direction;    ///< Wind direction (cdeg, 0 = north)
    int16_t  temperature;       ///< Temperature (cdegC, x 100)
    uint16_t rainfall;          ///< Rainfall intensity (mm/h x 10)
    uint16_t visibility;        ///< Visibility (m, 0 = unlimited)
    uint8_t  weather_type;      ///< Weather type (VTOL_WEATHER_TYPE enum)
    uint8_t  severity;          ///< Severity level (VTOL_WEATHER_SEVERITY enum)
    uint8_t  confidence;        ///< Confidence percentage (0-100)
    char     description[21];   ///< Text description (not null-terminated)
}) mavlink_weather_forecast_t;

#define MAVLINK_MSG_ID_WEATHER_FORECAST_LEN     54U
#define MAVLINK_MSG_ID_WEATHER_FORECAST_MIN_LEN  54U
#define MAVLINK_MSG_ID_80000_LEN                 54U
#define MAVLINK_MSG_ID_80000_MIN_LEN             54U

#define MAVLINK_MSG_ID_WEATHER_FORECAST_CRC 152
#define MAVLINK_MSG_ID_80000_CRC            152

#define MAVLINK_MSG_WEATHER_FORECAST_FIELD_DESCRIPTION_LEN 21

#if MAVLINK_COMMAND_24BIT
#define MAVLINK_MESSAGE_INFO_WEATHER_FORECAST { \
    80000, \
    "WEATHER_FORECAST", \
    14, \
    {  { "latitude", NULL, MAVLINK_TYPE_INT32_T, 0, 0, offsetof(mavlink_weather_forecast_t, latitude) }, \
       { "longitude", NULL, MAVLINK_TYPE_INT32_T, 0, 4, offsetof(mavlink_weather_forecast_t, longitude) }, \
       { "altitude", NULL, MAVLINK_TYPE_INT32_T, 0, 8, offsetof(mavlink_weather_forecast_t, altitude) }, \
       { "valid_from", NULL, MAVLINK_TYPE_UINT32_T, 0, 12, offsetof(mavlink_weather_forecast_t, valid_from) }, \
       { "valid_to", NULL, MAVLINK_TYPE_UINT32_T, 0, 16, offsetof(mavlink_weather_forecast_t, valid_to) }, \
       { "wind_speed", NULL, MAVLINK_TYPE_UINT16_T, 0, 20, offsetof(mavlink_weather_forecast_t, wind_speed) }, \
       { "wind_direction", NULL, MAVLINK_TYPE_UINT16_T, 0, 22, offsetof(mavlink_weather_forecast_t, wind_direction) }, \
       { "temperature", NULL, MAVLINK_TYPE_INT16_T, 0, 24, offsetof(mavlink_weather_forecast_t, temperature) }, \
       { "rainfall", NULL, MAVLINK_TYPE_UINT16_T, 0, 26, offsetof(mavlink_weather_forecast_t, rainfall) }, \
       { "visibility", NULL, MAVLINK_TYPE_UINT16_T, 0, 28, offsetof(mavlink_weather_forecast_t, visibility) }, \
       { "weather_type", NULL, MAVLINK_TYPE_UINT8_T, 0, 30, offsetof(mavlink_weather_forecast_t, weather_type) }, \
       { "severity", NULL, MAVLINK_TYPE_UINT8_T, 0, 31, offsetof(mavlink_weather_forecast_t, severity) }, \
       { "confidence", NULL, MAVLINK_TYPE_UINT8_T, 0, 32, offsetof(mavlink_weather_forecast_t, confidence) }, \
       { "description", NULL, MAVLINK_TYPE_CHAR, 21, 33, offsetof(mavlink_weather_forecast_t, description) }, \
    } \
}
#else
#define MAVLINK_MESSAGE_INFO_WEATHER_FORECAST { \
    "WEATHER_FORECAST", \
    14, \
    {  { "latitude", NULL, MAVLINK_TYPE_INT32_T, 0, 0, offsetof(mavlink_weather_forecast_t, latitude) }, \
       { "longitude", NULL, MAVLINK_TYPE_INT32_T, 0, 4, offsetof(mavlink_weather_forecast_t, longitude) }, \
       { "altitude", NULL, MAVLINK_TYPE_INT32_T, 0, 8, offsetof(mavlink_weather_forecast_t, altitude) }, \
       { "valid_from", NULL, MAVLINK_TYPE_UINT32_T, 0, 12, offsetof(mavlink_weather_forecast_t, valid_from) }, \
       { "valid_to", NULL, MAVLINK_TYPE_UINT32_T, 0, 16, offsetof(mavlink_weather_forecast_t, valid_to) }, \
       { "wind_speed", NULL, MAVLINK_TYPE_UINT16_T, 0, 20, offsetof(mavlink_weather_forecast_t, wind_speed) }, \
       { "wind_direction", NULL, MAVLINK_TYPE_UINT16_T, 0, 22, offsetof(mavlink_weather_forecast_t, wind_direction) }, \
       { "temperature", NULL, MAVLINK_TYPE_INT16_T, 0, 24, offsetof(mavlink_weather_forecast_t, temperature) }, \
       { "rainfall", NULL, MAVLINK_TYPE_UINT16_T, 0, 26, offsetof(mavlink_weather_forecast_t, rainfall) }, \
       { "visibility", NULL, MAVLINK_TYPE_UINT16_T, 0, 28, offsetof(mavlink_weather_forecast_t, visibility) }, \
       { "weather_type", NULL, MAVLINK_TYPE_UINT8_T, 0, 30, offsetof(mavlink_weather_forecast_t, weather_type) }, \
       { "severity", NULL, MAVLINK_TYPE_UINT8_T, 0, 31, offsetof(mavlink_weather_forecast_t, severity) }, \
       { "confidence", NULL, MAVLINK_TYPE_UINT8_T, 0, 32, offsetof(mavlink_weather_forecast_t, confidence) }, \
       { "description", NULL, MAVLINK_TYPE_CHAR, 21, 33, offsetof(mavlink_weather_forecast_t, description) }, \
    } \
}
#endif

static inline uint16_t mavlink_msg_weather_forecast_pack_chan(
    uint8_t chan, uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    int32_t latitude, int32_t longitude, int32_t altitude,
    uint32_t valid_from, uint32_t valid_to,
    uint8_t weather_type, uint8_t severity, uint8_t confidence,
    uint16_t wind_speed, uint16_t wind_direction,
    int16_t temperature, uint16_t rainfall, uint16_t visibility,
    const char *description)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    char buf[MAVLINK_MSG_ID_WEATHER_FORECAST_LEN];
    _mav_put_int32_t(buf, 0, latitude);
    _mav_put_int32_t(buf, 4, longitude);
    _mav_put_int32_t(buf, 8, altitude);
    _mav_put_uint32_t(buf, 12, valid_from);
    _mav_put_uint32_t(buf, 16, valid_to);
    _mav_put_uint16_t(buf, 20, wind_speed);
    _mav_put_uint16_t(buf, 22, wind_direction);
    _mav_put_int16_t(buf, 24, temperature);
    _mav_put_uint16_t(buf, 26, rainfall);
    _mav_put_uint16_t(buf, 28, visibility);
    _mav_put_uint8_t(buf, 30, weather_type);
    _mav_put_uint8_t(buf, 31, severity);
    _mav_put_uint8_t(buf, 32, confidence);
    _mav_put_char_array(buf, 33, description, 21);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), buf, MAVLINK_MSG_ID_WEATHER_FORECAST_LEN);
#else
    mavlink_weather_forecast_t packet;
    memset(&packet, 0, sizeof(packet));
    packet.latitude = latitude;
    packet.longitude = longitude;
    packet.altitude = altitude;
    packet.valid_from = valid_from;
    packet.valid_to = valid_to;
    packet.weather_type = weather_type;
    packet.severity = severity;
    packet.confidence = confidence;
    packet.wind_speed = wind_speed;
    packet.wind_direction = wind_direction;
    packet.temperature = temperature;
    packet.rainfall = rainfall;
    packet.visibility = visibility;
    mav_array_memcpy(packet.description, description, sizeof(char) * 21);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), &packet, MAVLINK_MSG_ID_WEATHER_FORECAST_LEN);
#endif

    msg->msgid = MAVLINK_MSG_ID_WEATHER_FORECAST;
    return mavlink_finalize_message_chan(msg, system_id, component_id, chan,
                                         MAVLINK_MSG_ID_WEATHER_FORECAST_MIN_LEN,
                                         MAVLINK_MSG_ID_WEATHER_FORECAST_LEN,
                                         MAVLINK_MSG_ID_WEATHER_FORECAST_CRC);
}

/// 兼容入口：沿用 MAVLINK_COMM_0。真实上行发送必须走 `_pack_chan(link->mavlinkChannel(), …)`——
/// 帧头 seq 取的是打包信道自己的计数器，用错信道会让接收端（PX4 解密后所有上行帧同属一个
/// sysid/compid）把两个计数器的交错当成回退缺口（61129.0 mavlink_devices §2.14）。
static inline uint16_t mavlink_msg_weather_forecast_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    int32_t latitude, int32_t longitude, int32_t altitude,
    uint32_t valid_from, uint32_t valid_to,
    uint8_t weather_type, uint8_t severity, uint8_t confidence,
    uint16_t wind_speed, uint16_t wind_direction,
    int16_t temperature, uint16_t rainfall, uint16_t visibility,
    const char *description)
{
    return mavlink_msg_weather_forecast_pack_chan(MAVLINK_COMM_0, system_id, component_id, msg,
        latitude, longitude, altitude, valid_from, valid_to,
        weather_type, severity, confidence,
        wind_speed, wind_direction, temperature, rainfall, visibility, description);
}

static inline uint16_t mavlink_msg_weather_forecast_encode(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const mavlink_weather_forecast_t* weather_forecast)
{
    return mavlink_msg_weather_forecast_pack(system_id, component_id, msg,
        weather_forecast->latitude, weather_forecast->longitude,
        weather_forecast->altitude, weather_forecast->valid_from,
        weather_forecast->valid_to, weather_forecast->weather_type,
        weather_forecast->severity, weather_forecast->confidence,
        weather_forecast->wind_speed, weather_forecast->wind_direction,
        weather_forecast->temperature, weather_forecast->rainfall,
        weather_forecast->visibility, weather_forecast->description);
}


static inline void mavlink_msg_weather_forecast_decode(
    const mavlink_message_t* msg, mavlink_weather_forecast_t* weather_forecast)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    weather_forecast->latitude = mavlink_msg_weather_forecast_get_latitude(msg);
    weather_forecast->longitude = mavlink_msg_weather_forecast_get_longitude(msg);
    weather_forecast->altitude = mavlink_msg_weather_forecast_get_altitude(msg);
    weather_forecast->valid_from = mavlink_msg_weather_forecast_get_valid_from(msg);
    weather_forecast->valid_to = mavlink_msg_weather_forecast_get_valid_to(msg);
    weather_forecast->weather_type = mavlink_msg_weather_forecast_get_weather_type(msg);
    weather_forecast->severity = mavlink_msg_weather_forecast_get_severity(msg);
    weather_forecast->confidence = mavlink_msg_weather_forecast_get_confidence(msg);
    weather_forecast->wind_speed = mavlink_msg_weather_forecast_get_wind_speed(msg);
    weather_forecast->wind_direction = mavlink_msg_weather_forecast_get_wind_direction(msg);
    weather_forecast->temperature = mavlink_msg_weather_forecast_get_temperature(msg);
    weather_forecast->rainfall = mavlink_msg_weather_forecast_get_rainfall(msg);
    weather_forecast->visibility = mavlink_msg_weather_forecast_get_visibility(msg);
    mavlink_msg_weather_forecast_get_description(msg, weather_forecast->description);
#else
    memcpy(weather_forecast, _MAV_PAYLOAD(msg), MAVLINK_MSG_ID_WEATHER_FORECAST_LEN);
#endif
}

/// @brief Get field latitude from weather_forecast message
static inline int32_t mavlink_msg_weather_forecast_get_latitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 0); }

/// @brief Get field longitude from weather_forecast message
static inline int32_t mavlink_msg_weather_forecast_get_longitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 4); }

/// @brief Get field altitude from weather_forecast message
static inline int32_t mavlink_msg_weather_forecast_get_altitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 8); }

/// @brief Get field valid_from from weather_forecast message
static inline uint32_t mavlink_msg_weather_forecast_get_valid_from(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint32_t(msg, 12); }

/// @brief Get field valid_to from weather_forecast message
static inline uint32_t mavlink_msg_weather_forecast_get_valid_to(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint32_t(msg, 16); }

/// @brief Get field wind_speed from weather_forecast message
static inline uint16_t mavlink_msg_weather_forecast_get_wind_speed(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 20); }

/// @brief Get field wind_direction from weather_forecast message
static inline uint16_t mavlink_msg_weather_forecast_get_wind_direction(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 22); }

/// @brief Get field temperature from weather_forecast message
static inline int16_t mavlink_msg_weather_forecast_get_temperature(const mavlink_message_t* msg)
    { return _MAV_RETURN_int16_t(msg, 24); }

/// @brief Get field rainfall from weather_forecast message
static inline uint16_t mavlink_msg_weather_forecast_get_rainfall(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 26); }

/// @brief Get field visibility from weather_forecast message
static inline uint16_t mavlink_msg_weather_forecast_get_visibility(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 28); }

/// @brief Get field weather_type from weather_forecast message
static inline uint8_t mavlink_msg_weather_forecast_get_weather_type(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 30); }

/// @brief Get field severity from weather_forecast message
static inline uint8_t mavlink_msg_weather_forecast_get_severity(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 31); }

/// @brief Get field confidence from weather_forecast message
static inline uint8_t mavlink_msg_weather_forecast_get_confidence(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 32); }

/// @brief Get field description from weather_forecast message
static inline uint16_t mavlink_msg_weather_forecast_get_description(const mavlink_message_t* msg, char *description)
    { return _MAV_RETURN_char_array(msg, description, 21, 33); }

// ============================================================================
// 80001: ALTERNATE_LANDING
// ============================================================================

MAVPACKED(
typedef struct __mavlink_alternate_landing_t {
    int32_t  latitude;                ///< WGS84 latitude (degE7, x 10^7)
    int32_t  longitude;               ///< WGS84 longitude (degE7, x 10^7)
    int32_t  altitude;                ///< MSL altitude (mm)
    uint32_t distance_from_current;   ///< Straight-line distance from current position (m)
    uint16_t runway_length;           ///< Runway length (m, 0 if N/A)
    uint16_t runway_heading;          ///< Runway direction (cdeg, 0 if N/A)
    char     site_id[16];             ///< Unique site identifier (not null-terminated)
    uint8_t  site_type;               ///< Landing site type (VTOL_ALT_TYPE enum)
    uint8_t  priority;                ///< Priority (1 = highest)
    uint8_t  surface_condition;       ///< Surface condition (0=unknown, 1=dry, 2=wet, 3=snow, 4=ice)
    char     description[31];         ///< Text description (not null-terminated)
}) mavlink_alternate_landing_t;

#define MAVLINK_MSG_ID_ALTERNATE_LANDING_LEN     70U
#define MAVLINK_MSG_ID_ALTERNATE_LANDING_MIN_LEN  70U
#define MAVLINK_MSG_ID_80001_LEN                  70U
#define MAVLINK_MSG_ID_80001_MIN_LEN              70U

#define MAVLINK_MSG_ID_ALTERNATE_LANDING_CRC 84
#define MAVLINK_MSG_ID_80001_CRC            84

#define MAVLINK_MSG_ALTERNATE_LANDING_FIELD_SITE_ID_LEN 16
#define MAVLINK_MSG_ALTERNATE_LANDING_FIELD_DESCRIPTION_LEN 31

#if MAVLINK_COMMAND_24BIT
#define MAVLINK_MESSAGE_INFO_ALTERNATE_LANDING { \
    80001, \
    "ALTERNATE_LANDING", \
    11, \
    {  { "latitude", NULL, MAVLINK_TYPE_INT32_T, 0, 0, offsetof(mavlink_alternate_landing_t, latitude) }, \
       { "longitude", NULL, MAVLINK_TYPE_INT32_T, 0, 4, offsetof(mavlink_alternate_landing_t, longitude) }, \
       { "altitude", NULL, MAVLINK_TYPE_INT32_T, 0, 8, offsetof(mavlink_alternate_landing_t, altitude) }, \
       { "distance_from_current", NULL, MAVLINK_TYPE_UINT32_T, 0, 12, offsetof(mavlink_alternate_landing_t, distance_from_current) }, \
       { "runway_length", NULL, MAVLINK_TYPE_UINT16_T, 0, 16, offsetof(mavlink_alternate_landing_t, runway_length) }, \
       { "runway_heading", NULL, MAVLINK_TYPE_UINT16_T, 0, 18, offsetof(mavlink_alternate_landing_t, runway_heading) }, \
       { "site_id", NULL, MAVLINK_TYPE_CHAR, 16, 20, offsetof(mavlink_alternate_landing_t, site_id) }, \
       { "site_type", NULL, MAVLINK_TYPE_UINT8_T, 0, 36, offsetof(mavlink_alternate_landing_t, site_type) }, \
       { "priority", NULL, MAVLINK_TYPE_UINT8_T, 0, 37, offsetof(mavlink_alternate_landing_t, priority) }, \
       { "surface_condition", NULL, MAVLINK_TYPE_UINT8_T, 0, 38, offsetof(mavlink_alternate_landing_t, surface_condition) }, \
       { "description", NULL, MAVLINK_TYPE_CHAR, 31, 39, offsetof(mavlink_alternate_landing_t, description) }, \
    } \
}
#else
#define MAVLINK_MESSAGE_INFO_ALTERNATE_LANDING { \
    "ALTERNATE_LANDING", \
    11, \
    {  { "latitude", NULL, MAVLINK_TYPE_INT32_T, 0, 0, offsetof(mavlink_alternate_landing_t, latitude) }, \
       { "longitude", NULL, MAVLINK_TYPE_INT32_T, 0, 4, offsetof(mavlink_alternate_landing_t, longitude) }, \
       { "altitude", NULL, MAVLINK_TYPE_INT32_T, 0, 8, offsetof(mavlink_alternate_landing_t, altitude) }, \
       { "distance_from_current", NULL, MAVLINK_TYPE_UINT32_T, 0, 12, offsetof(mavlink_alternate_landing_t, distance_from_current) }, \
       { "runway_length", NULL, MAVLINK_TYPE_UINT16_T, 0, 16, offsetof(mavlink_alternate_landing_t, runway_length) }, \
       { "runway_heading", NULL, MAVLINK_TYPE_UINT16_T, 0, 18, offsetof(mavlink_alternate_landing_t, runway_heading) }, \
       { "site_id", NULL, MAVLINK_TYPE_CHAR, 16, 20, offsetof(mavlink_alternate_landing_t, site_id) }, \
       { "site_type", NULL, MAVLINK_TYPE_UINT8_T, 0, 36, offsetof(mavlink_alternate_landing_t, site_type) }, \
       { "priority", NULL, MAVLINK_TYPE_UINT8_T, 0, 37, offsetof(mavlink_alternate_landing_t, priority) }, \
       { "surface_condition", NULL, MAVLINK_TYPE_UINT8_T, 0, 38, offsetof(mavlink_alternate_landing_t, surface_condition) }, \
       { "description", NULL, MAVLINK_TYPE_CHAR, 31, 39, offsetof(mavlink_alternate_landing_t, description) }, \
    } \
}
#endif

static inline uint16_t mavlink_msg_alternate_landing_pack_chan(
    uint8_t chan, uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const char *site_id, int32_t latitude, int32_t longitude, int32_t altitude,
    uint8_t site_type, uint8_t priority,
    uint16_t runway_length, uint16_t runway_heading,
    uint8_t surface_condition, uint32_t distance_from_current,
    const char *description)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    char buf[MAVLINK_MSG_ID_ALTERNATE_LANDING_LEN];
    _mav_put_int32_t(buf, 0, latitude);
    _mav_put_int32_t(buf, 4, longitude);
    _mav_put_int32_t(buf, 8, altitude);
    _mav_put_uint32_t(buf, 12, distance_from_current);
    _mav_put_uint16_t(buf, 16, runway_length);
    _mav_put_uint16_t(buf, 18, runway_heading);
    _mav_put_char_array(buf, 20, site_id, 16);
    _mav_put_uint8_t(buf, 36, site_type);
    _mav_put_uint8_t(buf, 37, priority);
    _mav_put_uint8_t(buf, 38, surface_condition);
    _mav_put_char_array(buf, 39, description, 31);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), buf, MAVLINK_MSG_ID_ALTERNATE_LANDING_LEN);
#else
    mavlink_alternate_landing_t packet;
    memset(&packet, 0, sizeof(packet));
    mav_array_memcpy(packet.site_id, site_id, sizeof(char) * 16);
    packet.latitude = latitude;
    packet.longitude = longitude;
    packet.altitude = altitude;
    packet.site_type = site_type;
    packet.priority = priority;
    packet.runway_length = runway_length;
    packet.runway_heading = runway_heading;
    packet.surface_condition = surface_condition;
    packet.distance_from_current = distance_from_current;
    mav_array_memcpy(packet.description, description, sizeof(char) * 31);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), &packet, MAVLINK_MSG_ID_ALTERNATE_LANDING_LEN);
#endif

    msg->msgid = MAVLINK_MSG_ID_ALTERNATE_LANDING;
    return mavlink_finalize_message_chan(msg, system_id, component_id, chan,
                                         MAVLINK_MSG_ID_ALTERNATE_LANDING_MIN_LEN,
                                         MAVLINK_MSG_ID_ALTERNATE_LANDING_LEN,
                                         MAVLINK_MSG_ID_ALTERNATE_LANDING_CRC);
}

static inline uint16_t mavlink_msg_alternate_landing_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const char *site_id, int32_t latitude, int32_t longitude, int32_t altitude,
    uint8_t site_type, uint8_t priority,
    uint16_t runway_length, uint16_t runway_heading,
    uint8_t surface_condition, uint32_t distance_from_current,
    const char *description)
{
    return mavlink_msg_alternate_landing_pack_chan(MAVLINK_COMM_0, system_id, component_id, msg,
        site_id, latitude, longitude, altitude, site_type, priority,
        runway_length, runway_heading, surface_condition, distance_from_current, description);
}

static inline uint16_t mavlink_msg_alternate_landing_encode(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const mavlink_alternate_landing_t* alternate_landing)
{
    return mavlink_msg_alternate_landing_pack(system_id, component_id, msg,
        alternate_landing->site_id, alternate_landing->latitude,
        alternate_landing->longitude, alternate_landing->altitude,
        alternate_landing->site_type, alternate_landing->priority,
        alternate_landing->runway_length, alternate_landing->runway_heading,
        alternate_landing->surface_condition, alternate_landing->distance_from_current,
        alternate_landing->description);
}


static inline void mavlink_msg_alternate_landing_decode(
    const mavlink_message_t* msg, mavlink_alternate_landing_t* alternate_landing)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    mavlink_msg_alternate_landing_get_site_id(msg, alternate_landing->site_id);
    alternate_landing->latitude = mavlink_msg_alternate_landing_get_latitude(msg);
    alternate_landing->longitude = mavlink_msg_alternate_landing_get_longitude(msg);
    alternate_landing->altitude = mavlink_msg_alternate_landing_get_altitude(msg);
    alternate_landing->site_type = mavlink_msg_alternate_landing_get_site_type(msg);
    alternate_landing->priority = mavlink_msg_alternate_landing_get_priority(msg);
    alternate_landing->runway_length = mavlink_msg_alternate_landing_get_runway_length(msg);
    alternate_landing->runway_heading = mavlink_msg_alternate_landing_get_runway_heading(msg);
    alternate_landing->surface_condition = mavlink_msg_alternate_landing_get_surface_condition(msg);
    alternate_landing->distance_from_current = mavlink_msg_alternate_landing_get_distance_from_current(msg);
    mavlink_msg_alternate_landing_get_description(msg, alternate_landing->description);
#else
    memcpy(alternate_landing, _MAV_PAYLOAD(msg), MAVLINK_MSG_ID_ALTERNATE_LANDING_LEN);
#endif
}

static inline uint16_t mavlink_msg_alternate_landing_get_site_id(const mavlink_message_t* msg, char *site_id)
    { return _MAV_RETURN_char_array(msg, site_id, 16, 20); }

static inline int32_t mavlink_msg_alternate_landing_get_latitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 0); }

static inline int32_t mavlink_msg_alternate_landing_get_longitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 4); }

static inline int32_t mavlink_msg_alternate_landing_get_altitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 8); }

static inline uint8_t mavlink_msg_alternate_landing_get_site_type(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 36); }

static inline uint8_t mavlink_msg_alternate_landing_get_priority(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 37); }

static inline uint16_t mavlink_msg_alternate_landing_get_runway_length(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 16); }

static inline uint16_t mavlink_msg_alternate_landing_get_runway_heading(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 18); }

static inline uint8_t mavlink_msg_alternate_landing_get_surface_condition(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 38); }

static inline uint32_t mavlink_msg_alternate_landing_get_distance_from_current(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint32_t(msg, 12); }

static inline uint16_t mavlink_msg_alternate_landing_get_description(const mavlink_message_t* msg, char *description)
    { return _MAV_RETURN_char_array(msg, description, 31, 39); }

// ============================================================================
// 80002: SENSOR_CTRL
// ============================================================================

MAVPACKED(
typedef struct __mavlink_sensor_ctrl_t {
    uint8_t target_system;      ///< Target system ID
    uint8_t target_component;   ///< Target component ID
    uint8_t sensor_id;          ///< Sensor ID (VTOL_SENSOR_ID enum)
    uint8_t command;            ///< Command (VTOL_SENSOR_CMD enum: 0=DISABLE, 1=ENABLE)
    uint8_t reserved[4];        ///< Reserved (set to 0)
}) mavlink_sensor_ctrl_t;

#define MAVLINK_MSG_ID_SENSOR_CTRL_LEN     8U
#define MAVLINK_MSG_ID_SENSOR_CTRL_MIN_LEN  8U
#define MAVLINK_MSG_ID_80002_LEN            8U
#define MAVLINK_MSG_ID_80002_MIN_LEN        8U

#define MAVLINK_MSG_ID_SENSOR_CTRL_CRC 78
#define MAVLINK_MSG_ID_80002_CRC       78

#define MAVLINK_MSG_SENSOR_CTRL_FIELD_RESERVED_LEN 4

#if MAVLINK_COMMAND_24BIT
#define MAVLINK_MESSAGE_INFO_SENSOR_CTRL { \
    80002, \
    "SENSOR_CTRL", \
    5, \
    {  { "target_system", NULL, MAVLINK_TYPE_UINT8_T, 0, 0, offsetof(mavlink_sensor_ctrl_t, target_system) }, \
       { "target_component", NULL, MAVLINK_TYPE_UINT8_T, 0, 1, offsetof(mavlink_sensor_ctrl_t, target_component) }, \
       { "sensor_id", NULL, MAVLINK_TYPE_UINT8_T, 0, 2, offsetof(mavlink_sensor_ctrl_t, sensor_id) }, \
       { "command", NULL, MAVLINK_TYPE_UINT8_T, 0, 3, offsetof(mavlink_sensor_ctrl_t, command) }, \
       { "reserved", NULL, MAVLINK_TYPE_UINT8_T, 4, 4, offsetof(mavlink_sensor_ctrl_t, reserved) }, \
    } \
}
#else
#define MAVLINK_MESSAGE_INFO_SENSOR_CTRL { \
    "SENSOR_CTRL", \
    5, \
    {  { "target_system", NULL, MAVLINK_TYPE_UINT8_T, 0, 0, offsetof(mavlink_sensor_ctrl_t, target_system) }, \
       { "target_component", NULL, MAVLINK_TYPE_UINT8_T, 0, 1, offsetof(mavlink_sensor_ctrl_t, target_component) }, \
       { "sensor_id", NULL, MAVLINK_TYPE_UINT8_T, 0, 2, offsetof(mavlink_sensor_ctrl_t, sensor_id) }, \
       { "command", NULL, MAVLINK_TYPE_UINT8_T, 0, 3, offsetof(mavlink_sensor_ctrl_t, command) }, \
       { "reserved", NULL, MAVLINK_TYPE_UINT8_T, 4, 4, offsetof(mavlink_sensor_ctrl_t, reserved) }, \
    } \
}
#endif

static inline uint16_t mavlink_msg_sensor_ctrl_pack_chan(
    uint8_t chan, uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    uint8_t target_system, uint8_t target_component,
    uint8_t sensor_id, uint8_t command)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    char buf[MAVLINK_MSG_ID_SENSOR_CTRL_LEN];
    _mav_put_uint8_t(buf, 0, target_system);
    _mav_put_uint8_t(buf, 1, target_component);
    _mav_put_uint8_t(buf, 2, sensor_id);
    _mav_put_uint8_t(buf, 3, command);
    memset(&buf[4], 0, 4);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), buf, MAVLINK_MSG_ID_SENSOR_CTRL_LEN);
#else
    mavlink_sensor_ctrl_t packet;
    memset(&packet, 0, sizeof(packet));
    packet.target_system = target_system;
    packet.target_component = target_component;
    packet.sensor_id = sensor_id;
    packet.command = command;
    memset(packet.reserved, 0, sizeof(packet.reserved));
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), &packet, MAVLINK_MSG_ID_SENSOR_CTRL_LEN);
#endif

    msg->msgid = MAVLINK_MSG_ID_SENSOR_CTRL;
    return mavlink_finalize_message_chan(msg, system_id, component_id, chan,
                                         MAVLINK_MSG_ID_SENSOR_CTRL_MIN_LEN,
                                         MAVLINK_MSG_ID_SENSOR_CTRL_LEN,
                                         MAVLINK_MSG_ID_SENSOR_CTRL_CRC);
}

static inline uint16_t mavlink_msg_sensor_ctrl_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    uint8_t target_system, uint8_t target_component,
    uint8_t sensor_id, uint8_t command)
{
    return mavlink_msg_sensor_ctrl_pack_chan(MAVLINK_COMM_0, system_id, component_id, msg,
        target_system, target_component, sensor_id, command);
}

static inline uint16_t mavlink_msg_sensor_ctrl_encode(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const mavlink_sensor_ctrl_t* sensor_ctrl)
{
    return mavlink_msg_sensor_ctrl_pack(system_id, component_id, msg,
        sensor_ctrl->target_system, sensor_ctrl->target_component,
        sensor_ctrl->sensor_id, sensor_ctrl->command);
}


static inline void mavlink_msg_sensor_ctrl_decode(
    const mavlink_message_t* msg, mavlink_sensor_ctrl_t* sensor_ctrl)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    sensor_ctrl->target_system = mavlink_msg_sensor_ctrl_get_target_system(msg);
    sensor_ctrl->target_component = mavlink_msg_sensor_ctrl_get_target_component(msg);
    sensor_ctrl->sensor_id = mavlink_msg_sensor_ctrl_get_sensor_id(msg);
    sensor_ctrl->command = mavlink_msg_sensor_ctrl_get_command(msg);
#else
    memcpy(sensor_ctrl, _MAV_PAYLOAD(msg), MAVLINK_MSG_ID_SENSOR_CTRL_LEN);
#endif
}

static inline uint8_t mavlink_msg_sensor_ctrl_get_target_system(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 0); }

static inline uint8_t mavlink_msg_sensor_ctrl_get_target_component(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 1); }

static inline uint8_t mavlink_msg_sensor_ctrl_get_sensor_id(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 2); }

static inline uint8_t mavlink_msg_sensor_ctrl_get_command(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 3); }

// ============================================================================
// 80003: VIDEO_CTRL
// ============================================================================

MAVPACKED(
typedef struct __mavlink_video_ctrl_t {
    uint16_t resolution_w;      ///< Horizontal pixels (0 = no change)
    uint16_t resolution_h;      ///< Vertical pixels (0 = no change)
    uint16_t bitrate_kbps;      ///< Bitrate in kbps (0 = no change)
    uint8_t  target_system;     ///< Target system ID
    uint8_t  target_component;  ///< Target component ID
    uint8_t  camera_id;         ///< Camera ID (VTOL_CAMERA_ID enum)
    uint8_t  command;           ///< Video command (VTOL_VIDEO_CMD enum)
    uint8_t  framerate;         ///< Frame rate in Hz (0 = no change)
    char     codec[8];          ///< Codec format ("h264", "h265", "mjpeg"; empty = no change)
    uint8_t  reserved[6];       ///< Reserved (set to 0)
}) mavlink_video_ctrl_t;

#define MAVLINK_MSG_ID_VIDEO_CTRL_LEN     25U
#define MAVLINK_MSG_ID_VIDEO_CTRL_MIN_LEN  25U
#define MAVLINK_MSG_ID_80003_LEN           25U
#define MAVLINK_MSG_ID_80003_MIN_LEN       25U

#define MAVLINK_MSG_ID_VIDEO_CTRL_CRC 22
#define MAVLINK_MSG_ID_80003_CRC      22

#define MAVLINK_MSG_VIDEO_CTRL_FIELD_CODEC_LEN 8
#define MAVLINK_MSG_VIDEO_CTRL_FIELD_RESERVED_LEN 6

#if MAVLINK_COMMAND_24BIT
#define MAVLINK_MESSAGE_INFO_VIDEO_CTRL { \
    80003, \
    "VIDEO_CTRL", \
    10, \
    {  { "resolution_w", NULL, MAVLINK_TYPE_UINT16_T, 0, 0, offsetof(mavlink_video_ctrl_t, resolution_w) }, \
       { "resolution_h", NULL, MAVLINK_TYPE_UINT16_T, 0, 2, offsetof(mavlink_video_ctrl_t, resolution_h) }, \
       { "bitrate_kbps", NULL, MAVLINK_TYPE_UINT16_T, 0, 4, offsetof(mavlink_video_ctrl_t, bitrate_kbps) }, \
       { "target_system", NULL, MAVLINK_TYPE_UINT8_T, 0, 6, offsetof(mavlink_video_ctrl_t, target_system) }, \
       { "target_component", NULL, MAVLINK_TYPE_UINT8_T, 0, 7, offsetof(mavlink_video_ctrl_t, target_component) }, \
       { "camera_id", NULL, MAVLINK_TYPE_UINT8_T, 0, 8, offsetof(mavlink_video_ctrl_t, camera_id) }, \
       { "command", NULL, MAVLINK_TYPE_UINT8_T, 0, 9, offsetof(mavlink_video_ctrl_t, command) }, \
       { "framerate", NULL, MAVLINK_TYPE_UINT8_T, 0, 10, offsetof(mavlink_video_ctrl_t, framerate) }, \
       { "codec", NULL, MAVLINK_TYPE_CHAR, 8, 11, offsetof(mavlink_video_ctrl_t, codec) }, \
       { "reserved", NULL, MAVLINK_TYPE_UINT8_T, 6, 19, offsetof(mavlink_video_ctrl_t, reserved) }, \
    } \
}
#else
#define MAVLINK_MESSAGE_INFO_VIDEO_CTRL { \
    "VIDEO_CTRL", \
    10, \
    {  { "resolution_w", NULL, MAVLINK_TYPE_UINT16_T, 0, 0, offsetof(mavlink_video_ctrl_t, resolution_w) }, \
       { "resolution_h", NULL, MAVLINK_TYPE_UINT16_T, 0, 2, offsetof(mavlink_video_ctrl_t, resolution_h) }, \
       { "bitrate_kbps", NULL, MAVLINK_TYPE_UINT16_T, 0, 4, offsetof(mavlink_video_ctrl_t, bitrate_kbps) }, \
       { "target_system", NULL, MAVLINK_TYPE_UINT8_T, 0, 6, offsetof(mavlink_video_ctrl_t, target_system) }, \
       { "target_component", NULL, MAVLINK_TYPE_UINT8_T, 0, 7, offsetof(mavlink_video_ctrl_t, target_component) }, \
       { "camera_id", NULL, MAVLINK_TYPE_UINT8_T, 0, 8, offsetof(mavlink_video_ctrl_t, camera_id) }, \
       { "command", NULL, MAVLINK_TYPE_UINT8_T, 0, 9, offsetof(mavlink_video_ctrl_t, command) }, \
       { "framerate", NULL, MAVLINK_TYPE_UINT8_T, 0, 10, offsetof(mavlink_video_ctrl_t, framerate) }, \
       { "codec", NULL, MAVLINK_TYPE_CHAR, 8, 11, offsetof(mavlink_video_ctrl_t, codec) }, \
       { "reserved", NULL, MAVLINK_TYPE_UINT8_T, 6, 19, offsetof(mavlink_video_ctrl_t, reserved) }, \
    } \
}
#endif

static inline uint16_t mavlink_msg_video_ctrl_pack_chan(
    uint8_t chan, uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    uint8_t target_system, uint8_t target_component,
    uint8_t camera_id, uint8_t command,
    uint16_t resolution_w, uint16_t resolution_h,
    uint8_t framerate, uint16_t bitrate_kbps, const char *codec)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    char buf[MAVLINK_MSG_ID_VIDEO_CTRL_LEN];
    _mav_put_uint16_t(buf, 0, resolution_w);
    _mav_put_uint16_t(buf, 2, resolution_h);
    _mav_put_uint16_t(buf, 4, bitrate_kbps);
    _mav_put_uint8_t(buf, 6, target_system);
    _mav_put_uint8_t(buf, 7, target_component);
    _mav_put_uint8_t(buf, 8, camera_id);
    _mav_put_uint8_t(buf, 9, command);
    _mav_put_uint8_t(buf, 10, framerate);
    _mav_put_char_array(buf, 11, codec, 8);
    memset(&buf[19], 0, 6);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), buf, MAVLINK_MSG_ID_VIDEO_CTRL_LEN);
#else
    mavlink_video_ctrl_t packet;
    memset(&packet, 0, sizeof(packet));
    packet.target_system = target_system;
    packet.target_component = target_component;
    packet.camera_id = camera_id;
    packet.command = command;
    packet.resolution_w = resolution_w;
    packet.resolution_h = resolution_h;
    packet.framerate = framerate;
    packet.bitrate_kbps = bitrate_kbps;
    mav_array_memcpy(packet.codec, codec, sizeof(char) * 8);
    memset(packet.reserved, 0, sizeof(packet.reserved));
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), &packet, MAVLINK_MSG_ID_VIDEO_CTRL_LEN);
#endif

    msg->msgid = MAVLINK_MSG_ID_VIDEO_CTRL;
    return mavlink_finalize_message_chan(msg, system_id, component_id, chan,
                                         MAVLINK_MSG_ID_VIDEO_CTRL_MIN_LEN,
                                         MAVLINK_MSG_ID_VIDEO_CTRL_LEN,
                                         MAVLINK_MSG_ID_VIDEO_CTRL_CRC);
}

static inline uint16_t mavlink_msg_video_ctrl_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    uint8_t target_system, uint8_t target_component,
    uint8_t camera_id, uint8_t command,
    uint16_t resolution_w, uint16_t resolution_h,
    uint8_t framerate, uint16_t bitrate_kbps, const char *codec)
{
    return mavlink_msg_video_ctrl_pack_chan(MAVLINK_COMM_0, system_id, component_id, msg,
        target_system, target_component, camera_id, command,
        resolution_w, resolution_h, framerate, bitrate_kbps, codec);
}

static inline uint16_t mavlink_msg_video_ctrl_encode(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const mavlink_video_ctrl_t* video_ctrl)
{
    return mavlink_msg_video_ctrl_pack(system_id, component_id, msg,
        video_ctrl->target_system, video_ctrl->target_component,
        video_ctrl->camera_id, video_ctrl->command,
        video_ctrl->resolution_w, video_ctrl->resolution_h,
        video_ctrl->framerate, video_ctrl->bitrate_kbps, video_ctrl->codec);
}


static inline void mavlink_msg_video_ctrl_decode(
    const mavlink_message_t* msg, mavlink_video_ctrl_t* video_ctrl)
{
#if MAVLINK_NEED_BYTE_SWAP || !MAVLINK_ALIGNED_FIELDS
    video_ctrl->target_system = mavlink_msg_video_ctrl_get_target_system(msg);
    video_ctrl->target_component = mavlink_msg_video_ctrl_get_target_component(msg);
    video_ctrl->camera_id = mavlink_msg_video_ctrl_get_camera_id(msg);
    video_ctrl->command = mavlink_msg_video_ctrl_get_command(msg);
    video_ctrl->resolution_w = mavlink_msg_video_ctrl_get_resolution_w(msg);
    video_ctrl->resolution_h = mavlink_msg_video_ctrl_get_resolution_h(msg);
    video_ctrl->framerate = mavlink_msg_video_ctrl_get_framerate(msg);
    video_ctrl->bitrate_kbps = mavlink_msg_video_ctrl_get_bitrate_kbps(msg);
    mavlink_msg_video_ctrl_get_codec(msg, video_ctrl->codec);
#else
    memcpy(video_ctrl, _MAV_PAYLOAD(msg), MAVLINK_MSG_ID_VIDEO_CTRL_LEN);
#endif
}

static inline uint8_t mavlink_msg_video_ctrl_get_target_system(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 6); }

static inline uint8_t mavlink_msg_video_ctrl_get_target_component(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 7); }

static inline uint8_t mavlink_msg_video_ctrl_get_camera_id(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 8); }

static inline uint8_t mavlink_msg_video_ctrl_get_command(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 9); }

static inline uint16_t mavlink_msg_video_ctrl_get_resolution_w(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 0); }

static inline uint16_t mavlink_msg_video_ctrl_get_resolution_h(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 2); }

static inline uint8_t mavlink_msg_video_ctrl_get_framerate(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 10); }

static inline uint16_t mavlink_msg_video_ctrl_get_bitrate_kbps(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint16_t(msg, 4); }

static inline uint16_t mavlink_msg_video_ctrl_get_codec(const mavlink_message_t* msg, char *codec)
    { return _MAV_RETURN_char_array(msg, codec, 8, 11); }

// ============================================================================
// 80005: QGC_REGISTRATION（QGC 明文登记/保活心跳）
// ============================================================================
//
// 与 80000-80003（加密任务帧）不同，80005 是**明文特例**（文档 10 §2.2）：
// - 不加密、无 counter/tag、不参与 nonce 序列；
// - 仅 mavp2p 消费，不转发给 PX4；
// - 帧头 deviceID 用 GCS 段固定值（GCS_DEVICE_ID_DEFAULT）；
// - payload = deviceID_num(1B) + deviceIDs(240B)，前 deviceID_num×4 字节有效。
// CRC_EXTRA=138 按 pymavlink message_checksum 计算（uint8_t deviceID_num + uint8_t[240] deviceIDs）。

#define MAVLINK_MSG_ID_QGC_REGISTRATION 80005
#define MAVLINK_MSG_ID_80005_CRC        138
#define MAVLINK_MSG_ID_QGC_REGISTRATION_CRC 138
#define MAVLINK_MSG_ID_QGC_REGISTRATION_LEN     241U
#define MAVLINK_MSG_ID_QGC_REGISTRATION_MIN_LEN 1U

/// 单 QGC 最多关联的 PX4 数量（规范附录 A：默认 16，对应 payload 上限 16×4=64 字节）。
#define MAX_QGC_LINKED_PX4 16
/// QGC 登记/保活心跳帧头统一使用的 GCS 段固定 deviceID（规范 §1.3：默认 10000）。
#define QGC_REGISTRATION_DEVICE_ID_DEFAULT 10000U

/// @brief 打包 80005 QGC_REGISTRATION 明文登记心跳。
///
/// 变长 payload：`deviceID_num` 声明有效 deviceID 数量，`deviceIDs` 前
/// `deviceID_num×4` 字节为实际 deviceID（每 4 字节一个大端序 uint32），
/// 其余为填充（设 0）。实际发送的 `len = 1 + deviceID_num×4`，由帧头 len 表达。
///
/// **帧头 deviceID（方案 B）**：本消息帧头 4 字节（incompat/compat/sysid/compid）承载
/// 完整的 32 位 `gcsDeviceID`（GCS 段固定值），供 mavp2p 按号段识别 QGC。
/// 因 `mavlink_finalize_message` 会重置 incompat/compat flags 且其 CRC 基于原始帧头，
/// 本函数手工构造帧头并重算 CRC（与 mavlink_finalize_message 的 CRC 算法一致）。
///
/// @param gcsDeviceID    帧头 32 位 deviceID（GCS 段固定值，bit24 必须为 0）
/// @param deviceIDs      关联 PX4 的 deviceID 数组（每项 4 字节大端序）
/// @param deviceIDCount  deviceID 数量（0..60）
static inline uint16_t mavlink_msg_qgc_registration_pack(uint32_t gcsDeviceID,
                                                         mavlink_message_t* msg,
                                                         const uint8_t* deviceIDs, uint8_t deviceIDCount)
{
    if (deviceIDCount > 60) {
        deviceIDCount = 60; // 上限：240 字节 / 4
    }

    // 帧头 4 字节 = deviceID 完整拆分（规范 §1.2 编码公式）
    const uint8_t inc = static_cast<uint8_t>((gcsDeviceID >> 24) & 0xFFu);
    const uint8_t com = static_cast<uint8_t>((gcsDeviceID >> 16) & 0xFFu);
    const uint8_t sys = static_cast<uint8_t>((gcsDeviceID >> 8) & 0xFFu);
    const uint8_t cid = static_cast<uint8_t>(gcsDeviceID & 0xFFu);

    // 约束（规范 §1.4）：incompatFlag bit0（= deviceID bit24）必须为 0；
    // bit25-31（incompatFlag bit1-7）必须为 0，否则标准解析器会把帧当 MAVLink1（bit31）
    // 或视为未知保留标志而拒收（bit25-30）。GCS 段固定值（高字节 0x00）天然满足。
    if (gcsDeviceID & 0xFF000000u) {
        return 0; // 非法 deviceID（高字节非 0），拒绝打包
    }

    uint8_t payload[MAVLINK_MSG_ID_QGC_REGISTRATION_LEN] = {};
    payload[0] = deviceIDCount;
    if (deviceIDs != nullptr && deviceIDCount > 0) {
        memcpy(payload + 1, deviceIDs, static_cast<size_t>(deviceIDCount) * 4u);
    }

    // 变长 payload：最终 len 须与线上序列化一致。`mavlink_msg_to_send_buffer` 会调
    // `_mav_trim_payload` 裁剪尾部零字节（最少保留 1 字节），故这里先按相同语义裁剪，
    // 用裁剪后的长度设 msg->len 并算 CRC，否则序列化裁剪后 CRC 与线上不一致（C1）。
    uint16_t payloadLen = static_cast<uint16_t>(1u + static_cast<unsigned>(deviceIDCount) * 4u);
    while (payloadLen > 1 && payload[payloadLen - 1] == 0) {
        payloadLen--;
    }

    msg->magic = 0xFD; // MAVLink V2 STX
    msg->len = payloadLen;
    msg->incompat_flags = inc;
    msg->compat_flags = com;
    msg->seq = 0;
    msg->sysid = sys;
    msg->compid = cid;
    msg->msgid = MAVLINK_MSG_ID_QGC_REGISTRATION;
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), payload, payloadLen);

    // CRC 计算（与 mavlink_finalize_message_buffer 一致：帧头[1..] + payload + crc_extra）
    uint8_t headerBuf[MAVLINK_CORE_HEADER_LEN + 1];
    headerBuf[0] = msg->magic;
    headerBuf[1] = msg->len;
    headerBuf[2] = msg->incompat_flags;
    headerBuf[3] = msg->compat_flags;
    headerBuf[4] = msg->seq;
    headerBuf[5] = msg->sysid;
    headerBuf[6] = msg->compid;
    headerBuf[7] = msg->msgid & 0xFFu;
    headerBuf[8] = (msg->msgid >> 8) & 0xFFu;
    headerBuf[9] = (msg->msgid >> 16) & 0xFFu;

    uint16_t checksum = crc_calculate(&headerBuf[1], MAVLINK_CORE_HEADER_LEN);
    crc_accumulate_buffer(&checksum, reinterpret_cast<const char*>(payload), payloadLen);
    crc_accumulate(MAVLINK_MSG_ID_QGC_REGISTRATION_CRC, &checksum);
    msg->checksum = checksum;

    return payloadLen;
}

// ============================================================================
// 80009: EMERGENCY_LANDING_CMD（迫降通告，QGC → 机载计算机）
// ============================================================================
//
// 用户 2026-11-08：「在发出降落指令 MAV_CMD_NAV_LAND 后，紧跟着再发一个额外 8000x
// 指令（不如：80009），这个指令是给上位机的，具体降落监控以及降落后的处理事宜
// 交给上位机」。
//
// 定位：**通告**，不是控制指令。飞行控制仍由紧随其前的 `MAV_CMD_NAV_LAND(21)` 完成；
// 80009 只告诉机载计算机「这架飞机正在执行迫降、落点在这里，请接管降落监控与落地
// 处置」。⇒ **上位机侧的处理不在本仓**：需在 `vtol_safety.xml` 增加同名消息定义并
//    重新生成 pymavlink，否则解密后无人认领（消息体 36 字节，wire 顺序见结构体）。
//
// 加密：与 80000-80003 同类（任务帧），随加密链路上行。
// CRC_EXTRA=245、LEN=36 由 pymavlink `message_checksum` 计算（同文件其余消息已标定）。

#define MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD 80009
#define MAVLINK_MSG_ID_80009_CRC                 245
#define MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_CRC 245
#define MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_LEN     36U
#define MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_MIN_LEN 36U

#define MAVLINK_MSG_EMERGENCY_LANDING_CMD_FIELD_TASK_NO_LEN 16

/// reason 字段取值。⚠️ 三处同值：本宏（C 侧）、`VTOLExtensionsEnums::VTOL_EMERGENCY_REASON`
/// （QML 侧唯一来源）、`vtol_safety.xml` 的同名枚举（上位机侧）。改一处必须改三处。
#define VTOL_EMERGENCY_REASON_OPERATOR 1   ///< 监控员在地面站确认迫降

MAVPACKED(
typedef struct __mavlink_emergency_landing_cmd_t {
    int32_t  latitude;         ///< WGS84 latitude of the emergency landing point (degE7)
    int32_t  longitude;        ///< WGS84 longitude of the emergency landing point (degE7)
    int32_t  altitude;         ///< MSL altitude at the moment of landing command (mm)
    uint32_t timestamp;        ///< Command issued time (UTC seconds)
    char     task_no[16];      ///< Flight task number (not null-terminated)
    uint8_t  reason;           ///< Trigger reason (VTOL_EMERGENCY_REASON enum)
    uint8_t  reserved[3];      ///< Reserved, must be 0
}) mavlink_emergency_landing_cmd_t;

/// @note `task_no` 必须指向**至少 16 个可读字节**（与 `_mav_put_char_array` 的 memcpy
///       一致，不要求 NUL 结尾）。不足 16 字节的缓冲或 nullptr 会越界读 —— 调用方必须先
///       补齐到定长（`VTOLExtensions::sendEmergencyLandingCmd` 用 `QByteArray::resize`）。
static inline uint16_t mavlink_msg_emergency_landing_cmd_pack_chan(
    uint8_t chan, uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    int32_t latitude, int32_t longitude, int32_t altitude,
    uint32_t timestamp, const char *task_no, uint8_t reason)
{
    char buf[MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_LEN];
    _mav_put_int32_t(buf, 0, latitude);
    _mav_put_int32_t(buf, 4, longitude);
    _mav_put_int32_t(buf, 8, altitude);
    _mav_put_uint32_t(buf, 12, timestamp);
    _mav_put_char_array(buf, 16, task_no, 16);
    _mav_put_uint8_t(buf, 32, reason);
    _mav_put_uint8_t(buf, 33, 0);
    _mav_put_uint8_t(buf, 34, 0);
    _mav_put_uint8_t(buf, 35, 0);
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), buf, MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_LEN);

    msg->msgid = MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD;
    return mavlink_finalize_message_chan(msg, system_id, component_id, chan,
                                         MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_MIN_LEN,
                                         MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_LEN,
                                         MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_CRC);
}

static inline uint16_t mavlink_msg_emergency_landing_cmd_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    int32_t latitude, int32_t longitude, int32_t altitude,
    uint32_t timestamp, const char *task_no, uint8_t reason)
{
    return mavlink_msg_emergency_landing_cmd_pack_chan(MAVLINK_COMM_0, system_id, component_id, msg,
        latitude, longitude, altitude, timestamp, task_no, reason);
}

static inline uint16_t mavlink_msg_emergency_landing_cmd_encode(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg,
    const mavlink_emergency_landing_cmd_t* emergency_landing_cmd)
{
    return mavlink_msg_emergency_landing_cmd_pack(system_id, component_id, msg,
        emergency_landing_cmd->latitude, emergency_landing_cmd->longitude,
        emergency_landing_cmd->altitude, emergency_landing_cmd->timestamp,
        emergency_landing_cmd->task_no, emergency_landing_cmd->reason);
}

static inline void mavlink_msg_emergency_landing_cmd_decode(
    const mavlink_message_t* msg, mavlink_emergency_landing_cmd_t* emergency_landing_cmd)
{
    memcpy(emergency_landing_cmd, _MAV_PAYLOAD(msg), MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_LEN);
}

static inline int32_t mavlink_msg_emergency_landing_cmd_get_latitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 0); }

static inline int32_t mavlink_msg_emergency_landing_cmd_get_longitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 4); }

static inline int32_t mavlink_msg_emergency_landing_cmd_get_altitude(const mavlink_message_t* msg)
    { return _MAV_RETURN_int32_t(msg, 8); }

static inline uint32_t mavlink_msg_emergency_landing_cmd_get_timestamp(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint32_t(msg, 12); }

static inline uint16_t mavlink_msg_emergency_landing_cmd_get_task_no(const mavlink_message_t* msg, char *task_no)
    { return _MAV_RETURN_char_array(msg, task_no, 16, 16); }

static inline uint8_t mavlink_msg_emergency_landing_cmd_get_reason(const mavlink_message_t* msg)
    { return _MAV_RETURN_uint8_t(msg, 32); }

// ============================================================================
// 80010-80012: mavlink_devices v1（设备状态通知/查询，见 61129.0/mavlink_devices/03）
// ============================================================================
//
// 三条消息的 MAVLink payload 都是**不透明字节数组**（uint8[227] / uint8[8]）：
// 内部布局由协议文档固定，不走 MAVLink 字段序列化。QGC 侧只做长度与偏移解析，
// 见 `DeviceStatusManager`。
//
// ‼️ 与 80000-80003 不同，80010/80012 是**下行**：QGC 必须能解密并把帧喂回标准
//    解析器，因此它们的 CRC 表项由 `tools/generators/patch_mavlink_custom_messages.py`
//    写进 CPM 生成的方言（`MAVLINK_MESSAGE_CRCS`）。没有表项时
//    `MAVLinkProtocol::_processEncryptedFrame` 会在解密前按 "unknown msgid" 丢弃。
//
// CRC_EXTRA 取自 PX4 方言 `vtol_safety.xml`（pymavlink 生成，与 PX4 端逐字节一致）。

#define MAVLINK_MSG_ID_DEVICE_NOTIFY     80010
#define MAVLINK_MSG_ID_DEVICE_QUERY_REQ  80011
#define MAVLINK_MSG_ID_DEVICE_QUERY_RESP 80012

#define MAVLINK_MSG_ID_DEVICE_NOTIFY_CRC     34
#define MAVLINK_MSG_ID_DEVICE_QUERY_REQ_CRC  77
#define MAVLINK_MSG_ID_DEVICE_QUERY_RESP_CRC 188

#define MAVLINK_MSG_ID_DEVICE_NOTIFY_LEN      227U
#define MAVLINK_MSG_ID_DEVICE_QUERY_REQ_LEN   8U
#define MAVLINK_MSG_ID_DEVICE_QUERY_RESP_LEN  227U

#define MAVLINK_MSG_ID_80010_LEN 227U
#define MAVLINK_MSG_ID_80011_LEN 8U
#define MAVLINK_MSG_ID_80012_LEN 227U

MAVPACKED(
typedef struct __mavlink_device_notify_t {
    uint8_t payload[227];       ///< 不透明 payload；layout 见 03 §3.2（SUMMARY = 23 B）
}) mavlink_device_notify_t;

MAVPACKED(
typedef struct __mavlink_device_query_req_t {
    uint8_t payload[8];         ///< 不透明 payload；layout 见 03 §4.1
}) mavlink_device_query_req_t;

MAVPACKED(
typedef struct __mavlink_device_query_resp_t {
    uint8_t payload[227];       ///< 不透明 payload；layout 见 03 §5.1（15 B 头 + 定长记录）
}) mavlink_device_query_resp_t;

/// @brief 打包 80010 DEVICE_NOTIFY（QGC 只在下行，本函数供测试/回放构造帧）。
static inline uint16_t mavlink_msg_device_notify_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg, const uint8_t* payload)
{
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), payload, MAVLINK_MSG_ID_DEVICE_NOTIFY_LEN);
    msg->msgid = MAVLINK_MSG_ID_DEVICE_NOTIFY;
    return mavlink_finalize_message(msg, system_id, component_id,
                                    MAVLINK_MSG_ID_DEVICE_NOTIFY_LEN,
                                    MAVLINK_MSG_ID_DEVICE_NOTIFY_LEN,
                                    MAVLINK_MSG_ID_DEVICE_NOTIFY_CRC);
}

/// @brief 打包 80011 DEVICE_QUERY_REQ（QGC → PX4，走加密上行咽喉）。
/// 上行发送必须用 `_pack_chan(link->mavlinkChannel(), …)`：seq 取自打包信道自己的计数器，
/// 用 COMM_0 会与同链路的其他上行帧形成两条交错计数流（见 §2.14 与 DeviceStatusManager）。
static inline uint16_t mavlink_msg_device_query_req_pack_chan(
    uint8_t chan, uint8_t system_id, uint8_t component_id, mavlink_message_t* msg, const uint8_t* payload)
{
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), payload, MAVLINK_MSG_ID_DEVICE_QUERY_REQ_LEN);
    msg->msgid = MAVLINK_MSG_ID_DEVICE_QUERY_REQ;
    return mavlink_finalize_message_chan(msg, system_id, component_id, chan,
                                         MAVLINK_MSG_ID_DEVICE_QUERY_REQ_LEN,
                                         MAVLINK_MSG_ID_DEVICE_QUERY_REQ_LEN,
                                         MAVLINK_MSG_ID_DEVICE_QUERY_REQ_CRC);
}

static inline uint16_t mavlink_msg_device_query_req_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg, const uint8_t* payload)
{
    return mavlink_msg_device_query_req_pack_chan(MAVLINK_COMM_0, system_id, component_id, msg, payload);
}

/// @brief 打包 80012 DEVICE_QUERY_RESP（测试/回放构造帧用）。
static inline uint16_t mavlink_msg_device_query_resp_pack(
    uint8_t system_id, uint8_t component_id, mavlink_message_t* msg, const uint8_t* payload)
{
    memcpy(_MAV_PAYLOAD_NON_CONST(msg), payload, MAVLINK_MSG_ID_DEVICE_QUERY_RESP_LEN);
    msg->msgid = MAVLINK_MSG_ID_DEVICE_QUERY_RESP;
    return mavlink_finalize_message(msg, system_id, component_id,
                                    MAVLINK_MSG_ID_DEVICE_QUERY_RESP_LEN,
                                    MAVLINK_MSG_ID_DEVICE_QUERY_RESP_LEN,
                                    MAVLINK_MSG_ID_DEVICE_QUERY_RESP_CRC);
}

/// @brief 解出 80010 的 227 B 不透明 payload。
///
/// 线上帧的尾部 0 字节会被 MAVLink V2 裁剪 ⇒ `msg->len` 可能远小于 227。
/// 标准解析器已把 payload 缓冲补零到表项的 max_len（227），这里仍按 `msg->len`
/// 只拷贝实际收到的字节、其余置 0，避免在未经过标准解析器（如单测直接构造）时
/// 越界读出调用方未初始化的缓冲。
static inline void mavlink_msg_device_notify_decode(
    const mavlink_message_t* msg, mavlink_device_notify_t* device_notify)
{
    const uint8_t n = (msg->len < MAVLINK_MSG_ID_DEVICE_NOTIFY_LEN)
                          ? msg->len : static_cast<uint8_t>(MAVLINK_MSG_ID_DEVICE_NOTIFY_LEN);
    memset(device_notify, 0, sizeof(*device_notify));
    memcpy(device_notify->payload, _MAV_PAYLOAD(msg), n);
}

/// @brief 解出 80012 的不透明 payload（其余同上）。
static inline void mavlink_msg_device_query_resp_decode(
    const mavlink_message_t* msg, mavlink_device_query_resp_t* device_query_resp)
{
    const uint8_t n = (msg->len < MAVLINK_MSG_ID_DEVICE_QUERY_RESP_LEN)
                          ? msg->len : static_cast<uint8_t>(MAVLINK_MSG_ID_DEVICE_QUERY_RESP_LEN);
    memset(device_query_resp, 0, sizeof(*device_query_resp));
    memcpy(device_query_resp->payload, _MAV_PAYLOAD(msg), n);
}

// ============================================================================
// CRC_EXTRA 查询助手
// ============================================================================

/// @brief 返回 VTOL 自定义消息的 CRC_EXTRA。
///
/// 80000-80009 独立于 mavlink 生成层，未注册进 `MAVLINK_MESSAGE_CRCS` 表，
/// 因此 `mavlink_get_crc_extra()` 对它们返回 0。加密链路（`encryptFrame` /
/// `decryptFrame`）需要正确的 crc_extra，否则帧 CRC 与对端不一致。
/// 80005 是明文帧，其 CRC 由标准序列化（`mavlink_finalize_message`）计算。
///
/// 80010-80012 另经 `tools/generators/patch_mavlink_custom_messages.py` 写进了生成
/// 方言的 CRC 表（下行帧要过标准解析器）；本函数对它们仍返回同一组值，作为
/// 补丁未生效时的显式兜底 —— 两处值必须一致（PX4 `vtol_safety.xml`）。
///
/// @param msgid     MAVLink 消息 ID
/// @param out_crc   输出 CRC_EXTRA（命中时写入）
/// @return true=命中 VTOL 扩展消息；false=非 VTOL 消息（调用方回退 mavlink_get_crc_extra）
static inline bool mavlink_msg_vtol_crc_extra(uint32_t msgid, uint8_t* out_crc)
{
    switch (msgid) {
        case MAVLINK_MSG_ID_WEATHER_FORECAST:  *out_crc = MAVLINK_MSG_ID_WEATHER_FORECAST_CRC;  return true;
        case MAVLINK_MSG_ID_ALTERNATE_LANDING: *out_crc = MAVLINK_MSG_ID_ALTERNATE_LANDING_CRC; return true;
        case MAVLINK_MSG_ID_SENSOR_CTRL:       *out_crc = MAVLINK_MSG_ID_SENSOR_CTRL_CRC;       return true;
        case MAVLINK_MSG_ID_VIDEO_CTRL:        *out_crc = MAVLINK_MSG_ID_VIDEO_CTRL_CRC;        return true;
        case MAVLINK_MSG_ID_QGC_REGISTRATION:  *out_crc = MAVLINK_MSG_ID_QGC_REGISTRATION_CRC;  return true;
        case MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD: *out_crc = MAVLINK_MSG_ID_EMERGENCY_LANDING_CMD_CRC; return true;
        case MAVLINK_MSG_ID_DEVICE_NOTIFY:     *out_crc = MAVLINK_MSG_ID_DEVICE_NOTIFY_CRC;     return true;
        case MAVLINK_MSG_ID_DEVICE_QUERY_REQ:  *out_crc = MAVLINK_MSG_ID_DEVICE_QUERY_REQ_CRC;  return true;
        case MAVLINK_MSG_ID_DEVICE_QUERY_RESP: *out_crc = MAVLINK_MSG_ID_DEVICE_QUERY_RESP_CRC; return true;
        default: return false;
    }
}

#ifdef __cplusplus
}
#endif
