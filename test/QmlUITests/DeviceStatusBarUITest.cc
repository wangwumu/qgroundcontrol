#include "DeviceStatusBarUITest.h"

#include <QtCore/QFile>
#include <QtCore/QList>
#include <QtCore/QMetaObject>
#include <QtCore/QRegularExpression>
#include <QtCore/QUrl>
#include <QtCore/QVariantMap>
#include <QtGui/QColor>
#include <QtQml/QQmlApplicationEngine>
#include <QtQml/QQmlComponent>
#include <QtQuick/QQuickItem>
#include <QtQuick/QQuickWindow>
#include <QtTest/QTest>

UT_REGISTER_TEST(DeviceStatusBarUITest, TestLabel::Integration)

// `DeviceStatusBar.qml` 与 `OpsDialog.qml` 同属 OpsViewModule（RESOURCE_PREFIX `/qml` +
// URI `QGroundControl.OpsView`）。单独实例化时，同目录的 `OpsDialog` / `OpsDialogButton`
// 由相对路径解析，和 OpsRouteSyncUITest 的加载方式一致。
static const char* kDeviceStatusBarUrl = "qrc:/qml/QGroundControl/OpsView/DeviceStatusBar.qml";

namespace {

/// 取消勾选后观察「不再发查询」的静默窗口：必须明显长于 1 s 的轮询节拍。
/// 用命名常量而不是字面量：仓库 `check-no-fixed-qwait` 禁止 `qWait(<字面量>)`，
/// 而 `TestTimeout::shortMs()`（1 s）不足以与轮询周期拉开余量。
constexpr int kRepeatSilenceMs = 1500;

/// 一行界面数据的**最小形状**：只填 `DeviceStatusBar` / 结果框实际读的键。
QVariantMap deviceRow(int code, const QString& key, const QString& name, int statusCode, const QString& statusText,
                      const QString& statusLevel, const QVariantList& records = {})
{
    QVariantMap row;
    row[QStringLiteral("code")] = code;
    row[QStringLiteral("key")] = key;
    row[QStringLiteral("name")] = name;
    row[QStringLiteral("statusCode")] = statusCode;
    row[QStringLiteral("statusText")] = statusText;
    row[QStringLiteral("statusLevel")] = statusLevel;
    row[QStringLiteral("queryState")] = QStringLiteral("idle");
    row[QStringLiteral("queryError")] = QString();
    row[QStringLiteral("recordCount")] = records.size();
    row[QStringLiteral("records")] = records;
    return row;
}

QVariantMap recordRow(int instance, int statusCode, const QString& statusText, const QString& statusLevel, uint tsMs)
{
    QVariantMap r;
    r[QStringLiteral("instance")] = instance;
    r[QStringLiteral("statusCode")] = statusCode;
    r[QStringLiteral("statusText")] = statusText;
    r[QStringLiteral("statusLevel")] = statusLevel;
    r[QStringLiteral("valueInvalid")] = false;
    r[QStringLiteral("timestampValid")] = true;
    r[QStringLiteral("timestampMs")] = tsMs;

    // 每个数据项独立一行（`fields` 由 DeviceRecordDecoder 解出）。
    // 两条记录的字段值必须不同，否则「内层 Repeater 取错记录」测不出来。
    QVariantMap validField;
    validField[QStringLiteral("name")] = instance == 0 ? QStringLiteral("voltage_v") : QStringLiteral("current_a");
    validField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("12.6") : QStringLiteral("5.5");
    validField[QStringLiteral("unit")] = instance == 0 ? QStringLiteral("V") : QStringLiteral("A");
    validField[QStringLiteral("valid")] = true;

    QVariantMap invalidField;
    invalidField[QStringLiteral("name")] = QStringLiteral("temperature");
    invalidField[QStringLiteral("value")] = QStringLiteral("—");
    invalidField[QStringLiteral("unit")] = QStringLiteral("°C");
    invalidField[QStringLiteral("valid")] = false;

    // 时间类字段（unit=ms）：显示层须换成「秒」，且两条记录取值不同。
    QVariantMap timeField;
    timeField[QStringLiteral("name")] = QStringLiteral("uptime_ms");
    timeField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("1234000") : QStringLiteral("5678000");
    timeField[QStringLiteral("unit")] = QStringLiteral("ms");
    timeField[QStringLiteral("valid")] = true;

    // 2 位小数判据：长度单位 m。
    QVariantMap lengthField;
    lengthField[QStringLiteral("name")] = QStringLiteral("altitude_msl_m");
    lengthField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("123.4567") : QStringLiteral("88.8");
    lengthField[QStringLiteral("unit")] = QStringLiteral("m");
    lengthField[QStringLiteral("valid")] = true;

    // 经纬度是坐标：单位虽是 deg，仍按原精度显示（2 位小数会丢约 1 km）。
    QVariantMap coordField;
    coordField[QStringLiteral("name")] = QStringLiteral("latitude_deg");
    coordField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("39.9075000") : QStringLiteral("31.2304000");
    coordField[QStringLiteral("unit")] = QStringLiteral("deg");
    coordField[QStringLiteral("valid")] = true;

    // 通信链路速率：协议是 B/s，显示层换成 KB/s（÷1024），整数位 ≥3 位不带小数。
    QVariantMap txRateField;
    txRateField[QStringLiteral("name")] = QStringLiteral("tx_rate_avg");
    txRateField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("1536") : QStringLiteral("2048");
    txRateField[QStringLiteral("unit")] = QStringLiteral("B/s");
    txRateField[QStringLiteral("valid")] = true;

    QVariantMap rxRateField;
    rxRateField[QStringLiteral("name")] = QStringLiteral("rx_rate_avg");
    rxRateField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("256000") : QStringLiteral("512000");
    rxRateField[QStringLiteral("unit")] = QStringLiteral("B/s");
    rxRateField[QStringLiteral("valid")] = true;

    // 数据率是配置上限：同样按 KB/s，但不要小数点。
    QVariantMap dataRateField;
    dataRateField[QStringLiteral("name")] = QStringLiteral("data_rate");
    dataRateField[QStringLiteral("value")] = instance == 0 ? QStringLiteral("4000000") : QStringLiteral("1000000");
    dataRateField[QStringLiteral("unit")] = QStringLiteral("B/s");
    dataRateField[QStringLiteral("valid")] = true;

    r[QStringLiteral("fields")] = QVariantList{validField, invalidField, timeField,   lengthField,
                                               coordField, txRateField,  rxRateField, dataRateField};
    return r;
}

/// 调 QML 侧无参/单参函数（`_colorFor` / `_requestQuery`）：QML 函数的形参在元对象里是
/// `QVariant`，直接按名字 invoke 即可，不必把被测逻辑再抄一份到 C++。
QVariant callQml(QObject* obj, const char* fn, const QVariant& arg = QVariant())
{
    QVariant ret;
    const bool ok = QMetaObject::invokeMethod(obj, fn, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, arg));
    return ok ? ret : QVariant();
}

