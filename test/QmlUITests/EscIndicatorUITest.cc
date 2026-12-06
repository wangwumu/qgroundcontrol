#include "EscIndicatorUITest.h"

#include "QmlObjectListModel.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QList>
#include <QtCore/QMetaObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QUrl>
#include <QtCore/QVariantMap>
#include <QtGui/QColor>
#include <QtQml/QQmlApplicationEngine>
#include <QtQml/QQmlComponent>
#include <QtQml/QQmlEngine>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>

UT_REGISTER_TEST(EscIndicatorUITest, TestLabel::Integration)

static const char* kEscIndicatorUrl = "qrc:/qml/QGroundControl/Toolbar/EscIndicator.qml";

namespace {

/// 设备状态行里 `EscIndicator` 实际读的键：code=8，statusCode 决定颜色/文案。
QVariantMap escRow(int statusCode, const QString& statusText = QStringLiteral("测试"))
{
    QVariantMap row;
    row[QStringLiteral("code")] = 8;
    row[QStringLiteral("key")] = QStringLiteral("esc");
    row[QStringLiteral("name")] = QStringLiteral("电调");
    row[QStringLiteral("statusCode")] = statusCode;
    row[QStringLiteral("statusText")] = statusText;
    row[QStringLiteral("statusLevel")] = QStringLiteral("ok");
    row[QStringLiteral("records")] = QVariantList();
    row[QStringLiteral("recordCount")] = 0;
    return row;
}

/// GPS/电池图标用例共用的设备状态行（code=5/6，statusCode 决定颜色）。
QVariantMap classRow(int code, int statusCode)
{
    QVariantMap row;
    row[QStringLiteral("code")] = code;
    row[QStringLiteral("key")] = QStringLiteral("test");
    row[QStringLiteral("name")] = QStringLiteral("测试");
    row[QStringLiteral("statusCode")] = statusCode;
    row[QStringLiteral("statusText")] = QStringLiteral("测试");
    row[QStringLiteral("statusLevel")] = QStringLiteral("ok");
    row[QStringLiteral("records")] = QVariantList();
    row[QStringLiteral("recordCount")] = 0;
    return row;
}

/// GPS/电池图标用例的最小载具：`deviceStatus` 的清单/行可在用例里改；
/// `gps` 满足 `VehicleGPSIndicator` 的 showIndicator 与数值绑定；`batteries`
/// 由电池用例塞入 `QmlObjectListModel`（委托要 `object` 角色）。
QObject* makeFakeToolbarVehicle(QQmlEngine* engine, QScopedPointer<QObject>* holder)
{
    QQmlComponent component(engine);
    component.setData(QByteArrayLiteral(
                          "import QtQuick\n"
                          "QtObject {\n"
                          "    property QtObject gps: QtObject {\n"
                          "        property bool telemetryAvailable: true\n"
                          "        property QtObject count: QtObject {\n"
                          "            property int value: 12\n"
                          "            property string valueString: \"12\"\n"
                          "        }\n"
                          "        property QtObject hdop: QtObject { property real value: 0.9 }\n"
                          "    }\n"
                          "    property QtObject deviceStatus: QtObject {\n"
                          "        property bool manifestConfigured: true\n"
                          "        property var devices: []\n"
                          "        property int integrityStatus: -1\n"
                          "        signal classQueryFinished(int code, bool ok)\n"
                          "        function queryDeviceClass(code) {}\n"
                          "    }\n"
                          "    property var batteries: null\n"
                          "}\n"),
                      QUrl(QStringLiteral("qrc:/test/FakeToolbarVehicle.qml")));
    if (component.isError()) {
        qWarning() << component.errorString();
        return nullptr;
    }
    holder->reset(component.create());
    return holder->data();
}

/// 委托里的 `objectName` 在宿主侧 `findChild` 找不到（QQmlDelegateModel 的
/// QObject 父子关系不在视觉树里，2026-12-01 已踩过）；从 `Repeater.itemAt(i)`
/// 取委托本体。返回的是委托根（本案是 `Loader`）。
QQuickItem* repeaterDelegate(QQuickItem* root, int index)
{
    auto findRepeater = [](auto&& self, QQuickItem* node) -> QQuickItem* {
        if (QString::fromLatin1(node->metaObject()->className()).startsWith(QStringLiteral("QQuickRepeater"))) {
            return node;
        }
        for (QQuickItem* child : node->childItems()) {
            if (QQuickItem* found = self(self, child)) {
                return found;
            }
        }
        return nullptr;
    };

    QQuickItem* repeater = findRepeater(findRepeater, root);
    if (!repeater) {
        return nullptr;
    }
    QQuickItem* delegate = nullptr;
    if (!QMetaObject::invokeMethod(repeater, "itemAt", Q_RETURN_ARG(QQuickItem*, delegate), Q_ARG(int, index))) {
        return nullptr;
    }
    return delegate;
}

QVariant callQml(QObject* obj, const char* fn)
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(obj, fn, Q_RETURN_ARG(QVariant, ret));
    return ok ? ret : QVariant();
}

