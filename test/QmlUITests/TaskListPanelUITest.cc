#include "TaskListPanelUITest.h"

#include <QtCore/QDateTime>
#include <QtCore/QStringList>
#include <QtCore/QVariantList>
#include <QtCore/QVariantMap>
#include <QtGui/QGuiApplication>
#include <QtGui/QWindow>
#include <QtQml/QJSValue>
#include <QtQml/QQmlApplicationEngine>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>

UT_REGISTER_TEST(TaskListPanelUITest, TestLabel::Integration)

// `TaskListPanel.qml` 属 OpsViewModule（RESOURCE_PREFIX `/qml` + URI `QGroundControl.OpsView`）。
// 单独实例化时同目录的 `OpsCommon.js` 由相对路径解析 —— 与 DeviceStatusBarUITest 同一加载方式。
static const char* kTaskListPanelUrl = "qrc:/qml/QGroundControl/OpsView/TaskListPanel.qml";

namespace {

/// 一条足以让监控员卡片完整渲染、且 `card._monitorHandoverVisible` 为真的任务行。
/// 字段集合照 `RouteTasks`（③）的下发形状给：少了 `status` / `signed_in`，
/// 「应急情况处理」按钮根本不会出现，用例会以"找不到按钮"失败而不是测到判据。
QVariantMap monitorTask()
{
    QVariantMap t;
    t[QStringLiteral("task_id")] = 91114;
    t[QStringLiteral("task_no")] = QStringLiteral("TASK-00114");
    t[QStringLiteral("uav_id")] = 6;
    t[QStringLiteral("uav_no")] = QStringLiteral("UAV-006");
    t[QStringLiteral("device_id")] = 9430;
    t[QStringLiteral("route_id")] = 4;
    t[QStringLiteral("route_name")] = QStringLiteral("R-004");
    t[QStringLiteral("status")] = QStringLiteral("IN_FLIGHT");
    t[QStringLiteral("signed_in")] = true;
    t[QStringLiteral("disposition")] = QStringLiteral("NONE");
    t[QStringLiteral("landing_state")] = QString();
    t[QStringLiteral("landing_accepted")] = false;
    t[QStringLiteral("proposed_by_name")] = QString();
    return t;
}

/// 与 `RomView` 注入 `_flightTerminationAvailable` **同形**的判据函数：`(task) -> bool`。
/// 注入的是真 JS 函数（`var` 属性），不是值 —— 面板的 `enabled:` 绑定必须跟着函数走。
QJSValue gateFn(QQmlEngine* engine, bool allowed)
{
    return engine->evaluate(QStringLiteral("(function(task) { return %1; })")
                                .arg(allowed ? QStringLiteral("true") : QStringLiteral("false")));
}

/// 同形但返回任意表达式：用于钉 `=== true` 守卫（`undefined` 会被 QML 当成"无值"、
/// 让 `enabled` 退回默认 true；`1` / `"true"` 是真值型非布尔）。
QJSValue gateFnExpr(QQmlEngine* engine, const QString& expr)
{
    return engine->evaluate(QStringLiteral("(function(task) { return %1; })").arg(expr));
}

/// 站点视图的一张出站任务卡（TAKEOFF / IN_FLIGHT 两态共用；`takeoff_site_id` == mySiteId）。
/// 字段集合照 `/api/ops/overview`（①）的形状给：缺 `takeoff_site_id` 时 `isOutbound` 恒假，
/// 「申请切出」与本次的空停按钮都不会出现，用例会以"找不到按钮"失败而不是测到判据。
QVariantMap siteTask(const QString& status)
{
    QVariantMap t;
    t[QStringLiteral("task_id")] = 91115;
    t[QStringLiteral("task_no")] = QStringLiteral("TASK-00115");
    t[QStringLiteral("uav_id")] = 7;
    t[QStringLiteral("uav_no")] = QStringLiteral("UAV-007");
    t[QStringLiteral("device_id")] = 9431;
    t[QStringLiteral("route_id")] = 5;
    t[QStringLiteral("route_name")] = QStringLiteral("R-005");
    t[QStringLiteral("status")] = status;
    t[QStringLiteral("takeoff_site_id")] = 5;
    t[QStringLiteral("landing_site_id")] = 6;
    t[QStringLiteral("signed_in")] = false;
    t[QStringLiteral("checkout_state")] = QString();
    t[QStringLiteral("disposition")] = QStringLiteral("NONE");
    t[QStringLiteral("landing_state")] = QString();
    t[QStringLiteral("landing_accepted")] = false;
    t[QStringLiteral("proposed_by_name")] = QString();
    return t;
}

/// 站点视图的一张**进站**任务卡：降落机场 == `mySiteId`（与 `siteTask` 的起飞/降落方向相反）。
/// `landing_accepted` 为真时，IN_FLIGHT 卡上出现【降落】/【切换多旋翼降落】，
/// 且 `card._inboundActionable` 为真（2026-12-02 新增终止入口的可见性前提）。
QVariantMap inboundTask(const QString& status, bool landingAccepted)
{
    QVariantMap t = siteTask(status);
    t[QStringLiteral("takeoff_site_id")] = 6;
    t[QStringLiteral("landing_site_id")] = 5;
    t[QStringLiteral("landing_accepted")] = landingAccepted;
    return t;
}

/// 收集**可见**的同名项（这里用于断言"只有一颗空停按钮"：换模型后旧委托必须已销毁）。
void collectVisibleItems(QQuickItem* root, const QString& objectName, QList<QQuickItem*>& out)
{
    if (!root || !root->isVisible())
        return;
    if (root->objectName() == objectName)
        out.append(root);
    const auto children = root->childItems();
    for (auto* child : children)
        collectVisibleItems(child, objectName, out);
}

/// 按钮是否贴在它所在那一行（`actionFlow`）的**右缘**。
/// 占位项的宽度是 `width - 前面的按钮 - 本按钮 - 间距` 后向下取整 ⇒ 右缘允许差 1px。
/// `row->width() > 0` 防"行宽塌成 0 时差值为负 ⇒ 假绿"。
bool isRightAligned(QQuickItem* button)
{
    QQuickItem* row = button ? button->parentItem() : nullptr;
    if (!row || row->width() <= 0.0 || !button || button->width() <= 0.0)
        return false;
    return row->width() - (button->x() + button->width()) <= 1.01;
}

/// 调用 QML 视图里的 `_flightTerminationAvailable(task)`，保留原始返回值。
/// QML 的 JS 函数以 `(QVariant) -> QVariant` 暴露给元对象系统。
QVariant callTerminationGateRaw(QObject* view, const QVariant& task, bool* invoked)
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(view, "_flightTerminationAvailable", Q_RETURN_ARG(QVariant, ret),
                                              Q_ARG(QVariant, task));
    if (invoked)
        *invoked = ok;
    return ret;
}

