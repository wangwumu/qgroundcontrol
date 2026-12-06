#include "TopLevelViewsTest.h"

#include <QtCore/QMetaObject>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>
#include <functional>

#include "AuthController.h"

UT_REGISTER_TEST(TopLevelViewsTest, TestLabel::Integration)

// This test assumes Advanced UI mode is enabled (the default). All views including
// Analyze are expected to be visible.

void TopLevelViewsTest::_testNavigateViews()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    QVERIFY2(findVisibleItem(_rootItem, QStringLiteral("toolbar_qgcLogo")), "Q logo button not found");

    // Navigate to a view and verify which main panels become visible
    auto navigateAndVerify = [this](const QString& view, bool expectFlyView, bool expectPlanView,
                                    bool expectToolDrawer) {
        const QString buttonName = QStringLiteral("toolbar_view") + view;
        QVERIFY2(clickToolSelectDropdownButton(buttonName),
                 qPrintable(QStringLiteral("Failed to navigate to %1").arg(view)));

        const int flyTimeout = expectFlyView ? 1000 : 0;
        const int planTimeout = expectPlanView ? 1000 : 0;
        const int drawerTimeout = expectToolDrawer ? 1000 : 0;
        QVERIFY2((findVisibleItem(_rootItem, QStringLiteral("mainView_fly"), flyTimeout) != nullptr) == expectFlyView,
                 qPrintable(QStringLiteral("mainView_fly visibility wrong after switching to %1").arg(view)));
        QVERIFY2(
            (findVisibleItem(_rootItem, QStringLiteral("mainView_plan"), planTimeout) != nullptr) == expectPlanView,
            qPrintable(QStringLiteral("mainView_plan visibility wrong after switching to %1").arg(view)));
        QVERIFY2((findVisibleItem(_rootItem, QStringLiteral("mainView_toolDrawer"), drawerTimeout) != nullptr) ==
                     expectToolDrawer,
                 qPrintable(QStringLiteral("mainView_toolDrawer visibility wrong after switching to %1").arg(view)));
        QTest::qWait(_viewDelay);
    };

    //                      view name      flyView  planView  toolDrawer
    navigateAndVerify(QStringLiteral("Fly"), true, false, false);
    navigateAndVerify(QStringLiteral("Plan"), false, true, false);
    navigateAndVerify(QStringLiteral("Configure"), false, true, true);
    navigateAndVerify(QStringLiteral("Analyze"), false, true, true);
    navigateAndVerify(QStringLiteral("Settings"), false, true, true);

    // Navigate through settings pages that are unconditionally visible
    {
        navigateAndVerify(QStringLiteral("Settings"), false, true, true);

        const QStringList settingsPages = {
            QStringLiteral("General"),        QStringLiteral("Fly View"),   QStringLiteral("Plan View"),
            QStringLiteral("ADSB Server"),    QStringLiteral("Comm Links"), QStringLiteral("App Logging"),
            QStringLiteral("App Log Viewer"), QStringLiteral("Maps"),       QStringLiteral("Remote ID"),
            QStringLiteral("Telemetry"),      QStringLiteral("Video"),      QStringLiteral("Help"),
        };

        for (const QString& page : settingsPages) {
            const QString buttonName = QStringLiteral("settingsButton_") + page;

            QQuickItem* btn = findVisibleItem(_rootItem, buttonName);
            QVERIFY2(btn, qPrintable(QStringLiteral("Settings page button not found: %1").arg(buttonName)));

            scrollIntoView(btn, QStringLiteral("settings_buttonList"));

            const QPointF center = btn->mapToScene(QPointF(btn->width() / 2, btn->height() / 2));
            QTest::mouseClick(_window, Qt::LeftButton, Qt::NoModifier, center.toPoint());
            QTest::qWait(_pageDelay);

            const QString expectedObjectName = QStringLiteral("settingsPage_") + QString(page).remove(' ');
            QVERIFY2(findVisibleItem(_rootItem, expectedObjectName),
                     qPrintable(QStringLiteral("Settings page objectName not found: %1").arg(expectedObjectName)));
        }
    }

    stopUI();
}