/// `EscIndicator.qml` 里的 `qsTr("OK")` 在中文环境会译成「确定」；测试必须按
/// 同一个翻译上下文比较，否则测的是语言而不是映射。
QString trEsc(const char* text)
{
    return QCoreApplication::translate("EscIndicator", text);
}

/// 每个用例重建替身并重新赋 `_activeVehicle`：替身属性是 CONSTANT，
/// 靠这一次赋值让 `_escRow` 绑定重新求值。替身挂在指示器下，随它一起销毁。
QQuickItem* makeIndicator(QQmlEngine* engine, QQuickWindow* window, QScopedPointer<QObject>* holder)
{
    QQmlComponent component(engine, QUrl(QString::fromLatin1(kEscIndicatorUrl)));
    if (component.isError()) {
        qWarning() << component.errorString();
        return nullptr;
    }
    // ‼️ 在**组件完成之前**给 `parent`：`anchors.top/bottom: parent.top/bottom`
    // 会在创建期求值，先 create() 再 setParentItem() 会抛「Cannot read property
    // 'top' of null」并让严格模式把首个用例判红（2026-12-06 实测）。
    holder->reset(component.createWithInitialProperties(
        {{QStringLiteral("parent"), QVariant::fromValue(static_cast<QQuickItem*>(window->contentItem()))}}));
    QQuickItem* item = qobject_cast<QQuickItem*>(holder->data());
    if (!item) {
        qWarning() << component.errorString();
        return nullptr;
    }
    item->setHeight(40);
    return item;
}

/// 重新赋 `vehicle`（指示器对外输入）：替身属性是 CONSTANT，靠这一次赋值让
/// `_escRow` 绑定重新求值。返回 `false` ⇒ 指示器没有 `vehicle` 属性（注入链断开）。
bool setVehicle(QObject* indicator, QQuickItem* indicatorItem, bool manifestConfigured, const QVariantList& rows,
                int escCount, EscIndicatorFakeDeviceStatus** outManager = nullptr)
{
    auto* deviceStatus = new EscIndicatorFakeDeviceStatus(manifestConfigured, rows, indicatorItem);
    if (outManager) {
        *outManager = deviceStatus;
    }
    auto* escs = new EscIndicatorFakeEscs(escCount, indicatorItem);
    auto* vehicle = new EscIndicatorFakeVehicle(deviceStatus, escs, indicatorItem);
    return indicator->setProperty("vehicle", QVariant::fromValue(static_cast<QObject*>(vehicle)));
}

/// `DeviceClassDialog` 从 `shell` 读的五个几何属性（`OpsCommon.panelDialog*` 的输入）。
/// 必须是 Item：弹框会把 `parent` 绑到它上面。窗口 1000×700、右栏 280、两侧内缩 8
/// ⇒ 期望 x = 1000 − 280 + 8 = 728、宽 = 280 − 8 − 8 = 264。
QQuickItem* makeFakeShell(QQmlEngine* engine, QQuickWindow* window, QScopedPointer<QObject>* holder)
{
    QQmlComponent component(engine);
    component.setData(QByteArrayLiteral(
                          "import QtQuick\n"
                          "Item {\n"
                          "    property real rightPanelWidth: 280\n"
                          "    property real dialogLeftGap: 8\n"
                          "    property real dialogRightGap: 8\n"
                          "}\n"),
                      QUrl(QStringLiteral("qrc:/test/FakeOpsShell.qml")));
    if (component.isError()) {
        qWarning() << component.errorString();
        return nullptr;
    }
    holder->reset(component.create());
    auto* item = qobject_cast<QQuickItem*>(holder->data());
    if (!item) {
        qWarning() << component.errorString();
        return nullptr;
    }
    item->setParentItem(window->contentItem());
    item->setWidth(1000);
    item->setHeight(700);
    return item;
}

}  // namespace