bool callTerminationGate(QObject* view, const QVariant& task, bool* invoked)
{
    return callTerminationGateRaw(view, task, invoked).toBool();
}

}  // namespace

void TaskListPanelUITest::_testFlightTerminationGate()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kTaskListPanelUrl)));
    QVERIFY2(
        !component.isError(),
        qPrintable(QStringLiteral("加载 %1 失败：%2").arg(QLatin1String(kTaskListPanelUrl), component.errorString())));

    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(QStringLiteral("实例化失败：%1").arg(component.errorString())));

    QQuickItem* panelItem = qobject_cast<QQuickItem*>(panel.data());
    QVERIFY(panelItem);
    panelItem->setParentItem(_window->contentItem());
    panelItem->setWidth(520);
    panelItem->setHeight(520);

    panel->setProperty("tasks", QVariantList{monitorTask()});
    panel->setProperty("handoverById", QVariantMap{});
    panel->setProperty("nowMs", double(QDateTime::currentMSecsSinceEpoch()));
    panel->setProperty("mySiteId", -1);
    panel->setProperty("selectedTaskId", -1);
    panel->setProperty("showSiteActions", false);
    panel->setProperty("isRouteMonitor", true);

    // 等委托建出来：顺带证明这条任务确实满足按钮的出现条件（否则后面的断言测的不是判据）。
    QVERIFY2(findVisibleItem(panelItem, QStringLiteral("emergencyButton"), 3000) != nullptr,
             "监控员飞行中卡片上应当出现「应急情况处理」按钮");

    // 打开菜单：`QGCMenu` 的内容在**弹出时**才实例化，且落在独立的弹出窗口里
    // （不在面板的 item 树上）⇒ 先点按钮，再到所有顶层窗口里找菜单项。
    QVERIFY2(clickButton(QStringLiteral("emergencyButton")), "点击「应急情况处理」应能打开菜单");
    QQuickItem* termItem = nullptr;
    for (int i = 0; i < 30 && !termItem; ++i) {
        const auto windows = QGuiApplication::topLevelWindows();
        for (QWindow* window : windows) {
            auto* quickWindow = qobject_cast<QQuickWindow*>(window);
            if (!quickWindow)
                continue;
            termItem = findVisibleItem(quickWindow->contentItem(), QStringLiteral("emergencyFlightTerminationItem"), 0);
            if (termItem)
                break;
        }
        if (!termItem)
            QTest::qWait(100);
    }
    QVERIFY2(termItem, "菜单项「锁桨抛伞 / 锁桨坠机」必须存在（objectName=emergencyFlightTerminationItem）");
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("enabled").toBool(), false, TestTimeout::shortDuration());

    // 判据说"不许" ⇒ 置灰。
    panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFn(_engine, false)));
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("enabled").toBool(), false, TestTimeout::shortDuration());

    // 判据说"允许" ⇒ 可点；再翻回 false ⇒ 立刻重新置灰（绑定确实跟着注入函数走）。
    panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFn(_engine, true)));
    // 注入的必须是**可调用**函数（不是被求值后的 true）：否则 `enabled:` 绑定拿到的
    // 是布尔常量，判据根本不会被调用。
    QVERIFY2(panel->property("flightTerminationAvailable").value<QJSValue>().isCallable(),
             "flightTerminationAvailable 必须是函数，而不是求值后的布尔");
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("enabled").toBool(), true, TestTimeout::shortDuration());
    panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFn(_engine, false)));
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("enabled").toBool(), false, TestTimeout::shortDuration());

    // ‼️ `=== true` 守卫：`undefined`（QML 视为"无值" ⇒ `enabled` 退回 true）与
    //    真值型非布尔（`1`）都必须置灰。删掉守卫，这两条就是红。
    const QStringList rawReturns = {QStringLiteral("undefined"), QStringLiteral("1")};
    for (const QString& expr : rawReturns) {
        panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFnExpr(_engine, expr)));
        QTRY_COMPARE_WITH_TIMEOUT(termItem->property("enabled").toBool(), false, TestTimeout::shortDuration());
    }

    // 标签绑定同样穿过注入函数，且 `=== true`：带伞 ⇒「锁桨抛伞」，无伞/字符串 "true" ⇒
    // 「锁桨坠机」（在不可撤销动作前把物理后果说错，危险方向是"无伞显示抛伞"）。
    panel->setProperty("parachuteEquipped", QVariant::fromValue(gateFn(_engine, true)));
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("text").toString(), QStringLiteral("锁桨抛伞"),
                              TestTimeout::shortDuration());
    panel->setProperty("parachuteEquipped", QVariant::fromValue(gateFn(_engine, false)));
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("text").toString(), QStringLiteral("锁桨坠机"),
                              TestTimeout::shortDuration());
    panel->setProperty("parachuteEquipped", QVariant::fromValue(gateFnExpr(_engine, QStringLiteral("\"true\""))));
    QTRY_COMPARE_WITH_TIMEOUT(termItem->property("text").toString(), QStringLiteral("锁桨坠机"),
                              TestTimeout::shortDuration());
}

