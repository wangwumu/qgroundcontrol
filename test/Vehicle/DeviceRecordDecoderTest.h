#pragma once

#include "UnitTest.h"

/// 80012 记录字段解码（61129.0/mavlink_devices/02 §2）的单测。
/// 只调 `DeviceRecordDecoder` 的纯函数：构造字节数组进、字段表出，
/// 不依赖 Vehicle / MAVLink。
class DeviceRecordDecoderTest : public UnitTest
{
    Q_OBJECT

private slots:
    /// 29 类的记录长度与 `record_format_ver` 必须与 02 §3 汇总表一致；
    /// 未知类别（000 / 预留 / 越界）返回 false。
    void _testLayoutTable();
    /// A 型公共头 11 B / B 型 7 B：公共头里的字节不得被当成第一个字段。
    void _testHeaderWidths();
    /// 标量与十进制数组的读取与连接格式。
    void _testGyroAccelFields();
    /// `record_format_ver=2` 的定长 B 型记录：ESC 24 B、comm_link 30 B。
    void _testEscAndCommLink();
    /// 有符号类型与百分比单位（距离传感器）。
    void _testDistanceFields();
    /// GPS 的 f64 经纬度、`time_utc_usec` 的 0 哨兵、位图字段的十六进制显示。
    void _testGpsFields();
    /// 协议哨兵（02 §1.9）：NaN / 有符号最小值 / u8 255 / u32 0xFFFFFFFF
    /// 一律显示「—」或「从未收到」且 `valid=false`，不得显示成 0。
    void _testUnavailableSentinels();
    /// ODID 的 `degE7` 经纬度与 20 B 标识的十六进制显示。
    void _testOdidDegE7();
    /// 记录长度与布局不符、未知类别、空指针 ⇒ 返回空表（不越界读）。
    void _testUnknownAndMismatchedSize();
    /// 02 §2.5/§2.6/§2.10 的逐字段 `-1=无效/未知`：电池电流/剩余、遥控链路质量、
    /// 测距信号质量；以及 `rssi<0 未定义`。只对声明了标志的字段生效。
    void _testNegativeSentinels();
    /// u16 位图字段（电池 `faults`、云台 `device_flags`）按 4 位十六进制显示。
    void _testU16HexFlags();
    /// 数组字段的「元素有效性合取」：一个元素 NaN ⇒ 整行 invalid，文本含「—」。
    void _testArrayElementValidity();
    /// i32 最小值（ESC `rpm`）与 f64 NaN（GPS 纬度）按不可用显示。
    void _testI32MinAndF64NaN();
    /// 每类解码出的字段个数与 02 §2 字段表一致。
    void _testFieldCounts();
    /// rc/光流/视觉/云台/载荷/伴飞计算机的尾部字段偏移（累计宽度笔误会被顶偏）。
    void _testTailFieldOffsets();
};