/// 递归收集所有带 `text` 属性的可视项文本。弹框在窗口 overlay 里，不能从
/// 被点击的块直接找；遍历 `QQuickItem::childItems()` 比 `findChild` 稳
/// （本仓实测委托根按 objectName 找不到）。
void collectTextValues(QQuickItem* item, QStringList* out)
{
    for (QQuickItem* child : item->childItems()) {
        const QVariant text = child->property("text");
        if (text.isValid()) {
            out->append(text.toString());
        }
        collectTextValues(child, out);
    }
}

/// 按显示文本找可视项（字段标签的宽度判据要用到）。
QQuickItem* findTextItem(QQuickItem* item, const QString& text)
{
    for (QQuickItem* child : item->childItems()) {
        if (child->property("text").toString() == text) {
            return child;
        }
        if (QQuickItem* found = findTextItem(child, text)) {
            return found;
        }
    }
    return nullptr;
}

}  // namespace

void DeviceStatusBarUITest::_testBlocksAndColors()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    DeviceStatusBarFakeManager manager;
    // 四档状态码各取一个：OK(111) / CRITICAL(101) / WARN(011) / FAIL(001)。
    manager.setDevices({
        deviceRow(1, QStringLiteral("gyro"), QStringLiteral("陀螺仪"), 7, QStringLiteral("正常"), QStringLiteral("ok")),
        deviceRow(6, QStringLiteral("battery"), QStringLiteral("电池"), 5, QStringLiteral("严重"),
                  QStringLiteral("warn")),
        deviceRow(10, QStringLiteral("airspeed"), QStringLiteral("空速"), 3, QStringLiteral("告警"),
                  QStringLiteral("warn")),
        deviceRow(100, QStringLiteral("comm_link"), QStringLiteral("通信链路"), 1, QStringLiteral("故障"),
                  QStringLiteral("bad")),
    });

    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kDeviceStatusBarUrl)));
    QVERIFY2(!component.isError(),
             qPrintable(
                 QStringLiteral("加载 %1 失败：%2").arg(QLatin1String(kDeviceStatusBarUrl), component.errorString())));

    QScopedPointer<QObject> bar(component.create());
    QVERIFY2(bar, qPrintable(QStringLiteral("实例化失败：%1").arg(component.errorString())));

    QQuickItem* barItem = qobject_cast<QQuickItem*>(bar.data());
    QVERIFY(barItem);
    // 挂进真实窗口：结果框是 `Popup`，没有窗口时 `open()` 会被 Qt 拒绝（本用例不验弹框，
    // 但点击路径会走到那里）。宽度由用例给定，均分的分母才是确定的。
    barItem->setParentItem(_window->contentItem());
    barItem->setWidth(288);

    bar->setProperty("manager", QVariant::fromValue(static_cast<QObject*>(&manager)));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_count").toInt(), 4, TestTimeout::shortDuration());

    // ---- 均分宽度：每块 = 条宽 / 类别数 ----
    const qreal blockWidth = 288.0 / 4.0;
    const QList<int> codes = {1, 6, 10, 100};
    QList<QColor> colors;
    for (int i = 0; i < codes.size(); ++i) {
        QQuickItem* block = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (block = qobject_cast<QQuickItem*>(callQml(bar.data(), "_blockAt", i).value<QObject*>())) != nullptr,
            TestTimeout::shortDuration());
        QCOMPARE(block->width(), blockWidth);
        // 委托挂的确实是第 i 行（防止「拿对了宽度、读错了行」）。
        QCOMPARE(block->property("_row").toMap().value(QStringLiteral("code")).toInt(), codes.at(i));
        colors.append(block->property("_fillColor").value<QColor>());
    }

    // ---- 四档颜色互不相同，且等于 `_colorFor(statusCode)` ----
    for (int i = 0; i < codes.size(); ++i) {
        for (int j = i + 1; j < codes.size(); ++j) {
            QVERIFY2(colors.at(i) != colors.at(j), qPrintable(QStringLiteral("code %1 与 %2 颜色相同：%3")
                                                                  .arg(codes.at(i))
                                                                  .arg(codes.at(j))
                                                                  .arg(colors.at(i).name())));
        }
    }
    const int statusByIndex[] = {7, 5, 3, 1};
    for (int i = 0; i < codes.size(); ++i) {
        const QVariant expected = callQml(bar.data(), "_colorFor", statusByIndex[i]);
        QVERIFY2(expected.isValid(), "QML 函数 _colorFor 不可调用");
        QCOMPARE(colors.at(i), expected.value<QColor>());
    }

    // ‼️ 上面那轮只是「块色 == 被测函数」，函数本身写错（例如 case 1/2 对调）照样绿。
    //    用户定义的是 **111 绿 / 101 蓝 / 011 黄 / 001 红**，所以必须与调色板里那四个
    //    已有色逐一比对（这四个色就是 `QGCPalette` 的 colorGreen/Blue/Yellow/Red）。
    QQmlComponent paletteComponent(_engine);
    paletteComponent.setData(QByteArrayLiteral("import QGroundControl\nQGCPalette { }"),
                             QUrl(QStringLiteral("qrc:/test/QGCPaletteProbe.qml")));
    QVERIFY2(!paletteComponent.isError(), qPrintable(paletteComponent.errorString()));
    QScopedPointer<QObject> palette(paletteComponent.create());
    QVERIFY(palette);
    const QList<QString> paletteColorNames = {
        QStringLiteral("colorGreen"),   // status 7 = 111
        QStringLiteral("colorBlue"),    // status 5 = 101
        QStringLiteral("colorYellow"),  // status 3 = 011
        QStringLiteral("colorRed"),     // status 1 = 001
    };
    for (int i = 0; i < codes.size(); ++i) {
        const QByteArray name = paletteColorNames.at(i).toLatin1();
        QVERIFY2(colors.at(i) == palette->property(name.constData()).value<QColor>(),
                 qPrintable(QStringLiteral("status %1（code %2）颜色 %3 不是调色板的 %4")
                                .arg(statusByIndex[i])
                                .arg(codes.at(i))
                                .arg(colors.at(i).name(), paletteColorNames.at(i))));
    }

    // ---- 图标：文件名由 `<编号>-<key>.svg` 拼出，资源确实在 qrc 里 ----
    const QList<QString> expectedIcons = {
        QStringLiteral("/res/device_icons/001-gyro.svg"),
        QStringLiteral("/res/device_icons/006-battery.svg"),
        QStringLiteral("/res/device_icons/010-airspeed.svg"),
        QStringLiteral("/res/device_icons/100-comm_link.svg"),
    };
    for (int i = 0; i < codes.size(); ++i) {
        QQuickItem* block = qobject_cast<QQuickItem*>(callQml(bar.data(), "_blockAt", i).value<QObject*>());
        QVERIFY(block);
        QCOMPARE(block->property("_iconSource").toString(), expectedIcons.at(i));
        // 「路径拼对了」不等于「图存在」：少一张时 Image 只会静默空白。
        QVERIFY2(QFile::exists(QStringLiteral(":") + expectedIcons.at(i)),
                 qPrintable(QStringLiteral("资源缺图：%1").arg(expectedIcons.at(i))));
    }

    bar.reset();
}

