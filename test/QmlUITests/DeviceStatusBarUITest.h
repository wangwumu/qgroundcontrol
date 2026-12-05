#pragma once

#include <QtCore/QList>
#include <QtCore/QObject>
#include <QtCore/QVariantList>

#include "QmlUITestBase.h"

/// `DeviceStatusBar.qml` 只需要 `DeviceStatusManager` 的几样东西：
/// `devices`（属性 + NOTIFY）、`integrityStatus/Text/Level`（虚拟类 015 固定块）、
/// `queryDeviceClass()`、`classQueryFinished()`。
/// 这里用最小替身，避免为一条纯界面逻辑拉 MockLink 与遥测链。
class DeviceStatusBarFakeManager : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)
    Q_PROPERTY(int integrityStatus READ integrityStatus NOTIFY summaryChanged)
    Q_PROPERTY(QString integrityText READ integrityText NOTIFY summaryChanged)
    Q_PROPERTY(QString integrityLevel READ integrityLevel NOTIFY summaryChanged)

public:
    explicit DeviceStatusBarFakeManager(QObject* parent = nullptr) : QObject(parent) {}

    QVariantList devices() const { return _devices; }

    int integrityStatus() const { return _integrityStatus; }

    QString integrityText() const { return _integrityText; }

    QString integrityLevel() const { return _integrityLevel; }

    void setDevices(const QVariantList& rows)
    {
        _devices = rows;
        emit devicesChanged();
    }

    /// -1 = 未知（只收到 type=0）；1/3/7 = 危机/无法评估/完好。
    void setIntegrity(int status, const QString& text, const QString& level)
    {
        _integrityStatus = status;
        _integrityText = text;
        _integrityLevel = level;
        emit summaryChanged();
    }

    Q_INVOKABLE void queryDeviceClass(int code) { queriedCodes.append(code); }

    /// 测试侧模拟「一个类别的查询终结」（拼页完成 / 放弃）。
    void finishQuery(int code, bool ok) { emit classQueryFinished(code, ok); }

    /// 被界面要求查询过的类别，按请求顺序。
    QList<int> queriedCodes;

signals:
    void devicesChanged();
    void summaryChanged();
    void classQueryFinished(int code, bool ok);

private:
    QVariantList _devices;
    int _integrityStatus = -1;
    QString _integrityText;
    QString _integrityLevel;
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
    /// 虚拟类 015 人为固定在**第一位**（用户 2026-12-01 要求）：未知（只收到 type=0）时不占位；
    /// 有值时与物理类等宽、带自己的图标，颜色仍由 `(statusCode >> 1) & 3` 决定。
    /// 悬停文案只描述设备完好性，不出现「虚拟」这类实现细节。
    void _testIntegrityBlock();
    void _testClickWaitsForClassQueryFinished();
    /// 「间隔 1 秒查询」勾选后：收到本次结果等 1 s 再发下一次；框保持打开；
    /// 取消勾选或关框即停，且关框后在途查询的完成信号不得把框重新弹开。
    void _testRepeatQuery();
    /// OpsShell 里那一处集成（`instrumentsBlock` 锚在条上、条锚在右栏底）能不能加载：
    /// 骨架加载失败 = 整个 Ops/Rom 视图打不开，比条本身画得对不对严重得多。
    void _testOpsShellLoads();
};