void EscIndicatorUITest::_testEscRowColorAndText()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> indicator;
    QQuickItem* item = makeIndicator(_engine, _window, &indicator);
    QVERIFY(item);

    // 与 DeviceStatusBar 同一判据：111 绿 / 101 蓝 / 011 黄 / 001 红。
    struct Case
    {
        int statusCode;
        const char* paletteColor;
        const char* text;
    };

    // 文案不在这里映射：`_statusText()` 必须原样返回设备状态行的 `statusText`
    // （`DeviceStatusManager::statusText` 的中文输出），避免第二套英文/翻译混排。
    static const Case kCases[] = {
        {7, "colorGreen", "正常"},
        {5, "colorBlue", "严重降级"},
        {3, "colorYellow", "预警"},
        {1, "colorRed", "故障/不可用"},
    };

    QQmlComponent paletteComponent(_engine);
    paletteComponent.setData(QByteArrayLiteral("import QGroundControl\nQGCPalette { }"),
                             QUrl(QStringLiteral("qrc:/test/EscPaletteProbe.qml")));
    QVERIFY2(!paletteComponent.isError(), qPrintable(paletteComponent.errorString()));
    QScopedPointer<QObject> palette(paletteComponent.create());
    QVERIFY(palette);

    auto* countLabel = item->findChild<QQuickItem*>(QStringLiteral("escCountLabel"));
    auto* statusLabel = item->findChild<QQuickItem*>(QStringLiteral("escStatusLabel"));
    auto* icon = item->findChild<QQuickItem*>(QStringLiteral("escIcon"));
    QVERIFY2(countLabel, "计数标签不存在");
    QVERIFY2(statusLabel, "状态标签不存在");
    QVERIFY2(icon, "螺旋桨图标不存在");

    for (const Case& c : kCases) {
        QVERIFY2(setVehicle(indicator.data(), item, true, {escRow(c.statusCode, trEsc(c.text))}, 0),
                 "EscIndicator 没有 vehicle 属性");
        QTRY_VERIFY_WITH_TIMEOUT(indicator->property("showIndicator").toBool(), TestTimeout::shortDuration());
        QTRY_COMPARE_WITH_TIMEOUT(callQml(indicator.data(), "_statusText").toString(), trEsc(c.text),
                                  TestTimeout::shortDuration());
        QCOMPARE(callQml(indicator.data(), "getEscStatusColor").value<QColor>(),
                 palette->property(c.paletteColor).value<QColor>());
        QCOMPARE(statusLabel->property("text").toString(), trEsc(c.text));
        // 方案 §4.7：**图标颜色**也要跟 008 的 3-bit 状态走（不只是文字）。
        QCOMPARE(icon->property("color").value<QColor>(), palette->property(c.paletteColor).value<QColor>());
        // `_escRow` 存在时不得显示旧 ESC 台数（裁流后恒为 0）。
        QVERIFY(!countLabel->property("visible").toBool());
    }
}

void EscIndicatorUITest::_testNoZeroOkWhenEscStreamEmpty()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> indicator;
    QQuickItem* item = makeIndicator(_engine, _window, &indicator);
    QVERIFY(item);

    // 008 正常、ESC 流为空：旧逻辑会得到「0 OK」。
    QVERIFY2(setVehicle(indicator.data(), item, true, {escRow(7)}, 0), "EscIndicator 没有 vehicle 属性");
    QTRY_VERIFY_WITH_TIMEOUT(indicator->property("showIndicator").toBool(), TestTimeout::shortDuration());

    auto* countLabel = item->findChild<QQuickItem*>(QStringLiteral("escCountLabel"));
    auto* statusLabel = item->findChild<QQuickItem*>(QStringLiteral("escStatusLabel"));
    QVERIFY(countLabel);
    QVERIFY(statusLabel);
    QVERIFY2(!countLabel->property("visible").toBool(), "ESC 流为空时仍显示了台数（会得到「0 OK」）");
    // 文案来自行的 `statusText`（本夹具为「测试」），不是 `_onlineMotorCount` 拼出的「0 OK」。
    QCOMPARE(statusLabel->property("text").toString(), QStringLiteral("测试"));
    QVERIFY2(!statusLabel->property("text").toString().contains(QStringLiteral("0")), "状态文案里出现了 0");
}

void EscIndicatorUITest::_testBatteryAndGpsIndicatorsLoad()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    // 工具栏＝「选中无人机」的唯一数据面（OpsShell 注入 `vehicle`）：清单里的每个
    // 遥测指示器都必须声明 `vehicle`，否则多机同屏时它自己退回 activeVehicle。
    // `JoystickIndicator` 不在列：摇杆是地面站外设，不属于某架飞机。
    const QList<QString> urls = {
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/BatteryIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/GPSIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/VehicleGPSIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/GPSResilienceIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/TelemetryRSSIIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/RCRSSIIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/RemoteIDIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/GimbalIndicator.qml"),
        QStringLiteral("qrc:/qml/QGroundControl/Toolbar/GCSControlIndicator.qml"),
    };
    for (const QString& url : urls) {
        QQmlComponent component(_engine, QUrl(url));
        QVERIFY2(!component.isError(),
                 qPrintable(QStringLiteral("加载 %1 失败：%2").arg(url, component.errorString())));
        QScopedPointer<QObject> indicator(component.create());
        QVERIFY2(indicator, qPrintable(QStringLiteral("实例化 %1 失败：%2").arg(url, component.errorString())));
        QQuickItem* item = qobject_cast<QQuickItem*>(indicator.data());
        QVERIFY(item);
        // OpsShell 靠注入 `vehicle` 让指示器跟随「选中任务的载具」；没有该属性就注入不进来。
        QVERIFY2(indicator->property("vehicle").isValid(),
                 qPrintable(QStringLiteral("%1 没有 vehicle 属性").arg(url)));
        item->setParentItem(_window->contentItem());
        item->setHeight(40);
    }
}

