#pragma once

#include <QtCore/QObject>
#include <QtCore/QVariantList>

#include "QmlUITestBase.h"

/// `EscIndicator.qml` 只从 Vehicle 取两样东西：`deviceStatus`（设备状态红绿灯）与
/// `escs`（旧 ESC 流）。这里用最小替身，避免拉 MockLink 与整条遥测链。
class EscIndicatorFakeDeviceStatus : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool manifestConfigured READ manifestConfigured CONSTANT)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)

public:
    EscIndicatorFakeDeviceStatus(bool configured, const QVariantList& rows, QObject* parent = nullptr)
        : QObject(parent), _configured(configured), _rows(rows)
    {}

    bool manifestConfigured() const { return _configured; }

    QVariantList devices() const { return _rows; }

    /// 模拟「弹框已打开时重复查询返回了新记录」：`devices` 变化会重算 `_rows`，
    /// 随后再发一次 `classQueryFinished` 让弹框换行并长高。
    void setRows(const QVariantList& rows)
    {
        _rows = rows;
        emit devicesChanged();
    }

    Q_INVOKABLE void queryDeviceClass(int) {}

signals:
    void devicesChanged();
    void classQueryFinished(int code, bool ok);

private:
    bool _configured = false;
    QVariantList _rows;
};

/// 旧 ESC 流的最小形状：`_escs.count`。测试「_escRow 存在但 ESC 流为空」时 count=0。
class EscIndicatorFakeEscs : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int count READ count CONSTANT)

public:
    explicit EscIndicatorFakeEscs(int count, QObject* parent = nullptr) : QObject(parent), _count(count) {}

    int count() const { return _count; }

private:
    int _count = 0;
};

/// 电池委托读取的 Fact 形状：`rawValue` + 文本字段。`Connections` 会连
/// `rawValueChanged`（缺信号在严格模式下会记为失败），所以替身必须真声明它。
class EscIndicatorFakeFact : public QObject
{
    Q_OBJECT
    Q_PROPERTY(double rawValue READ rawValue NOTIFY rawValueChanged)
    Q_PROPERTY(QString valueString READ valueString CONSTANT)
    Q_PROPERTY(QString units READ units CONSTANT)
    Q_PROPERTY(QString enumStringValue READ enumStringValue CONSTANT)

public:
    explicit EscIndicatorFakeFact(double value, const QString& units = {}, const QString& enumText = {},
                                  QObject* parent = nullptr)
        : QObject(parent), _value(value), _units(units), _enumText(enumText)
    {}

    double rawValue() const { return _value; }
    QString valueString() const { return QString::number(_value); }
    QString units() const { return _units; }
    QString enumStringValue() const { return _enumText; }

signals:
    void rawValueChanged();

private:
    double  _value = 0;
    QString _units;
    QString _enumText;
};

/// `BatteryIndicator` 的委托只经 `VehiclesBattery` 的角色取值；这里给一组合法
/// Fact 形状（电量百分比、电压、充电状态 OK），够 `batteryVisual` 算出回退色。
class EscIndicatorFakeBattery : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject* id READ id CONSTANT)
    Q_PROPERTY(QObject* percentRemaining READ percentRemaining CONSTANT)
    Q_PROPERTY(QObject* voltage READ voltage CONSTANT)
    Q_PROPERTY(QObject* chargeState READ chargeState CONSTANT)

public:
    explicit EscIndicatorFakeBattery(double percent, QObject* parent = nullptr)
        : QObject(parent)
        , _idFact(new EscIndicatorFakeFact(1, {}, {}, this))
        , _percentFact(new EscIndicatorFakeFact(percent, QStringLiteral("%"), {}, this))
        , _voltageFact(new EscIndicatorFakeFact(11.1, QStringLiteral("V"), {}, this))
        // MAV_BATTERY_CHARGE_STATE_OK = 1 ⇒ 回退色按百分比阈值算。
        , _chargeStateFact(new EscIndicatorFakeFact(1, {}, QStringLiteral("Ok"), this))
    {}

    QObject* id() const { return _idFact; }
    QObject* percentRemaining() const { return _percentFact; }
    QObject* voltage() const { return _voltageFact; }
    QObject* chargeState() const { return _chargeStateFact; }

private:
    QObject* _idFact;
    QObject* _percentFact;
    QObject* _voltageFact;
    QObject* _chargeStateFact;
};

