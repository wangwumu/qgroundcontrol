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
};