void DeviceStatusBarUITest::_testIntegrityBlock()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    DeviceStatusBarFakeManager manager;
    manager.setDevices({
        deviceRow(1, QStringLiteral("gyro"), QStringLiteral("陀螺仪"), 7, QStringLiteral("正常"), QStringLiteral("ok")),
        deviceRow(6, QStringLiteral("battery"), QStringLiteral("电池"), 7, QStringLiteral("满"), QStringLiteral("ok")),
        deviceRow(10, QStringLiteral("airspeed"), QStringLiteral("空速"), 7, QStringLiteral("正常"),
                  QStringLiteral("ok")),
        deviceRow(100, QStringLiteral("comm_link"), QStringLiteral("通信链路"), 7, QStringLiteral("正常"),
                  QStringLiteral("ok")),
    });

    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kDeviceStatusBarUrl)));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> bar(component.create());
    QVERIFY(bar);
    QQuickItem* barItem = qobject_cast<QQuickItem*>(bar.data());
    QVERIFY(barItem);
    barItem->setParentItem(_window->contentItem());
    barItem->setWidth(288);
    bar->setProperty("manager", QVariant::fromValue(static_cast<QObject*>(&manager)));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_count").toInt(), 4, TestTimeout::shortDuration());

    QQuickItem* integrity = barItem->findChild<QQuickItem*>(QStringLiteral("deviceIntegrityBlock"));
    QVERIFY2(integrity, "设备完好性色块不存在（虚拟类 015 的固定块）");

    // ---- -1（未知，例如只收到 type=0）⇒ 不占位，物理类仍从 0 起、宽 288/4 ----
    QCOMPARE(bar->property("_slots").toInt(), 4);
    QVERIFY(!integrity->property("visible").toBool());
    QCOMPARE(integrity->width(), 0.0);
    QQuickItem* block = qobject_cast<QQuickItem*>(callQml(bar.data(), "_blockAt", 0).value<QObject*>());
    QVERIFY(block);
    QCOMPARE(block->width(), 288.0 / 4.0);
    QCOMPARE(block->x(), 0.0);

    // ---- 1（危机）⇒ 多占一块，所有块等宽 = 288/5，色 = _colorFor(1)（红） ----
    manager.setIntegrity(1, QStringLiteral("危机"), QStringLiteral("bad"));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_slots").toInt(), 5, TestTimeout::shortDuration());
    QVERIFY(integrity->property("visible").toBool());
    QCOMPARE(integrity->width(), 288.0 / 5.0);
    QCOMPARE(block->width(), 288.0 / 5.0);
    const QVariant expected = callQml(bar.data(), "_colorFor", 1);
    QVERIFY(expected.isValid());
    QCOMPARE(integrity->property("_fillColor").value<QColor>(), expected.value<QColor>());
    // 颜色不只看委托上的只读属性：填充矩形必须真的用它（绑定断了会画成默认白/黑）。
    QQuickItem* fill = integrity->findChild<QQuickItem*>(QStringLiteral("deviceIntegrityFill"));
    QVERIFY2(fill, "设备完好性填充矩形不存在");
    QCOMPARE(fill->property("color").value<QColor>(), expected.value<QColor>());

    // 第一位（用户 2026-12-01 要求）：虚拟块占 x=0，物理类整体右移一块。
    // 判据取 `x` 而不是"声明顺序"：Row 的排布才是用户实际看到的东西。
    // ⚠️ Positioner 的排布是**延迟**的：`_slots` 一变就读 x 会读到上一帧的位置
    //    （2026-12-01 实测：虚拟块已 visible、宽 57.6，物理块 x 仍是 0），故用 QTRY。
    QTRY_COMPARE_WITH_TIMEOUT(integrity->x(), 0.0, TestTimeout::shortDuration());
    QTRY_COMPARE_WITH_TIMEOUT(block->x(), 288.0 / 5.0, TestTimeout::shortDuration());

    // 图标：虚拟块与物理类一样有图标，文件按 `<编号>-<key>.svg` 拼。
    // 「路径拼对了」不等于「图存在」——少图时 Image 只会静默空白，故两件都断言。
    QQuickItem* icon = integrity->findChild<QQuickItem*>(QStringLiteral("deviceIntegrityIcon"));
    QVERIFY2(icon, "设备完好性图标不存在");
    QVERIFY2(icon->property("source").toString().contains(QStringLiteral("015-device_integrity.svg")),
             qPrintable(QStringLiteral("图标源 = %1").arg(icon->property("source").toString())));
    QVERIFY2(QFile::exists(QStringLiteral(":/res/device_icons/015-device_integrity.svg")),
             "资源缺图：/res/device_icons/015-device_integrity.svg");

    // 悬停文案：只讲设备完好性，不出现「虚拟」这类实现细节（用户 2026-12-01 要求）。
    const QString tip = bar->property("_integrityTooltip").toString();
    QCOMPARE(tip, QStringLiteral("设备完好性：危机"));
    QVERIFY2(!tip.contains(QStringLiteral("虚拟")), qPrintable(QStringLiteral("悬停文案出现实现细节：%1").arg(tip)));

    // 物理类色块不得被虚拟类抢占（委托行仍是第 0 行 gyro）
    QCOMPARE(block->property("_row").toMap().value(QStringLiteral("code")).toInt(), 1);

    // ---- 7（完好）⇒ 仍占位、仍等宽（用户需求：111 要显示绿色块） ----
    manager.setIntegrity(7, QStringLiteral("完好"), QStringLiteral("ok"));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_slots").toInt(), 5, TestTimeout::shortDuration());
    QVERIFY(integrity->property("visible").toBool());
    QCOMPARE(integrity->width(), 288.0 / 5.0);
    QCOMPARE(bar->property("_integrityTooltip").toString(), QStringLiteral("设备完好性：完好"));

    // ---- 3（无法评估）⇒ 仍是已知档（不是未知），占位与文案都要跟上 ----
    manager.setIntegrity(3, QStringLiteral("无法评估"), QStringLiteral("warn"));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_slots").toInt(), 5, TestTimeout::shortDuration());
    QVERIFY(integrity->property("visible").toBool());
    QCOMPARE(bar->property("_integrityTooltip").toString(), QStringLiteral("设备完好性：无法评估"));

    // ---- 无物理设备 + 完好性已知:高度必须由 `_slots` 决定（`_count` 为 0 时也不能收成 0）----
    manager.setDevices({});
    manager.setIntegrity(1, QStringLiteral("危机"), QStringLiteral("bad"));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_count").toInt(), 0, TestTimeout::shortDuration());
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_slots").toInt(), 1, TestTimeout::shortDuration());
    QTRY_VERIFY_WITH_TIMEOUT(barItem->height() > 0.0, TestTimeout::shortDuration());
    QCOMPARE(integrity->width(), 288.0);

    bar.reset();
}