void EscIndicatorUITest::_testFallbackWhenManifestMissing()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> indicator;
    QQuickItem* item = makeIndicator(_engine, _window, &indicator);
    QVERIFY(item);

    // 先证明同一行在「清单已配置」时确实被认出来（否则下面的空判据可能只是因为没求值）。
    QVERIFY2(setVehicle(indicator.data(), item, true, {escRow(7)}, 0), "EscIndicator 没有 vehicle 属性");
    QTRY_COMPARE_WITH_TIMEOUT(indicator->property("_escRow").toMap().value(QStringLiteral("code")).toInt(), 8,
                              TestTimeout::shortDuration());

    // manifest 未配置 + ESC 流为空：回退旧路径，不显示图标、不报故障色。
    QVERIFY2(setVehicle(indicator.data(), item, false, {escRow(7)}, 0), "EscIndicator 没有 vehicle 属性");
    QTRY_VERIFY_WITH_TIMEOUT(indicator->property("_escRow").toMap().isEmpty(), TestTimeout::shortDuration());
    QVERIFY(!indicator->property("showIndicator").toBool());

    auto* countLabel = item->findChild<QQuickItem*>(QStringLiteral("escCountLabel"));
    QVERIFY(countLabel);
    // 回退路径保留旧台数显示（此处为 0，但图标整体由 showIndicator=false 隐藏）。
    QVERIFY(countLabel->property("visible").toBool());
    QCOMPARE(callQml(indicator.data(), "_statusText").toString(), trEsc("OK"));

    // 回退路径（无 008 行）图标保持原来的文字色，不冒充状态色。
    QQmlComponent paletteComponent(_engine);
    paletteComponent.setData(QByteArrayLiteral("import QGroundControl\nQGCPalette { }"),
                             QUrl(QStringLiteral("qrc:/test/EscPaletteProbe2.qml")));
    QVERIFY2(!paletteComponent.isError(), qPrintable(paletteComponent.errorString()));
    QScopedPointer<QObject> palette(paletteComponent.create());
    QVERIFY(palette);
    auto* icon = item->findChild<QQuickItem*>(QStringLiteral("escIcon"));
    QVERIFY(icon);
    QCOMPARE(icon->property("color").value<QColor>(), palette->property("text").value<QColor>());
}

void EscIndicatorUITest::_testDialogFitsWindowAndCloses()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    // `QGCFlickable` 创建滚动指示条时 `qgcPal.text` 尚未就绪，离屏测试必出一条
    // TypeError；这是既有控件的测试夹具噪声，与本弹框的几何无关，窄匹配吞掉。
    ignoreLogMessage("default", QtWarningMsg, QRegularExpression(QStringLiteral("QGCFlickable\\.qml:14: TypeError")));

    // 工具栏图标不在 OpsShell 右栏内：`shell` 为空，弹框挂窗口级 parent。
    // 第一次查询先返回一条短记录，让弹框按小高度居中打开。
    EscIndicatorFakeDeviceStatus manager(true, {escRow(7)});
    QQmlComponent component(_engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/OpsView/DeviceClassDialog.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> dialog(component.create());
    QVERIFY2(dialog, qPrintable(component.errorString()));

    QQuickItem* contentItem = _window->contentItem();
    QVERIFY(contentItem);
    dialog->setProperty("parent", QVariant::fromValue(contentItem));
    dialog->setProperty("manager", QVariant::fromValue(static_cast<QObject*>(&manager)));

    QVERIFY(QMetaObject::invokeMethod(dialog.data(), "openFor", Q_ARG(QVariant, 8)));
    manager.classQueryFinished(8, true);
    QTRY_VERIFY_WITH_TIMEOUT(dialog->property("opened").toBool(), TestTimeout::shortDuration());
    QTRY_VERIFY_WITH_TIMEOUT(dialog->property("height").toReal() > 0, TestTimeout::shortDuration());

    // 打开后高度变化（重复查询返回更多记录，或记录区展开）时，`onAboutToShow`
    // 不会再来一次；`y` 必须跟着重算。这里直接把高度改成接近窗口高，等价于
    // 「记录区把弹框撑高」——若定位只做一次，旧 `y` 会把底部推出窗口。
    const qreal tallHeight = contentItem->height() - 30;
    dialog->setProperty("height", tallHeight);
    QTRY_VERIFY_WITH_TIMEOUT(dialog->property("height").toReal() >= tallHeight - 1, TestTimeout::shortDuration());
    QTRY_VERIFY_WITH_TIMEOUT(
        dialog->property("y").toReal() >= 0 &&
            dialog->property("y").toReal() + dialog->property("height").toReal() <= contentItem->height() + 1,
        TestTimeout::longDuration());

    // 关闭路径：工具栏路径没有 shell 的「取消」按钮兜底，`close()` 必须真能关掉。
    QVERIFY(QMetaObject::invokeMethod(dialog.data(), "close"));
    QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("opened").toBool(), TestTimeout::shortDuration());
}