void TaskListPanelUITest::_testSiteFlightTerminationButton()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kTaskListPanelUrl)));
    QVERIFY2(
        !component.isError(),
        qPrintable(QStringLiteral("加载 %1 失败：%2").arg(QLatin1String(kTaskListPanelUrl), component.errorString())));

    QScopedPointer<QObject> panel(component.create());
    QVERIFY2(panel, qPrintable(QStringLiteral("实例化失败：%1").arg(component.errorString())));

    QQuickItem* panelItem = qobject_cast<QQuickItem*>(panel.data());
    QVERIFY(panelItem);
    panelItem->setParentItem(_window->contentItem());
    panelItem->setWidth(520);
    panelItem->setHeight(520);

    panel->setProperty("handoverById", QVariantMap{});
    panel->setProperty("nowMs", double(QDateTime::currentMSecsSinceEpoch()));
    panel->setProperty("mySiteId", 5);
    panel->setProperty("selectedTaskId", -1);
    panel->setProperty("showSiteActions", true);
    panel->setProperty("isRouteMonitor", false);
    panel->setProperty("outbound", true);
    panel->setProperty("inbound", false);
    panel->setProperty("tasks", QVariantList{siteTask(QStringLiteral("TAKEOFF"))});

    // 标签判据：先注入"带伞"的函数（与 `OpsView._parachuteEquipped` 同形）。
    panel->setProperty("parachuteEquipped",
                       QVariant::fromValue(_engine->evaluate(QStringLiteral("(function(task) { return true; })"))));

    // 第一档：TAKEOFF 出站卡 —— 卡片上是【申请切出】。
    QVERIFY2(findVisibleItem(panelItem, QStringLiteral("requestCheckoutButton"), 3000) != nullptr,
             "TAKEOFF 出站卡上应当有【申请切出】（本用例的前提状态）");
    QQuickItem* takeoffBtn = findVisibleItem(panelItem, QStringLiteral("siteFlightTerminationButton"), 3000);
    QVERIFY2(takeoffBtn, "TAKEOFF 卡（申请切出）上应当出现「锁桨抛伞 / 锁桨坠机」");
    QTRY_COMPARE(takeoffBtn->property("text").toString(), QStringLiteral("锁桨抛伞"));

    // 判据函数未注入 ⇒ 恒置灰（fail-closed：不能给操作员一个可点的"停机抛伞"入口）。
    QTRY_COMPARE_WITH_TIMEOUT(takeoffBtn->property("enabled").toBool(), false, TestTimeout::shortDuration());

    // 判据说"允许" ⇒ 可点；并且按钮贴在本行右缘（用户 2026-12-01「在任务卡片中靠右放置」）。
    panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFn(_engine, true)));
    QTRY_COMPARE_WITH_TIMEOUT(takeoffBtn->property("enabled").toBool(), true, TestTimeout::shortDuration());
    // ‼️ 用 `QTRY_*` 而不是直接断言：`Flow` 的定位发生在布局阶段，与 `enabled` 的翻转
    //    不是同一拍（2026-12-01 实测：刚翻转时三颗按钮的 x 都还是 0）。
    QTRY_VERIFY_WITH_TIMEOUT(isRightAligned(takeoffBtn), TestTimeout::shortDuration());

    // 标签跟着注入函数走（无伞 ⇒ 「锁桨坠机」）：绑定确实穿过函数调用。
    panel->setProperty("parachuteEquipped",
                       QVariant::fromValue(_engine->evaluate(QStringLiteral("(function(task) { return false; })"))));
    QTRY_COMPARE(takeoffBtn->property("text").toString(), QStringLiteral("锁桨坠机"));

    // 第二档：IN_FLIGHT 出站卡 —— 卡片上是【签出】/【回航】（点击「申请切出」后后端把任务
    // 落成 IN_FLIGHT 时的那一态）。
    panel->setProperty("tasks", QVariantList{siteTask(QStringLiteral("IN_FLIGHT"))});
    QVERIFY2(findVisibleItem(panelItem, QStringLiteral("checkoutButton"), 3000) != nullptr,
             "IN_FLIGHT 出站卡上应当有【签出】（本用例的前提状态）");
    // 旧委托销毁、新委托建成后**只应剩一颗**空停按钮（否则下面的断言可能测到旧卡片）。
    QQuickItem* inFlightBtn = nullptr;
    for (int i = 0; i < 40 && !inFlightBtn; ++i) {
        QList<QQuickItem*> buttons;
        collectVisibleItems(panelItem, QStringLiteral("siteFlightTerminationButton"), buttons);
        if (buttons.size() == 1)
            inFlightBtn = buttons.first();
        else
            QTest::qWait(100);
    }
    QVERIFY2(inFlightBtn, "IN_FLIGHT 卡（签出/回航）上应当出现「锁桨抛伞 / 锁桨坠机」");
    QTRY_COMPARE(inFlightBtn->property("enabled").toBool(), true);
    // 同样等布局阶段落定（理由见上面 TAKEOFF 那一处）。
    QTRY_VERIFY_WITH_TIMEOUT(isRightAligned(inFlightBtn), TestTimeout::shortDuration());
    QTRY_COMPARE(inFlightBtn->property("text").toString(), QStringLiteral("锁桨坠机"));

    // 站点按钮的 `=== true` 守卫：undefined ⇒ 置灰（不能退回默认可点）。
    panel->setProperty("flightTerminationAvailable",
                       QVariant::fromValue(gateFnExpr(_engine, QStringLiteral("undefined"))));
    QTRY_COMPARE_WITH_TIMEOUT(inFlightBtn->property("enabled").toBool(), false, TestTimeout::shortDuration());
    panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFn(_engine, true)));
    QTRY_COMPARE_WITH_TIMEOUT(inFlightBtn->property("enabled").toBool(), true, TestTimeout::shortDuration());

    // 字符串 "true" 不得被当成布尔（否则无伞飞机显示「锁桨抛伞」——危险方向）。
    panel->setProperty("parachuteEquipped", QVariant::fromValue(gateFnExpr(_engine, QStringLiteral("\"true\""))));
    QTRY_COMPARE(inFlightBtn->property("text").toString(), QStringLiteral("锁桨坠机"));

    // 第三档（阴性）：SCHEDULED 卡（卡片上是【起飞】）**不该**出现这颗按钮。
    // 这条同时钉住可见性判据的另一端：只有四档卡（TAKEOFF/IN_FLIGHT 出站、
    // IN_FLIGHT/LANDING 进站）有。
    panel->setProperty("tasks", QVariantList{siteTask(QStringLiteral("SCHEDULED"))});
    // 先确认新卡片真的建出来了（否则"找不到空停按钮"只是因为卡还没渲染，断言是空的）。
    QVERIFY2(findVisibleItem(panelItem, QStringLiteral("takeoffButton"), 3000) != nullptr,
             "SCHEDULED 出站卡上应当有【起飞】（本用例的阴性对照前提）");
    bool termGone = false;
    for (int i = 0; i < 20 && !termGone; ++i) {
        QList<QQuickItem*> buttons;
        collectVisibleItems(panelItem, QStringLiteral("siteFlightTerminationButton"), buttons);
        if (buttons.isEmpty())
            termGone = true;
        else
            QTest::qWait(50);
    }
    QVERIFY2(termGone, "未起飞的 SCHEDULED 卡上不应出现「锁桨抛伞 / 锁桨坠机」");

    // 第四档（2026-12-02 新增）：降落机场**签入后**的 IN_FLIGHT 进站卡——卡片上是
    // 【降落】/【切换多旋翼降落】。终止按钮的可见性判据与那两颗降落按钮同源
    // （`card._inboundActionable && status === "IN_FLIGHT"`），不是出站卡的两档。
    panel->setProperty("outbound", false);
    panel->setProperty("inbound", true);
    panel->setProperty("parachuteEquipped", QVariant::fromValue(gateFn(_engine, true)));
    panel->setProperty("flightTerminationAvailable", QVariant::fromValue(gateFn(_engine, true)));
    panel->setProperty("tasks", QVariantList{inboundTask(QStringLiteral("IN_FLIGHT"), true)});

    QQuickItem* inboundBtn = nullptr;
    for (int i = 0; i < 40 && !inboundBtn; ++i) {
        QList<QQuickItem*> buttons;
        collectVisibleItems(panelItem, QStringLiteral("siteFlightTerminationButton"), buttons);
        if (buttons.size() == 1)
            inboundBtn = buttons.first();
        else
            QTest::qWait(100);
    }
    QVERIFY2(inboundBtn, "降落机场签入后的 IN_FLIGHT 卡上应当出现「锁桨抛伞 / 锁桨坠机」");
    QTRY_COMPARE(inboundBtn->property("text").toString(), QStringLiteral("锁桨抛伞"));
    QTRY_COMPARE(inboundBtn->property("enabled").toBool(), true);
    // 位置沿用出站卡那一套（用户 2026-12-01：靠卡片右缘）。
    QTRY_VERIFY_WITH_TIMEOUT(isRightAligned(inboundBtn), TestTimeout::shortDuration());

    // 第五档：已确认【降落】的 LANDING 进站卡，但**载具不在线**（本离屏用例没有载具）。
    // 这一格验证两个互补判据的接线：终止按钮要求载具在线 ⇒ 不出现；
    // 【停泊（无遥测）】必须保留——它是失联时唯一的人工收尾入口。
    panel->setProperty("tasks", QVariantList{inboundTask(QStringLiteral("LANDING"), true)});
    QQuickItem* parkBtn = findVisibleItem(panelItem, QStringLiteral("siteParkButton"), 3000);
    QVERIFY2(parkBtn, "LANDING 进站卡上应当有【停泊（无遥测）】");
    QTRY_COMPARE(parkBtn->property("text").toString(), QStringLiteral("停泊（无遥测）"));
    bool landingTermGone = false;
    for (int i = 0; i < 20 && !landingTermGone; ++i) {
        QList<QQuickItem*> buttons;
        collectVisibleItems(panelItem, QStringLiteral("siteFlightTerminationButton"), buttons);
        if (buttons.isEmpty())
            landingTermGone = true;
        else
            QTest::qWait(50);
    }
    QVERIFY2(landingTermGone, "载具不在线时终止按钮必须让位给【停泊（无遥测）】（不得两格都藏掉）");

    // 第六档（2026-12-02 收紧）：出站 LANDING 卡（本站起飞、他站降落）无遥测时仍保留
    // 【停泊（无遥测）】；终止按钮不出现——它只给降落机场，出站卡不是降落机场卡。
    panel->setProperty("outbound", true);
    panel->setProperty("inbound", false);
    panel->setProperty("tasks", QVariantList{siteTask(QStringLiteral("LANDING"))});
    QQuickItem* outboundPark = findVisibleItem(panelItem, QStringLiteral("siteParkButton"), 3000);
    QVERIFY2(outboundPark, "出站 LANDING 卡无遥测时应当有【停泊（无遥测）】");
    QTRY_COMPARE(outboundPark->property("text").toString(), QStringLiteral("停泊（无遥测）"));
    bool outboundTermGone = false;
    for (int i = 0; i < 20 && !outboundTermGone; ++i) {
        QList<QQuickItem*> buttons;
        collectVisibleItems(panelItem, QStringLiteral("siteFlightTerminationButton"), buttons);
        if (buttons.isEmpty())
            outboundTermGone = true;
        else
            QTest::qWait(50);
    }
    QVERIFY2(outboundTermGone, "出站 LANDING 卡不应出现终止按钮（只给降落机场）");
}