void DeviceStatusBarUITest::_testClickWaitsForClassQueryFinished()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    const QVariantList records = {
        recordRow(0, 7, QStringLiteral("正常"), QStringLiteral("ok"), 1234),
        recordRow(1, 5, QStringLiteral("严重"), QStringLiteral("warn"), 5678),
    };
    const QVariantMap batteryRow = deviceRow(6, QStringLiteral("battery"), QStringLiteral("电池"), 5,
                                             QStringLiteral("严重"), QStringLiteral("warn"), records);

    DeviceStatusBarFakeManager manager;
    manager.setDevices({batteryRow, deviceRow(1, QStringLiteral("gyro"), QStringLiteral("陀螺仪"), 7,
                                              QStringLiteral("正常"), QStringLiteral("ok"))});

    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kDeviceStatusBarUrl)));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> bar(component.create());
    QVERIFY(bar);
    QQuickItem* barItem = qobject_cast<QQuickItem*>(bar.data());
    QVERIFY(barItem);
    barItem->setParentItem(_window->contentItem());
    barItem->setWidth(288);
    bar->setProperty("manager", QVariant::fromValue(static_cast<QObject*>(&manager)));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_count").toInt(), 2, TestTimeout::shortDuration());

    // ---- 点击 = 对**该类别**发起查询，并记下等待中的类别 ----
    // `emit` 与 QML 的槽是同步的：下面每一步断言都紧跟在触发之后，没有等待窗口。
    callQml(bar.data(), "_requestQuery", batteryRow);
    QCOMPARE(manager.queriedCodes, QList<int>({6}));
    QCOMPARE(bar->property("_pendingCode").toInt(), 6);
    QVERIFY(!bar->property("_dialogOpen").toBool());

    // ---- 别的类别的完成信号不得弹框（自动兜底查询每秒都在发）----
    manager.finishQuery(1, true);
    QCOMPARE(bar->property("_pendingCode").toInt(), 6);
    QVERIFY(!bar->property("_dialogOpen").toBool());

    // ---- 目标类别完成（多页拼完才发）⇒ 弹框，标题取中文名 ----
    manager.finishQuery(6, true);
    QCOMPARE(bar->property("_pendingCode").toInt(), -1);
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_dlgTitle").toString(), QStringLiteral("电池"),
                              TestTimeout::shortDuration());
    QVERIFY(bar->property("_dlgOk").toBool());
    QTRY_VERIFY_WITH_TIMEOUT(bar->property("_dialogOpen").toBool(), TestTimeout::shortDuration());

    // 结果框里逐条显示的记录，来自该类别最新的 `records`
    const QVariantMap shown = bar->property("_dlgRow").toMap();
    QCOMPARE(shown.value(QStringLiteral("records")).toList().size(), 2);

    // ---- 每个数据项独立一行，且不可用项不拼单位 ----
    auto renderedTexts = [this]() {
        QStringList texts;
        collectTextValues(_window->contentItem(), &texts);
        return texts;
    };
    QTRY_VERIFY_WITH_TIMEOUT(renderedTexts().contains(QStringLiteral("12.6 V")), TestTimeout::shortDuration());
    QVERIFY(renderedTexts().contains(QStringLiteral("5.5 A")));
    QVERIFY(renderedTexts().contains(QStringLiteral("—")));
    // 「— °C」= 不可用值仍拼了单位：必须不出现。
    QVERIFY(!renderedTexts().contains(QStringLiteral("— °C")));

    // ---- 时间类字段按秒显示：ms → a.aa 秒（2 位小数，用户 2026-12-05）----
    QVERIFY(renderedTexts().contains(QStringLiteral("1234.00 秒")));
    QVERIFY(renderedTexts().contains(QStringLiteral("5678.00 秒")));
    QVERIFY(!renderedTexts().contains(QStringLiteral("1234000 ms")));
    // 记录头「机载时刻」也不再用 ms。
    const QString allText = renderedTexts().join(QLatin1Char('\n'));
    QVERIFY2(allText.contains(QStringLiteral("机载时刻 1.23 秒")), qPrintable(allText));
    QVERIFY2(allText.contains(QStringLiteral("机载时刻 5.68 秒")), qPrintable(allText));
    QVERIFY2(!allText.contains(QStringLiteral(" ms")), qPrintable(allText));

    // ---- 长度/速度/角度/弧度/加速度/温度：2 位小数（用户 2026-12-05）----
    QVERIFY(renderedTexts().contains(QStringLiteral("123.46 m")));
    QVERIFY(renderedTexts().contains(QStringLiteral("88.80 m")));
    // 经纬度是坐标，不按 2 位小数截断。
    QVERIFY(renderedTexts().contains(QStringLiteral("39.9075000 deg")));
    QVERIFY(!renderedTexts().contains(QStringLiteral("39.91 deg")));

    // ---- 通信链路速率：B/s → KB/s（÷1024）；整数位 ≥3 位不带小数 ----
    QVERIFY(renderedTexts().contains(QStringLiteral("1.50 KB/s")));  // 1536 B/s
    QVERIFY(renderedTexts().contains(QStringLiteral("2.00 KB/s")));  // 2048 B/s
    QVERIFY(renderedTexts().contains(QStringLiteral("250 KB/s")));   // 256000 B/s
    QVERIFY(renderedTexts().contains(QStringLiteral("500 KB/s")));   // 512000 B/s
    QVERIFY(!renderedTexts().contains(QStringLiteral("1536 B/s")));
    // 数据率（配置上限）：KB/s 且不要小数点（4000000/1024≈3906，1000000/1024≈977）。
    QVERIFY(renderedTexts().contains(QStringLiteral("3906 KB/s")));
    QVERIFY(renderedTexts().contains(QStringLiteral("977 KB/s")));
    QVERIFY(!renderedTexts().contains(QStringLiteral("4e+06 B/s")));

    // ---- 每个项目带中文说明（用户 2026-12-05：参照螺旋桨图标弹窗格式化）----
    // 标签来自 `DeviceClassDialog._fieldLabels`（显示层文案单点），协议名不上界面。
    QVERIFY(renderedTexts().contains(QStringLiteral("类别状态")));
    QVERIFY(renderedTexts().contains(QStringLiteral("记录数")));
    QVERIFY(renderedTexts().contains(QStringLiteral("电压")));  // voltage_v
    QVERIFY(renderedTexts().contains(QStringLiteral("电流")));  // current_a
    QVERIFY(renderedTexts().contains(QStringLiteral("温度")));  // temperature
    QVERIFY(!renderedTexts().contains(QStringLiteral("voltage_v")));

    // 标签列按内容取宽（用户 2026-12-05：「项目标签和数据间隙太大」）：
    // 短标签「温度」不应再固定占 72 px，否则数值区被白白压缩、容易折行。
    QQuickItem* temperatureLabel = findTextItem(_window->contentItem(), QStringLiteral("温度"));
    QVERIFY(temperatureLabel);
    QVERIFY2(temperatureLabel->width() < 60.0, qPrintable(QString::number(temperatureLabel->width())));

    // 同一张记录卡内所有标签共用列宽 ⇒ 数值左边缘纵向对齐（用户 2026-12-05）。
    QQuickItem* voltageLabel = findTextItem(_window->contentItem(), QStringLiteral("电压"));
    QQuickItem* uptimeLabel = findTextItem(_window->contentItem(), QStringLiteral("运行时长"));
    QVERIFY(voltageLabel);
    QVERIFY(uptimeLabel);
    QCOMPARE(qRound(voltageLabel->width()), qRound(temperatureLabel->width()));
    QCOMPARE(qRound(uptimeLabel->width()), qRound(temperatureLabel->width()));
    // 列宽由最长标签决定，最长标签本身不能被省略（说明测宽没低估）。
    QVERIFY(uptimeLabel->width() >= uptimeLabel->implicitWidth() - 0.5);

    bar.reset();
}