void EscIndicatorUITest::_testDialogAlignsToRightPanelWhenShellProvided()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    // 同 `_testDialogFitsWindowAndCloses`：QGCFlickable 创建滚动指示条时的夹具噪声。
    ignoreLogMessage("default", QtWarningMsg, QRegularExpression(QStringLiteral("QGCFlickable\\.qml:14: TypeError")));

    QScopedPointer<QObject> shellHolder;
    QQuickItem* shell = makeFakeShell(_engine, _window, &shellHolder);
    QVERIFY(shell);

    QScopedPointer<QObject> indicator;
    QQuickItem* item = makeIndicator(_engine, _window, &indicator);
    QVERIFY(item);

    EscIndicatorFakeDeviceStatus* manager = nullptr;
    QVERIFY2(setVehicle(indicator.data(), item, true, {escRow(7)}, 0, &manager),
             "EscIndicator 没有 vehicle 属性");
    QVERIFY(manager);

    // 先取弹框句柄：注入 shell 后弹框会重挂到 shell 上，不再是图标项的 QObject 子项。
    auto* dialog = item->findChild<QObject*>(QStringLiteral("deviceClassDialog"));
    QVERIFY2(dialog, "找不到 DeviceClassDialog");

    QVERIFY2(indicator->setProperty("dialogShell", QVariant::fromValue(shellHolder.data())),
             "EscIndicator 没有 dialogShell 属性，工具栏宿主注入链路不存在");
    QTRY_COMPARE_WITH_TIMEOUT(dialog->property("shell").value<QObject*>(), shellHolder.data(),
                              TestTimeout::shortDuration());
    QCOMPARE(dialog->property("parent").value<QObject*>(), shellHolder.data());

    QVERIFY(QMetaObject::invokeMethod(dialog, "openFor", Q_ARG(QVariant, 8)));
    manager->classQueryFinished(8, true);
    QTRY_VERIFY_WITH_TIMEOUT(dialog->property("opened").toBool(), TestTimeout::shortDuration());

    // 与设备状态条红绿灯查询窗同一算法（`OpsCommon.panelDialogX/Width`）：
    // span = min(280, 1000×0.95) = 280 ⇒ x = 1000 − 280 + 8、宽 = 280 − 8 − 8。
    QTRY_COMPARE_WITH_TIMEOUT(dialog->property("x").toReal(), 728.0, TestTimeout::shortDuration());
    QTRY_COMPARE_WITH_TIMEOUT(dialog->property("width").toReal(), 264.0, TestTimeout::shortDuration());
    QTRY_COMPARE_WITH_TIMEOUT(dialog->property("y").toReal(),
                              qRound((700.0 - dialog->property("height").toReal()) / 2.0),
                              TestTimeout::shortDuration());
    // 反证：旧行为是整窗居中（x = (1000 − 264) / 2 = 368）。
    QVERIFY2(qAbs(dialog->property("x").toReal() - 368.0) > 1.0, "弹框仍按整窗居中");
}

void EscIndicatorUITest::_testToolbarIndicatorsPropagateDialogShell()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> shellHolder;
    QQuickItem* shell = makeFakeShell(_engine, _window, &shellHolder);
    QVERIFY(shell);

    QQmlComponent component(_engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/FlyViewToolBarIndicators.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> indicators(component.create());
    QVERIFY2(indicators, qPrintable(component.errorString()));
    auto* root = qobject_cast<QQuickItem*>(indicators.data());
    QVERIFY(root);
    root->setParentItem(_window->contentItem());

    QVERIFY(root->setProperty("dialogShell", QVariant::fromValue(shellHolder.data())));

    // 无载具时 appRepeater 仍会装入 corePlugin 的 RTKGPSIndicator（继承 GPSIndicator，
    // 声明了 `dialogShell`）。Repeater 的委托是 `Loader`，且实际装载是异步孵化的 ——
    // 经委托的 `item` 取指示器本身，不按类名猜（QML 组件的类名不是文件名）。
    QObject* gpsIndicator = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(([&]() {
        if (root->childItems().isEmpty()) {
            return false;
        }
        for (QQuickItem* delegate : root->childItems().first()->childItems()) {
            if (QString::fromLatin1(delegate->metaObject()->className()) != QStringLiteral("QQuickLoader")) {
                continue;
            }
            QObject* loaded = delegate->property("item").value<QObject*>();
            if (loaded && loaded->property("dialogShell").isValid()) {
                gpsIndicator = loaded;
                return true;
            }
        }
        return false;
    })(), TestTimeout::shortDuration());
    QVERIFY(gpsIndicator);
    QTRY_COMPARE_WITH_TIMEOUT(gpsIndicator->property("dialogShell").value<QObject*>(), shellHolder.data(),
                              TestTimeout::shortDuration());
}

