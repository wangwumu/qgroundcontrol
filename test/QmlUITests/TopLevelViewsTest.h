#pragma once

#include "QmlUITestBase.h"

/// UI smoke test that loads MainWindow and navigates through all top-level views.
///
/// Clicks through each view accessible from the Q-icon menu (Fly, Plan, Analyze,
/// Configure, Settings) and then through every settings page, verifying no QML
/// errors or warnings occur during navigation.
class TopLevelViewsTest : public QmlUITestBase
{
    Q_OBJECT

public:
    TopLevelViewsTest() = default;

private slots:
    void _testNavigateViews();
    /// 「Fly」菜单项应回到打开菜单时所在的视图（OpsView/RomView/FlyView），
    /// 而不是无条件切到 QGC 默认的 FlyView。
    void _testFlyMenuReturnsToOriginView();
    /// 交接班两步对话框的 QML 接线：当前操作员验证通过 → 接收人框；
    /// 交接完成 → 接收人框关闭。不发真实网络请求，只驱动 AuthController 信号。
    void _testHandoverDialogFlow();
};
