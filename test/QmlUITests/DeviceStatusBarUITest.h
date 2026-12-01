#pragma once

#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QVariantList>

#include "QmlUITestBase.h"

/// `DeviceStatusBar.qml` 只需要 `DeviceStatusManager` 的三样东西：
/// `devices`（属性 + NOTIFY）、`queryDeviceClass()`、`classQueryFinished()`。
/// 这里用最小替身，避免为一条纯界面逻辑拉 MockLink 与遥测链。
class DeviceStatusBarFakeManager : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)

public:
    explicit DeviceStatusBarFakeManager(QObject* parent = nullptr) : QObject(parent) {}

    QVariantList devices() const { return _devices; }

    void setDevices(const QVariantList& rows)
    {
        _devices = rows;
        emit devicesChanged();
    }

    Q_INVOKABLE void queryDeviceClass(int code) { queriedCodes.append(code); }

    /// 测试侧模拟「一个类别的查询终结」（拼页完成 / 放弃）。
    void finishQuery(int code, bool ok) { emit classQueryFinished(code, ok); }

    /// 被界面要求查询过的类别，按请求顺序。
    QList<int> queriedCodes;

signals:
    void devicesChanged();
    void classQueryFinished(int code, bool ok);

private:
    QVariantList _devices;
};

/// 右栏设备状态条（OpsView / RomView 共用）的界面判据：
///   · 按已装备类别**均分**宽度，每类一块；
///   · 底色由 **bit1-bit2** 决定（`11`/`10`/`01`/`00` → 绿/蓝/黄/红），四档互不相同；
///   · 图标路径由 `<编号>-<key>.svg` 拼出，资源确实存在；
///   · 点击发起该类别查询，**等 `classQueryFinished`** 才弹结果框，别的类别的完成信号不弹。
class DeviceStatusBarUITest : public QmlUITestBase
{
    Q_OBJECT

public:
    DeviceStatusBarUITest() = default;

private slots:
    void _testBlocksAndColors();
    void _testClickWaitsForClassQueryFinished();
    /// OpsShell 里那一处集成（`instrumentsBlock` 锚在条上、条锚在右栏底）能不能加载：
    /// 骨架加载失败 = 整个 Ops/Rom 视图打不开，比条本身画得对不对严重得多。
    void _testOpsShellLoads();
};