void EscIndicatorUITest::_testToolbarIndicatorsPropagateVehicle()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    // 注入的「当前无人机」替身：除了注入链路本身，GPS 指示器的数值绑定还会读
    // `gps.count/hdop`、DeviceClassDialog 会读 `deviceStatus`；裸 QObject 会让这些
    // 绑定抛 TypeError（严格模式判红），所以用带最小形状的 QML 替身。
    QScopedPointer<QObject> selected;
    QVERIFY(makeFakeToolbarVehicle(_engine, &selected));

    QQmlComponent component(_engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/FlyViewToolBarIndicators.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    // ‼️ 必须在装载委托**之前**给出 selectedVehicle：注入发生在 Loader.onLoaded，
    //    创建后再赋值不会补触发一次 onLoaded。
    QScopedPointer<QObject> indicators(component.createWithInitialProperties(
        {{QStringLiteral("selectedVehicle"), QVariant::fromValue(selected.data())}}));
    QVERIFY2(indicators, qPrintable(component.errorString()));
    auto* root = qobject_cast<QQuickItem*>(indicators.data());
    QVERIFY(root);
    root->setParentItem(_window->contentItem());

    // 无载具时 appRepeater 仍会装入 corePlugin 的 RTKGPSIndicator（继承 GPSIndicator，
    // 声明了 `vehicle`）。委托是 Loader 且异步孵化——经受托的 `item` 取指示器本体。
    QObject* gpsIndicator = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(([&]() {
        if (root->childItems().isEmpty()) {
            return false;
        }
        for (QQuickItem* delegate : root->childItems().first()->childItems()) {
            if (QString::fromLatin1(delegate->metaObject()->className()) != QStringLiteral("QQuickLoader")) {
                continue;
            }
            QObject* loaded = delegate->property("item").value<QObject*>();
            if (loaded && loaded->property("vehicle").isValid()) {
                gpsIndicator = loaded;
                return true;
            }
        }
        return false;
    })(), TestTimeout::shortDuration());
    QVERIFY(gpsIndicator);
    QTRY_COMPARE_WITH_TIMEOUT(gpsIndicator->property("vehicle").value<QObject*>(), selected.data(),
                              TestTimeout::shortDuration());
    // 指示器内部消费的是 `vehicle`（`_activeVehicle` 是它的只读别名），不是
    // `QGroundControl.multiVehicleManager.activeVehicle`。
    QTRY_COMPARE_WITH_TIMEOUT(gpsIndicator->property("_activeVehicle").value<QObject*>(), selected.data(),
                              TestTimeout::shortDuration());

    // 注入 null ⇒ 空态，不回退 activeVehicle（与右栏红绿灯一致：选中的飞机没建链就
    // 什么都不显示，而不是显示「最先建链的那架」）。
    // ‼️ 测试环境里 `multiVehicleManager.activeVehicle` 本来就是 null，光注入 null 分不清
    //    「不注入」和「回退到 null」；给宿主的 `_activeVehicle` 放一个哨兵，回退实现就会
    //    把哨兵漏进指示器，这条判据才真正咬得住。
    QScopedPointer<QObject> activeFallback(new QObject);
    QVERIFY(root->setProperty("_activeVehicle", QVariant::fromValue(activeFallback.data())));
    QVERIFY(root->setProperty("selectedVehicle", QVariant::fromValue(static_cast<QObject*>(nullptr))));
    QTRY_VERIFY_WITH_TIMEOUT(gpsIndicator->property("vehicle").value<QObject*>() == nullptr,
                             TestTimeout::shortDuration());
    QTRY_VERIFY_WITH_TIMEOUT(gpsIndicator->property("_activeVehicle").value<QObject*>() == nullptr,
                             TestTimeout::shortDuration());
}

void EscIndicatorUITest::_testVehicleGpsIndicatorFollowsInjectedVehicle()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    // 带 `gps.telemetryAvailable` 的替身：`VehicleGPSIndicator.showIndicator` 会读它，
    // 裸 QObject 会在绑定里抛 TypeError（离屏测试夹具噪声，不制造）。
    QQmlComponent fakeComponent(_engine);
    fakeComponent.setData(QByteArrayLiteral(
                              "import QtQuick\n"
                              "QtObject {\n"
                              "    property QtObject gps: QtObject { property bool telemetryAvailable: true }\n"
                              "}\n"),
                          QUrl(QStringLiteral("qrc:/test/FakeGpsVehicle.qml")));
    QVERIFY2(!fakeComponent.isError(), qPrintable(fakeComponent.errorString()));
    QScopedPointer<QObject> fakeVehicle(fakeComponent.create());
    QVERIFY(fakeVehicle);

    QQmlComponent component(_engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/VehicleGPSIndicator.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> indicator(component.create());
    QVERIFY2(indicator, qPrintable(component.errorString()));

    QVERIFY2(indicator->setProperty("vehicle", QVariant::fromValue(fakeVehicle.data())),
             "VehicleGPSIndicator 没有可注入的 vehicle 属性");
    QTRY_COMPARE_WITH_TIMEOUT(indicator->property("_activeVehicle").value<QObject*>(), fakeVehicle.data(),
                              TestTimeout::shortDuration());
    // 派生类若重新声明 `_activeVehicle`，它的缺省绑定仍读 activeVehicle（测试环境为
    // null），`showIndicator` 会保持 false —— 这条判据就是为了钉住那个遮蔽。
    QTRY_VERIFY_WITH_TIMEOUT(indicator->property("showIndicator").toBool(), TestTimeout::shortDuration());
}