void TaskListPanelUITest::_testOpsViewLoads()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    // 与 `DeviceStatusBarUITest::_testOpsShellLoads` 同一条口径：单独实例化视图时
    // **没有宿主的上下文**（AuthController 未登录、没有载具、`opsShell` 的若干注入槽
    // 未展开），这些绑定会连锁抛 `TypeError: … of undefined` —— 那是"少了宿主"的必然
    // 噪声，不是视图本身坏了 ⇒ 只在本格吞掉这一种；类型不存在 / 属性不存在的加载错误
    // （`… is not a type` / `Cannot assign to non-existent property`）仍会让本格变红。
    ignoreLogMessage(
        "default", QtWarningMsg,
        QRegularExpression(QStringLiteral("TypeError: (Value is undefined and could not be converted to an object"
                                          "|Cannot read property .* of undefined)")));

    static const char* kOpsViewUrl = "qrc:/qml/QGroundControl/OpsView/OpsView.qml";
    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kOpsViewUrl)));
    QVERIFY2(!component.isError(),
             qPrintable(QStringLiteral("加载 %1 失败：%2").arg(QLatin1String(kOpsViewUrl), component.errorString())));

    QScopedPointer<QObject> view(component.create());
    QVERIFY2(view, qPrintable(QStringLiteral("实例化失败：%1").arg(component.errorString())));

    // 判据本体也要真的执行一遍（只验加载抓不到 `return true` 这类回归）：
    // 未找到任务 / 非 TAKEOFF、IN_FLIGHT、LANDING / 无载具 ⇒ 一律 false（fail-closed）。
    // ‼️ 状态白名单本身的判别力在 `tst_OpsCommon.qml` 的
    //    `test_flightTerminationStatusAllowed_threeStates`（无载具时新旧实现都返回 false，
    //    这里的负例区分不了 LANDING 是否被放行）。
    bool invoked = false;
    view->setProperty("_tasks", QVariantList{});
    QVERIFY2(!callTerminationGate(view.data(), QVariant(), &invoked), "空 task 必须判不可用");
    QVERIFY2(invoked, "OpsView._flightTerminationAvailable 方法不存在或签名变了");

    QVariantMap completed = siteTask(QStringLiteral("COMPLETED"));
    view->setProperty("_tasks", QVariantList{completed});
    QVERIFY2(!callTerminationGate(view.data(), completed, &invoked), "COMPLETED 必须判不可用");
    QVERIFY(invoked);

    QVariantMap inFlight = siteTask(QStringLiteral("IN_FLIGHT"));
    view->setProperty("_tasks", QVariantList{inFlight});
    QVERIFY2(!callTerminationGate(view.data(), inFlight, &invoked), "无载具时必须判不可用");
    QVERIFY(invoked);

    // TAKEOFF 也是站点视图的合法档（卡片上有按钮）⇒ 判据必须放行到「查载具」这一步，
    // 而不是在状态上提前 return。无载具时仍然 false。
    QVariantMap takeoff = siteTask(QStringLiteral("TAKEOFF"));
    view->setProperty("_tasks", QVariantList{takeoff});
    QVERIFY2(!callTerminationGate(view.data(), takeoff, &invoked), "TAKEOFF 无载具时判不可用");
    QVERIFY(invoked);

    // LANDING 也是 2026-12-02 新增的合法档：先过状态闸、再在"查载具"处返回 false。
    QVariantMap landing = siteTask(QStringLiteral("LANDING"));
    view->setProperty("_tasks", QVariantList{landing});
    QVERIFY2(!callTerminationGate(view.data(), landing, &invoked), "LANDING 无载具时判不可用");
    QVERIFY(invoked);

    // 写库在途（10s 窗口）：置灰，防止二次确认落到静默 return 上。
    view->setProperty("_terminationRequestPending", true);
    QVERIFY2(!callTerminationGate(view.data(), inFlight, &invoked), "写库在途时必须置灰");
    QVERIFY(invoked);
    view->setProperty("_terminationRequestPending", false);

    // ‼️ 返回类型必须是 Bool：QML 的 `undefined` 会让 `enabled` 退回默认 true
    // （本仓踩过的坑）。`toBool()` 分不出 undefined 与 false，故这里看原始类型。
    const QVariant raw = callTerminationGateRaw(view.data(), inFlight, &invoked);
    QVERIFY(invoked);
    QVERIFY2(raw.typeId() == QMetaType::Bool,
             qPrintable(QStringLiteral("判据返回类型 = %1，必须是 Bool").arg(raw.typeName())));
}