void TopLevelViewsTest::_testFlyMenuReturnsToOriginView()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    // QQuickItem 的视觉子项不是 QObject 父子关系，且这里要查隐藏视图，
    // 不能复用只搜“可见项”的 findVisibleItem()。
    std::function<QQuickItem*(QQuickItem*, const QString&)> findItem =
        [&findItem](QQuickItem* item, const QString& objectName) -> QQuickItem* {
        if (!item) {
            return nullptr;
        }
        if (item->objectName() == objectName) {
            return item;
        }
        for (QQuickItem* child : item->childItems()) {
            if (QQuickItem* found = findItem(child, objectName)) {
                return found;
            }
        }
        return nullptr;
    };

    QQuickItem* flyView = findItem(_rootItem, QStringLiteral("mainView_fly"));
    QQuickItem* opsView = findItem(_rootItem, QStringLiteral("mainView_ops"));
    QQuickItem* romView = findItem(_rootItem, QStringLiteral("mainView_rom"));
    QVERIFY2(flyView && opsView && romView, "Top-level views not found");

    // 从 OpsView 打开 logo 菜单 → Fly：应留在 OpsView。
    opsView->setVisible(true);
    flyView->setVisible(false);
    romView->setVisible(false);
    QVERIFY2(clickToolSelectDropdownButton(QStringLiteral("toolbar_viewFly")), "Failed to click Fly from OpsView");
    QTest::qWait(_viewDelay);
    QVERIFY2(opsView->isVisible(), "Fly from OpsView did not return to OpsView");
    QVERIFY2(!flyView->isVisible(), "Fly from OpsView switched to FlyView");

    // 工具页只是覆盖层：从 OpsView 打开设备状态页后再点 Fly，仍应回 OpsView。
    QVERIFY2(QMetaObject::invokeMethod(_window, "showDeviceStatusPage"), "Failed to open device status page");
    QTest::qWait(_viewDelay);
    QVERIFY2(findVisibleItem(_rootItem, QStringLiteral("mainView_toolDrawer")), "Tool drawer did not open");
    QVERIFY2(clickToolSelectDropdownButton(QStringLiteral("toolbar_viewFly")),
             "Failed to click Fly from OpsView tool page");
    QTest::qWait(_viewDelay);
    QVERIFY2(opsView->isVisible(), "Fly from OpsView tool page did not return to OpsView");
    QVERIFY2(!flyView->isVisible(), "Fly from OpsView tool page switched to FlyView");
    QVERIFY2(!findVisibleItem(_rootItem, QStringLiteral("mainView_toolDrawer"), 0), "Tool drawer stayed open");

    // 从 RomView 打开 logo 菜单 → Fly：应留在 RomView。
    romView->setVisible(true);
    opsView->setVisible(false);
    QVERIFY2(clickToolSelectDropdownButton(QStringLiteral("toolbar_viewFly")), "Failed to click Fly from RomView");
    QTest::qWait(_viewDelay);
    QVERIFY2(romView->isVisible(), "Fly from RomView did not return to RomView");
    QVERIFY2(!flyView->isVisible(), "Fly from RomView switched to FlyView");

    // 从 FlyView 打开 logo 菜单 → Fly：仍回 FlyView。
    flyView->setVisible(true);
    romView->setVisible(false);
    QVERIFY2(clickToolSelectDropdownButton(QStringLiteral("toolbar_viewFly")), "Failed to click Fly from FlyView");
    QTest::qWait(_viewDelay);
    QVERIFY2(flyView->isVisible(), "Fly from FlyView did not return to FlyView");
    QVERIFY2(!opsView->isVisible(), "Fly from FlyView switched to OpsView");
    QVERIFY2(!romView->isVisible(), "Fly from FlyView switched to RomView");

    stopUI();
}

void TopLevelViewsTest::_testHandoverDialogFlow()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    QVERIFY2(AuthController::instance(), "AuthController singleton missing");

    QVERIFY2(QMetaObject::invokeMethod(_window, "openHandoverDialog"), "Failed to open handover dialog");
    QVERIFY2(waitForDialog(QStringLiteral("交接班")), "First handover dialog did not open");

    // 第一步验证通过 → 关闭当前框，打开接收人框。
    QVERIFY2(QMetaObject::invokeMethod(AuthController::instance(), "currentPasswordVerified"),
             "Failed to emit currentPasswordVerified");
    QVERIFY2(waitForDialog(QStringLiteral("接收人")), "Receiver dialog did not open after verification");

    // 交接完成 → 接收人框关闭（真实网络路径由后端 handler 测试覆盖）。
    QVERIFY2(QMetaObject::invokeMethod(AuthController::instance(), "handoverCompleted",
                                       Q_ARG(QString, QStringLiteral("receiver"))),
             "Failed to emit handoverCompleted");
    QTRY_VERIFY_WITH_TIMEOUT(!dialogVisible(QStringLiteral("接收人")), 3000);

    stopUI();
}
