import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

GPSIndicator {
    objectName:     "toolbar_gpsIndicator"
    // ‼️ 不要在这里重新声明 `_activeVehicle`：基类已把它绑到可注入的 `vehicle` 上，
    //    派生类再声明一次会把注入值遮蔽掉（多机下又回到 activeVehicle）。
    // OpsShell 注入 null（未选中/未建链）时保持隐藏，不读 `.gps` 抛 TypeError。
    property bool showIndicator: _activeVehicle ? _activeVehicle.gps.telemetryAvailable : false

    // 2026-12-06：点击打开设备状态 005 查询窗（未配置 80010 时基类自动回退原页面）。
    deviceClassQueryEnabled: true
}