class EscIndicatorFakeVehicle : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject* deviceStatus READ deviceStatus CONSTANT)
    Q_PROPERTY(QObject* escs READ escs CONSTANT)

public:
    EscIndicatorFakeVehicle(QObject* deviceStatus, QObject* escs, QObject* parent = nullptr)
        : QObject(parent), _deviceStatus(deviceStatus), _escs(escs)
    {}

    QObject* deviceStatus() const { return _deviceStatus; }

    QObject* escs() const { return _escs; }

private:
    QObject* _deviceStatus = nullptr;
    QObject* _escs = nullptr;
};

/// 2026-12-06（MAVLink 周期下行裁剪实施方案 §4.2/§4.4）：
/// ESC 流裁掉后，螺旋桨图标改由设备状态 008 驱动。
///   · `_escRow` 存在 ⇒ showIndicator 由它决定，颜色取 `(statusCode >> 1) & 3`；
///   · `_escRow` 存在但 `_escs` 为空 ⇒ 不得出现误导性的「0 OK」；
///   · manifest 未配置 ⇒ 回退旧 `_escs` 路径，不得把「无数据」画成故障。
class EscIndicatorUITest : public QmlUITestBase
{
    Q_OBJECT

public:
    EscIndicatorUITest() = default;

private slots:
    void _testEscRowColorAndText();
    void _testNoZeroOkWhenEscStreamEmpty();
    void _testFallbackWhenManifestMissing();
    /// 电池/GPS 图标也引入了 `QGroundControl.OpsView` 导入与 `DeviceClassDialog`：
    /// 无载具时至少能加载，不能出现「is not a type / Cannot assign」这类整页打不开的错。
    void _testBatteryAndGpsIndicatorsLoad();
    /// 工具栏路径（`shell` 为空）的弹框：记录区撑高后必须仍在窗口内，「知道了」可关闭。
    void _testDialogFitsWindowAndCloses();
    /// 持有 OpsShell 时（OpsView/RomView），工具栏查询弹框必须贴右栏——与设备状态条
    /// 红绿灯查询窗同一算法（`OpsCommon.panelDialogX/Width`），不再按整窗居中。
    void _testDialogAlignsToRightPanelWhenShellProvided();
    /// `FlyViewToolBarIndicators` 必须把 `dialogShell` 注入到声明了该属性的指示器
    /// （GPS/电池/电调）；不认识的指示器不能被误赋值。
    void _testToolbarIndicatorsPropagateDialogShell();
    /// `FlyViewToolBarIndicators` 必须把 `selectedVehicle` 注入到声明了 `vehicle`
    /// 的指示器（GPS 族/电池/电调），且注入 null 时保持空态——不回退 activeVehicle
    /// （与右栏红绿灯同一口径：选中任务的飞机没建链就什么都不显示）。
    void _testToolbarIndicatorsPropagateVehicle();
    /// 派生类（`VehicleGPSIndicator`）不得重新声明 `_activeVehicle`：那会遮蔽基类
    /// 指向可注入 `vehicle` 的别名，多机下又退回 activeVehicle。这里直接验「注入
    /// `vehicle` ⇒ `_activeVehicle` 与 showIndicator 都跟着变」。
    void _testVehicleGpsIndicatorFollowsInjectedVehicle();
    /// `ESC_INFO` 条目数少于在线位图置位数时，健康检查不得 `get()` 越界（既有缺陷）。
    void _testEscHealthDoesNotOverreadEscList();
    /// 设备状态 005 行存在时，GPS 图标的**颜色**也必须跟 3-bit 状态走（与螺旋桨
    /// 同一判据）；行不存在时回退原来的文字色。
    void _testGpsIconFollowsDeviceStatusCode();
    /// 设备状态 006 行存在时，电池图标的**颜色**也必须跟 3-bit 状态走（覆盖电量
    /// 阈值色）；行不存在时回退电量阈值色（本案 30% ⇒ 黄）。
    void _testBatteryIconFollowsDeviceStatusCode();
    /// `FlyViewToolBarIndicators._injectInto` 必须把 `allowVehicleSelector` 注入给
    /// 声明了 `vehicleSelectorEnabled` 的组件（多机选择器）；OpsShell 下为 false。
    void _testInjectIntoHonoursSelectorGate();
};