void EscIndicatorUITest::_testEscHealthDoesNotOverreadEscList()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> indicator;
    QQuickItem* item = makeIndicator(_engine, _window, &indicator);
    QVERIFY(item);

    // 1 条 ESC 条目、在线位图 bit1 置位（2 台在线）：旧实现按 index<4 循环、见到置位就
    // `get(1)`，越界拿 null 后读 `.failureFlags` 抛 TypeError（回退路径的颜色绑定会坏）。
    QQmlComponent fakeComponent(_engine);
    fakeComponent.setData(QByteArrayLiteral(
                              "import QtQuick\n"
                              "QtObject {\n"
                              "    property QtObject deviceStatus: QtObject {\n"
                              "        property bool manifestConfigured: false\n"
                              "        property var devices: []\n"
                              "        property int integrityStatus: -1\n"
                              "        signal classQueryFinished(int code, bool ok)\n"
                              "        function queryDeviceClass(code) {}\n"
                              "    }\n"
                              "    property var escs: QtObject {\n"
                              "        property int count: 1\n"
                              "        function get(i) { return i === 0 ? entry : null }\n"
                              "        property QtObject entry: QtObject {\n"
                              "            property QtObject count: QtObject { property int rawValue: 1 }\n"
                              "            property QtObject info: QtObject { property int rawValue: 2 }\n"
                              "            property int failureFlags: 0\n"
                              "        }\n"
                              "    }\n"
                              "}\n"),
                          QUrl(QStringLiteral("qrc:/test/FakeShortEscVehicle.qml")));
    QVERIFY2(!fakeComponent.isError(), qPrintable(fakeComponent.errorString()));
    QScopedPointer<QObject> vehicle(fakeComponent.create());
    QVERIFY(vehicle);

    QVERIFY2(indicator->setProperty("vehicle", QVariant::fromValue(vehicle.data())),
             "EscIndicator 没有 vehicle 属性");
    QTRY_VERIFY_WITH_TIMEOUT(indicator->property("showIndicator").toBool(), TestTimeout::shortDuration());
    QVERIFY(callQml(indicator.data(), "_getEscHealthStatus").toBool());
}

void EscIndicatorUITest::_testInjectIntoHonoursSelectorGate()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    // 真实多机选择器必须承认这个开关（否则注入会静默跳过、OpsShell 藏不掉它）。
    QQmlComponent selectorComponent(
        _engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/MultiVehicleSelector.qml")));
    QVERIFY2(!selectorComponent.isError(), qPrintable(selectorComponent.errorString()));
    QScopedPointer<QObject> realSelector(selectorComponent.create());
    QVERIFY2(realSelector, qPrintable(selectorComponent.errorString()));
    QVERIFY2(realSelector->property("vehicleSelectorEnabled").isValid(),
             "MultiVehicleSelector 缺少 vehicleSelectorEnabled 属性");

    QQmlComponent component(
        _engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/FlyViewToolBarIndicators.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> indicators(component.create());
    QVERIFY2(indicators, qPrintable(component.errorString()));

    QQmlComponent fakeComponent(_engine);
    fakeComponent.setData(QByteArrayLiteral(
                              "import QtQuick\n"
                              "QtObject { property bool vehicleSelectorEnabled: true }\n"),
                          QUrl(QStringLiteral("qrc:/test/FakeSelectorDeclarer.qml")));
    QVERIFY2(!fakeComponent.isError(), qPrintable(fakeComponent.errorString()));
    QScopedPointer<QObject> fakeSelector(fakeComponent.create());
    QVERIFY(fakeSelector);

    QVERIFY(QMetaObject::invokeMethod(
        indicators.data(), "_injectInto",
        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(fakeSelector.data())))));
    // FlyView 缺省：选择器照常显示。
    QVERIFY(fakeSelector->property("vehicleSelectorEnabled").toBool());

    // OpsShell：注入 false ⇒ 多机选择器隐去（它切的是 activeVehicle，与任务选择冲突）。
    QVERIFY(indicators->setProperty("allowVehicleSelector", QVariant(false)));
    QTRY_VERIFY_WITH_TIMEOUT(!fakeSelector->property("vehicleSelectorEnabled").toBool(),
                             TestTimeout::shortDuration());
}

void EscIndicatorUITest::_testGpsIconFollowsDeviceStatusCode()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> fakeVehicle;
    QVERIFY(makeFakeToolbarVehicle(_engine, &fakeVehicle));

    QQmlComponent component(_engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/VehicleGPSIndicator.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> indicator(component.create());
    QVERIFY2(indicator, qPrintable(component.errorString()));
    auto* item = qobject_cast<QQuickItem*>(indicator.data());
    QVERIFY(item);
    item->setParentItem(_window->contentItem());
    item->setHeight(40);

    QVERIFY2(indicator->setProperty("vehicle", QVariant::fromValue(fakeVehicle.data())),
             "VehicleGPSIndicator 没有可注入的 vehicle 属性");
    QTRY_VERIFY_WITH_TIMEOUT(indicator->property("showIndicator").toBool(), TestTimeout::shortDuration());

    QQmlComponent paletteComponent(_engine);
    paletteComponent.setData(QByteArrayLiteral("import QGroundControl\nQGCPalette { }"),
                             QUrl(QStringLiteral("qrc:/test/GpsPaletteProbe.qml")));
    QVERIFY2(!paletteComponent.isError(), qPrintable(paletteComponent.errorString()));
    QScopedPointer<QObject> palette(paletteComponent.create());
    QVERIFY(palette);

    auto* icon = item->findChild<QQuickItem*>(QStringLiteral("gpsIcon"));
    QVERIFY2(icon, "GPS 图标不存在");
    auto* deviceStatus = fakeVehicle->property("deviceStatus").value<QObject*>();
    QVERIFY(deviceStatus);

    // 与 DeviceStatusBar / EscIndicator 同一判据：111 绿 / 101 蓝 / 011 黄 / 001 红。
    struct Case
    {
        int statusCode;
        const char* paletteColor;
    };
    static const Case kCases[] = {
        {7, "colorGreen"},
        {5, "colorBlue"},
        {3, "colorYellow"},
        {1, "colorRed"},
    };
    for (const Case& c : kCases) {
        QVariantList rows;
        rows.append(classRow(5, c.statusCode));
        deviceStatus->setProperty("devices", rows);
        QTRY_COMPARE_WITH_TIMEOUT(icon->property("color").value<QColor>(),
                                  palette->property(c.paletteColor).value<QColor>(),
                                  TestTimeout::shortDuration());
    }

    // 回退：清单未配置（005 行不存在）⇒ 保持原来的文字色，不冒充状态色。
    QVERIFY(deviceStatus->setProperty("manifestConfigured", false));
    QTRY_COMPARE_WITH_TIMEOUT(icon->property("color").value<QColor>(),
                              palette->property("text").value<QColor>(), TestTimeout::shortDuration());
}

