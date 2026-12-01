#pragma once

/// 80012 DEVICE_QUERY_RESP 记录字段解码（61129.0/mavlink_devices/02 §2）。
///
/// 记录 = 公共记录头（A 型 11 B / B 型 7 B）+ 类别专属字段，全部小端、紧密
/// 排列、无填充（02 §1.9）。本单元只做「字节 → 字段」的纯解码，不依赖
/// Vehicle/MAVLink，单测直接构造字节数组即可。
///
/// 不可用值按**字段声明的**哨兵处理（02 §1.9 + §2 字段表）：非有限浮点
/// （NaN/±Inf）、i8/i16/i32 的最小值、声明为 `Unavail255` 的 u8=255、
/// `last_report_age_ms` 的 0xFFFFFFFF、`time_utc_usec` 的 0，以及 §2.5/§2.6/
/// §2.10 明写「-1=无效」的 4 个字段（电池电流/剩余、遥控链路质量、测距信号
/// 质量）与 `rssi` 的负值。命中时 `valid=false`，`value` 为占位文案（通常
/// 「—」，ADS-B 年龄为「从未收到」）；未声明哨兵的 0/255 照常显示。
/// ‼️ 判断可用性一律读 `valid`，**不要**拿 `value` 与占位文本比较。

#include <QtCore/QList>
#include <QtCore/QString>

/// 一条记录里的一个数据项（界面按「名字 + 值 + 单位」独立成行）。
struct DeviceField
{
    QString name;   ///< 协议字段名（多数沿用 PX4 uORB 原名；个别为协议改名，如 link_flags）
    QString value;  ///< 已格式化；不可用时为占位文案（「—」，或 ADS-B 的「从未收到」）
    QString unit;   ///< 单位/取值说明；空表示无单位。与 valid 正交，不可用时仍保留
    /// 数组字段是各元素有效性的合取：一个元素不可用 ⇒ valid=false，且 value
    /// 里会混有占位文本（如「0.5, —」）。
    bool valid = false;
};

namespace DeviceRecordDecoder {
/// 该类别是否定义了记录布局（29 类，02 §3 汇总表）。
/// `recordSize`/`formatVer` 可省略；用于与响应头校验。
bool layout(int code, int* recordSize = nullptr, int* formatVer = nullptr);

/// 解出类别专属字段（公共记录头之后）。
/// `recordSize` 必须等于布局长度，否则返回空表（调用方另有布局校验）。
QList<DeviceField> decode(int code, const uint8_t* record, int recordSize);
}  // namespace DeviceRecordDecoder
