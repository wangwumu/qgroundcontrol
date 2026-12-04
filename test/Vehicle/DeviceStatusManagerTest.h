#pragma once

#include "UnitTest.h"

/// 设备状态（mavlink_devices v1）解析与拼页的单测。
/// 只走 DeviceStatusManager 的 static 解析入口与无载具实例（Vehicle=nullptr）：
/// 不依赖 MockLink，也不验证上行发送（发送咽喉由 LinkInterface 既有测试覆盖）。
class DeviceStatusManagerTest : public UnitTest
{
    Q_OBJECT

private slots:
    void _testParseSummaryOffsets();
    /// SUMMARY_V2（type=2，24 B）：12 B 位图、manifest 从 13 起；不足 24 B 必须拒绝。
    void _testParseSummaryV2Offsets();
    /// 虚拟类 015 只从 SUMMARY_V2 的 bit29 读：type=0 按未知，111/100/110 文案特判，
    /// 且不进入普通设备行。
    void _testIntegrityRequiresSummaryV2();
    /// 过渡期双发：迟到的 type=0 不得把已收到的 V2 12 B 位图降级；
    /// 配对 V1 即使带 FULL_SNAPSHOT + seq=1 也不得被误判成重启。
    void _testLateV1DoesNotDowngradeV2();
    /// 概要年龄只由真正更新状态的帧刷新：V2 停发后仅剩 V1 ⇒ 过期 ⇒ 完好性未知
    /// （防止"永久冻结在最后一次 V2 值"）。
    void _testCompanionV1DoesNotKeepSummaryFresh();
    /// V2 位图 bit29 = 000（有效清单下不该出现）⇒ 未知（-1），不得当成未安装/危机。
    void _testIntegrityZeroBitmapIsUnknown();
    void _testClassStatusBitmap();
    void _testSinglePageRecords();
    void _testMultiPageAssembly();
    void _testMetadataMismatchDrops();
    void _testManifestChangeClearsRecords();
    void _testResultErrorProducesNoRecords();
    /// `classQueryFinished` 只在**整个 burst 终结**时发一次：多页未凑齐不发，
    /// 凑齐发 ok=true；记录数与响应头不符发 ok=false；count=0 的合法空结果发 ok=true。
    void _testClassQueryFinishedSignal();
    /// 界面行带 `key`（图标文件名 `<编号>-<key>.svg` 由它拼出）。
    void _testRowCarriesCatalogKey();
    /// 2026-12-04 用户裁定：类别 100（通信链路）显示为 FAIL（字符串 `100`，数值 1）时，
    /// QGC 显示层强制按 OK（`111`）处理——能收到 80010 就证明链路在；该 FAIL 只反映
    /// PX4 收不到 GCS 心跳（§2.5 网关拦截），不携带其他信息。
    /// ‼️ 只改写 FAIL；WARN/CRITICAL（真实降级/解锁阻断）必须原样保留。
    void _testCommLinkFailShownAsOk();
    /// 每条记录的 `fields` 是「一个数据项一行」的列表（名称/值/单位/是否可用），
    /// 由 `DeviceRecordDecoder` 解出，界面直接逐行渲染。
    void _testRecordFieldsExposed();
    /// `VALUE_INVALID=1`（02 §1.11）表示字段是 NaN/哨兵/全零占位：逐项展示必须全部
    /// 按不可用呈现，不能把占位记录的 0 当成有效值。
    void _testValueInvalidRecordHidesFields();
    /// 无 `TIMESTAMP_VALID` 的记录：界面显示「机载时刻不可用」（与右栏弹框一致）。
    void _testTimestampInvalidRecord();
    /// 响应头 `record_size`/`record_format_ver` 与布局不符 ⇒ 整次查询失败并给出终结信号
    /// （03 §2.4），不得猜测解析。
    void _testUnknownRecordLayoutRejected();
    /// 按 `code` 选对布局：A 型类（温湿度 111，11 B 公共头）也能经 `_finishBurst` 解出 fields。
    void _testATypeRecordFields();
    /// 记录 `flags` 的位号（02 §1.11）：`VALUE_INVALID` 是 bit2，bit0 是
    /// `STATUS_IS_CLASS_LEVEL`。两者取反会让「数值不可用」提示打在相反的那批记录上。
    void _testRecordFlagBits();
    /// 孤立 burst（active 已被超时摘掉）再超时时**不得**发 `classQueryFinished`：
    /// 否则界面会把陈旧失败当作本次点击的结果弹框，而重试其实还在途。
    void _testOrphanBurstProducesNoSignal();
    /// 80011 的 seq 必须取自打包时指定的**链路信道**：PX4 解密后把所有上行帧归到同一个
    /// `(sysid, compid)` 序列轨道，用 COMM_0 打包会让 80011 与该链路其他上行形成两条
    /// 交错计数流，被记成回退缺口（61129.0 mavlink_devices §2.14）。
    void _testQueryReqPackUsesGivenChannel();
    /// 各页 `class_status` 必须一致（03 §3.3 / §5.4）；不一致时整份 burst 丢弃，
    /// 不得把混着两种类别状态的记录拼出来。
    void _testClassStatusMismatchDrops();
    /// 失败退避阶梯（03 §6.2）：1 s → 2 s → 5 s，此后保持 5 s。
    void _testRetryBackoffLadder();
    /// 应用层 payload 长度为 0 是加密层退化帧（02 §1.2 / 03 §2.6）：80010/80012 都必须
    /// 丢弃并告警，不得补零后当成合法 SUMMARY 或「count=0/result=0 的空结果」。
    void _testZeroLengthDegradedFrameDropped();
    /// 同一类别已有更新的在途查询时，旧 query_id 的迟到响应必须丢弃（03 §7）：
    /// 否则会覆盖新记录的缓存并提前发 `classQueryFinished`。
    void _testStaleResponseIgnoredWhileNewerActive();
    /// 2026-12-02 用户裁定：SUMMARY 无论首帧、CHANGE_EVENT 还是概要过期，都**不得**
    /// 自动入队 80011；详细值只由界面按需查询。
    void _testSummaryDoesNotAutoQuery();
};
