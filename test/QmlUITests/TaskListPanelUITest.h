#pragma once

#include "QmlUITestBase.h"

/// 「锁桨抛伞 / 锁桨坠机」三组用例（用户 2026-12-01，2026-12-02 扩到四档）：
///   1. 监控员视图（`RomView` 注入）的应急菜单项置灰契约；
///   2. 站点视图（`OpsView` 注入）四档卡片上的按钮：TAKEOFF（申请切出）、
///      IN_FLIGHT 出站（签出/回航）、IN_FLIGHT 进站（降落/切换多旋翼降落）、
///      LANDING 进站（在线未落地），靠卡片右缘；
///   3. 两个视图本身能加载（`OpsView` / `RomView`），并执行一次判据负例。
///
/// 这里验**面板侧的绑定与注入契约**：判据函数未注入或返回 `undefined`/非布尔真值 ⇒
/// 恒置灰；注入后返回 false/true ⇒ `enabled` 跟着变；标签跟着 `parachuteEquipped` 走。
/// 判据本体（只有 `100` 放行）由 `test/UnitTestFramework/QmlTesting/tests/tst_OpsCommon.qml`
/// 的纯函数用例覆盖；"读哪架飞机的 `DeviceStatusManager`"分别在
/// `RomView._flightTerminationAvailable` 与 `OpsView._flightTerminationAvailable`。
///
/// ‼️ 本文件钉的是本仓最容易踩的坑：注入函数返回 `undefined` 时，`enabled:` 会把
///    绑定当成"无值"退回默认的 **true** —— 一个可点的"停机抛伞"入口。
class TaskListPanelUITest : public QmlUITestBase
{
    Q_OBJECT

public:
    TaskListPanelUITest() = default;

private slots:
    void _testFlightTerminationGate();
    /// 站点视图（qgc2）四档卡片上的「锁桨抛伞 / 锁桨坠机」（用户 2026-12-01，12-02 扩档）：
    /// 出现于 TAKEOFF 出站（申请切出）、IN_FLIGHT 出站（签出/回航）、IN_FLIGHT 进站
    /// （降落/切换多旋翼降落）与 LANDING 进站（在线未落地），位于卡片右缘；
    /// 标签跟着注入的 `parachuteEquipped` 走；`enabled` 跟着注入的
    /// `flightTerminationAvailable` 走（未注入 ⇒ 恒置灰）。
    void _testSiteFlightTerminationButton();
    /// `OpsView.qml` 能加载：本文件新增的确认框/写入链都长在这个视图里，
    /// 而**没有任何现有用例实例化它**（`DeviceStatusBarUITest` 只验骨架 `OpsShell`）。
    /// 加载期的错（`… is not a type` / `Cannot assign to non-existent property`）会让
    /// 整个站点视图打不开，且构建期无 qmlcachegen（Debug 跳过）兜底。
    /// 另执行 `_flightTerminationAvailable` 的负例（空 task / COMPLETED / TAKEOFF 无载具 /
    /// IN_FLIGHT 无载具 / 写库在途），并断言返回类型是 Bool。
    void _testOpsViewLoads();
    /// `RomView.qml` 能加载，并执行判据负例（空 task / COMPLETED / IN_FLIGHT 无载具 /
    /// 写库在途）。只验加载抓不到 `return true` 这类回归。
    void _testRomViewLoads();
};