void EscIndicatorUITest::_testBatteryIconFollowsDeviceStatusCode()
{
    startUI();
    if (QTest::currentTestFailed()) {
        return;
    }

    QScopedPointer<QObject> fakeVehicle;
    QVERIFY(makeFakeToolbarVehicle(_engine, &fakeVehicle));

    // 电量 30%：006 行不在时图标按电量阈值取色（缺省 80/60 ⇒ 黄），与状态色
    // 绿/蓝/红都分得开，判据才咬得住「状态色覆盖了电量色」。
    QmlObjectListModel batteries;
    batteries.append(new EscIndicatorFakeBattery(30, &batteries));
    QVERIFY(fakeVehicle->setProperty("batteries", QVariant::fromValue(static_cast<QObject*>(&batteries))));

    QQmlComponent component(_engine, QUrl(QStringLiteral("qrc:/qml/QGroundControl/Toolbar/BatteryIndicator.qml")));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> indicator(component.create());
    QVERIFY2(indicator, qPrintable(component.errorString()));
    auto* item = qobject_cast<QQuickItem*>(indicator.data());
    QVERIFY(item);
    item->setParentItem(_window->contentItem());
    item->setHeight(40);

    QVERIFY2(indicator->setProperty("vehicle", QVariant::fromValue(fakeVehicle.data())),
             "BatteryIndicator 没有可注入的 vehicle 属性");
    QTRY_VERIFY_WITH_TIMEOUT(indicator->property("showIndicator").toBool(), TestTimeout::shortDuration());

    QQmlComponent paletteComponent(_engine);
    paletteComponent.setData(QByteArrayLiteral("import QGroundControl\nQGCPalette { }"),
                             QUrl(QStringLiteral("qrc:/test/BatteryPaletteProbe.qml")));
    QVERIFY2(!paletteComponent.isError(), qPrintable(paletteComponent.errorString()));
    QScopedPointer<QObject> palette(paletteComponent.create());
    QVERIFY(palette);

    QQuickItem* icon = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT(([&]() {
        QQuickItem* delegate = repeaterDelegate(item, 0);
        if (!delegate) {
            return false;
        }
        auto* visual = delegate->property("item").value<QQuickItem*>();
        if (!visual) {
            return false;
        }
        icon = visual->findChild<QQuickItem*>(QStringLiteral("batteryIcon"));
        return icon != nullptr;
    })(), TestTimeout::shortDuration());
    QVERIFY(icon);

    // 先记下回退色（006 行不在时的电量阈值色），最后必须回到它。
    QColor fallbackColor;
    QTRY_VERIFY_WITH_TIMEOUT(([&]() {
        fallbackColor = icon->property("color").value<QColor>();
        return fallbackColor.isValid();
    })(), TestTimeout::shortDuration());
    QVERIFY2(fallbackColor != palette->property("colorBlue").value<QColor>(), "回退色与状态蓝撞色，判据无区分力");
    QVERIFY2(fallbackColor != palette->property("colorRed").value<QColor>(), "回退色与状态红撞色，判据无区分力");

    auto* deviceStatus = fakeVehicle->property("deviceStatus").value<QObject*>();
    QVERIFY(deviceStatus);

    struct Case
    {
        int statusCode;
        const char* paletteColor;
    };
    static const Case kCases[] = {
        {7, "colorGreen"},
        {5, "colorBlue"},
        {3, "colorYellow"},
        {1, "colorRed"},
    };
    for (const Case& c : kCases) {
        QVariantList rows;
        rows.append(classRow(6, c.statusCode));
        deviceStatus->setProperty("devices", rows);
        QTRY_COMPARE_WITH_TIMEOUT(icon->property("color").value<QColor>(),
                                  palette->property(c.paletteColor).value<QColor>(),
                                  TestTimeout::shortDuration());
    }

    // 回退：清单未配置 ⇒ 回到电量阈值色，不被上一个状态色残留。
    QVERIFY(deviceStatus->setProperty("manifestConfigured", false));
    QTRY_COMPARE_WITH_TIMEOUT(icon->property("color").value<QColor>(), fallbackColor,
                              TestTimeout::shortDuration());
}