void DeviceStatusBarUITest::_testRepeatQuery()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    const QVariantList records = {
        recordRow(0, 7, QStringLiteral("正常"), QStringLiteral("ok"), 1234),
    };
    const QVariantMap batteryRow = deviceRow(6, QStringLiteral("battery"), QStringLiteral("电池"), 7,
                                             QStringLiteral("正常"), QStringLiteral("ok"), records);

    DeviceStatusBarFakeManager manager;
    manager.setDevices({batteryRow});

    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kDeviceStatusBarUrl)));
    QVERIFY2(!component.isError(), qPrintable(component.errorString()));
    QScopedPointer<QObject> bar(component.create());
    QVERIFY(bar);
    QQuickItem* barItem = qobject_cast<QQuickItem*>(bar.data());
    QVERIFY(barItem);
    barItem->setParentItem(_window->contentItem());
    barItem->setWidth(288);
    bar->setProperty("manager", QVariant::fromValue(static_cast<QObject*>(&manager)));
    QTRY_COMPARE_WITH_TIMEOUT(bar->property("_count").toInt(), 1, TestTimeout::shortDuration());

    // 先走一次点击查询，打开结果框
    callQml(bar.data(), "_requestQuery", batteryRow);
    QCOMPARE(manager.queriedCodes, QList<int>({6}));
    manager.finishQuery(6, true);
    QTRY_VERIFY_WITH_TIMEOUT(bar->property("_dialogOpen").toBool(), TestTimeout::shortDuration());
    QCOMPARE(manager.queriedCodes.size(), 1);

    // 勾选「间隔 1 秒查询」⇒ 1 s 后自动再发一次，结果框保持打开
    callQml(bar.data(), "_setRepeatEnabled", true);
    QTRY_COMPARE_WITH_TIMEOUT(manager.queriedCodes.size(), 2, 3000);
    QCOMPARE(manager.queriedCodes.last(), 6);
    QVERIFY(bar->property("_dialogOpen").toBool());

    // 收到本次结果 ⇒ 再等 1 s 排下一拍（不是固定周期）
    manager.finishQuery(6, true);
    QTRY_COMPARE_WITH_TIMEOUT(manager.queriedCodes.size(), 3, 3000);

    // 取消勾选后不再发
    callQml(bar.data(), "_setRepeatEnabled", false);
    manager.finishQuery(6, true);
    QTest::qWait(kRepeatSilenceMs);
    QCOMPARE(manager.queriedCodes.size(), 3);

    bar.reset();
}