void TaskListPanelUITest::_testRomViewLoads()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    // 与 `_testOpsViewLoads` 同口径：单独实例化时缺宿主上下文，吞掉"of undefined"噪声。
    ignoreLogMessage(
        "default", QtWarningMsg,
        QRegularExpression(QStringLiteral("TypeError: (Value is undefined and could not be converted to an object"
                                          "|Cannot read property .* of undefined)")));

    static const char* kRomViewUrl = "qrc:/qml/QGroundControl/OpsView/RomView.qml";
    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kRomViewUrl)));
    QVERIFY2(!component.isError(),
             qPrintable(QStringLiteral("加载 %1 失败：%2").arg(QLatin1String(kRomViewUrl), component.errorString())));

    QScopedPointer<QObject> view(component.create());
    QVERIFY2(view, qPrintable(QStringLiteral("实例化失败：%1").arg(component.errorString())));

    // 判据本体必须真的执行：只验「能加载」的话，把 `_flightTerminationAvailable` 写成
    // `return true`（或删掉 RomView 的判断分支）仍然全绿。这里与 OpsView 同口径补负例。
    bool invoked = false;
    view->setProperty("_routeTasks", QVariantList{});
    QVERIFY2(!callTerminationGate(view.data(), QVariant(), &invoked), "空 task 必须判不可用");
    QVERIFY2(invoked, "RomView._flightTerminationAvailable 方法不存在或签名变了");

    QVariantMap completed = siteTask(QStringLiteral("COMPLETED"));
    view->setProperty("_routeTasks", QVariantList{completed});
    QVERIFY2(!callTerminationGate(view.data(), completed, &invoked), "COMPLETED 必须判不可用");
    QVERIFY(invoked);

    QVariantMap inFlight = siteTask(QStringLiteral("IN_FLIGHT"));
    view->setProperty("_routeTasks", QVariantList{inFlight});
    QVERIFY2(!callTerminationGate(view.data(), inFlight, &invoked), "无载具时必须判不可用");
    QVERIFY(invoked);

    // 写库在途时置灰。
    view->setProperty("_terminationRequestPending", true);
    QVERIFY2(!callTerminationGate(view.data(), inFlight, &invoked), "写库在途时必须置灰");
    QVERIFY(invoked);
    view->setProperty("_terminationRequestPending", false);

    // 返回类型必须是 Bool（undefined 会让 `enabled` 退回 true）。
    const QVariant raw = callTerminationGateRaw(view.data(), inFlight, &invoked);
    QVERIFY(invoked);
    QVERIFY2(raw.typeId() == QMetaType::Bool,
             qPrintable(QStringLiteral("判据返回类型 = %1，必须是 Bool").arg(raw.typeName())));
}