void DeviceStatusBarUITest::_testOpsShellLoads()
{
    startUI();
    if (QTest::currentTestFailed())
        return;

    // 只验「骨架能加载」：`OpsShell.qml` 是 OpsView / RomView 的公共根，右侧边栏、
    // 设备状态条、仪表块三者的锚点关系都在它里面。加载期任何一处绑定错（如
    // 「DeviceStatusBar is not a type」「Cannot assign to non-existent property」）
    // 都会让整个视图打不开 —— 这一格就是为了在无语料的情况下也能发现那种错。
    // 单独实例化骨架时**没有视图侧的上下文**（`_selectedTask` 之外还有 FlyView 的
    // `guidedController`、工具条按钮的 `buttonText` 等），这些绑定会连锁抛
    // `TypeError: … of undefined` —— 那是"少了宿主"的必然噪声，不是骨架本身坏了。
    // ⇒ 只吞**引用 undefined 的 TypeError**，且只在本格；类型不存在的加载错误
    // （`X is not a type` / `Cannot assign to non-existent property`）仍会让本格变红。
    ignoreLogMessage(
        "default", QtWarningMsg,
        QRegularExpression(QStringLiteral("TypeError: (Value is undefined and could not be converted to an object"
                                          "|Cannot read property .* of undefined)")));

    static const char* kOpsShellUrl = "qrc:/qml/QGroundControl/OpsView/OpsShell.qml";
    QQmlComponent component(_engine, QUrl(QString::fromLatin1(kOpsShellUrl)));
    QVERIFY2(!component.isError(),
             qPrintable(QStringLiteral("加载 %1 失败：%2").arg(QLatin1String(kOpsShellUrl), component.errorString())));

    QScopedPointer<QObject> shell(component.create());
    QVERIFY2(shell, qPrintable(QStringLiteral("实例化失败：%1").arg(component.errorString())));

    // ---- 几何判据（用户 2026-12-01：「按照右边栏的宽度调整，两端都对齐右边栏的两边」）----
    // 骨架必须真的参与布局才会解锚点 ⇒ 挂进窗口并给一个确定尺寸。
    QQuickItem* shellItem = qobject_cast<QQuickItem*>(shell.data());
    QVERIFY(shellItem);
    shellItem->setParentItem(_window->contentItem());
    shellItem->setWidth(900);
    shellItem->setHeight(600);

    QQuickItem* bar = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((bar = shellItem->findChild<QQuickItem*>(QStringLiteral("deviceStatusBar"))) != nullptr,
                             TestTimeout::shortDuration());

    // 右栏右缘贴窗口右缘、宽 = 骨架的 `rightPanelWidth` ⇒
    //   条的 x（映射到骨架坐标）= 900 − 右栏宽，条宽 = 右栏宽。
    // 只判「宽 == 某个常量」挡不住"又缩回仪表宽度"：这里比的正是右栏自己的宽度。
    const qreal panelWidth = shell->property("rightPanelWidth").toReal();
    QVERIFY2(panelWidth > 0, "rightPanelWidth 未求出");
    QTRY_COMPARE_WITH_TIMEOUT(bar->mapToItem(shellItem, QPointF(0, 0)).x(), 900.0 - panelWidth,
                              TestTimeout::shortDuration());
    QTRY_COMPARE_WITH_TIMEOUT(bar->width(), panelWidth, TestTimeout::shortDuration());
    // 底边与右栏底（=窗口底）齐平
    QTRY_COMPARE_WITH_TIMEOUT(bar->mapToItem(shellItem, QPointF(0, bar->height())).y(), 600.0,
                              TestTimeout::shortDuration());
}
