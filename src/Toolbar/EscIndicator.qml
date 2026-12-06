import QtQuick
import QtQuick.Controls

import QGroundControl
import QGroundControl.Controls
import QGroundControl.OpsView

Item {
    id:             control
    objectName:     "toolbar_escIndicator"
    anchors.top:    parent.top
    anchors.bottom: parent.bottom
    width:          escIndicatorRow.width

    // 2026-12-06（MAVLink 周期下行裁剪实施方案 §4.2）：ESC 流裁掉后 `_escs` 为空，
    // 螺旋桨图标改由设备状态红绿灯的 008 类别驱动。manifest 未配置 / 80010 未到时
    // `_escRow` 为 null，回退到旧的 `_escs` 路径，不得把「无数据」画成红色故障。
    readonly property var _deviceStatus: _activeVehicle ? _activeVehicle.deviceStatus : null
    readonly property var _escRow: {
        if (!_deviceStatus || !_deviceStatus.manifestConfigured) {
            return null
        }
        var rows = _deviceStatus.devices
        for (var i = 0; i < rows.length; ++i) {
            if (rows[i].code === 8) {
                return rows[i]
            }
        }
        return null
    }
    property bool showIndicator: _escRow !== null || !!(_escs && _escs.count > 0)

    /// 由 FlyViewToolBarIndicators 注入的宿主 OpsShell；非空时查询弹框贴右栏
    /// （与设备状态条的红绿灯查询窗同位置），为空时按窗口居中。
    property var dialogShell: null

    /// 本指示器描述的载具。缺省 = QGC 全局当前载具（FlyView 口径）；OpsShell 经
    /// FlyViewToolBar → FlyViewToolBarIndicators 注入「选中任务对应的载具」——可能为
    /// null（未选中/选中机未建链）⇒ 指示器空态，不回退 `activeVehicle`。多机同屏时
    /// 二者可以不是同一架，判据与右栏红绿灯、`UplinkLightIndicator` 一致。
    property var  vehicle:          QGroundControl.multiVehicleManager.activeVehicle
    readonly property var _activeVehicle: vehicle
    property var  _escs:            _activeVehicle ? _activeVehicle.escs : null

    // ESC status properties derived from vehicle data
    property int    _motorCount:        _escs && _escs.count > 0 ? _escs.get(0).count.rawValue : 0
    property int    _onlineBitmask:       _escs && _escs.count > 0? _escs.get(0).info.rawValue : 0

    property int    _onlineMotorCount:  _getOnlineMotorCount()
    property bool   _escHealthy:        _getEscHealthStatus()

    function _getOnlineMotorCount() {
        if (_motorCount === 0) return 0;

        let count = 0;
        let mask = _onlineBitmask;

        // Count all set bits in the bitmask
        while (mask) {
            count += mask & 1;
            mask >>= 1;
        }

        return count;
    }

    function _getEscHealthStatus() {
        // 无载具（OpsShell 未选中任务 / 选中机未建链）时 `_escs` 为 null：
        // 下面的 `_escs.count` 会在绑定里抛 TypeError。此时指示器本就隐藏，
        // 直接判不可用，不让错误污染日志。（2026-12-06 界面测试暴露）
        if (!_escs) return false

        // Health is good if all expected motors are online and have no failure flags
        if (_onlineMotorCount !== _motorCount) return false

        // Check failure flags for each motor (4 per group)
        // ‼️ 必须同时判 `index < _escs.count`：在线位图置位可能多于实际条目数，
        //    越界 `get()` 返回 null，读 `.failureFlags` 会在绑定里抛 TypeError。
        for (let index = 0; index < 4; index++) {
            if (index < _escs.count && (_onlineBitmask & (1 << index)) !== 0) { // Motor is online
                if (_escs.get(index).failureFlags > 0) { // Any failure flag set means unhealthy
                    return false
                }
            }
        }

        return true
    }

    /// 与 `DeviceStatusBar.qml` 文件头同一判据：取 statusCode 的 b2b1。
    /// `11` 绿 / `10` 蓝 / `01` 黄 / `00` 红。
    function _statusColor(statusCode) {
        switch ((statusCode >> 1) & 3) {
        case 3:  return qgcPal.colorGreen
        case 2:  return qgcPal.colorBlue
        case 1:  return qgcPal.colorYellow
        default: return qgcPal.colorRed
        }
    }

    function getEscStatusColor() {
        if (_escRow) {
            return _statusColor(_escRow.statusCode)
        }
        return _escHealthy ? qgcPal.colorGreen : qgcPal.colorRed
    }

    /// `_escRow` 存在时**不得**显示 `_onlineMotorCount` / `OK`：ESC 流裁掉后二者是
    /// `0` / `true`，会得到误导性的「0 OK」。
    /// 文案直接取 `DeviceStatusManager::statusText`（正常 / 严重降级 / 预警 /
    /// 故障不可用），不在这里另做一套映射：`qsTr("OK")` 在中文环境会译成「确定」，
    /// 与 WARN/CRIT 混排正是两套文案打架。
    function _statusText() {
        if (!_escRow) {
            return _escHealthy ? qsTr("OK") : qsTr("ERR")
        }
        return _escRow.statusText || ""
    }

    QGCPalette { id: qgcPal }

    Row {
        id:             escIndicatorRow
        anchors.top:    parent.top
        anchors.bottom: parent.bottom
        spacing:        ScreenTools.defaultFontPixelWidth / 2

        QGCColoredImage {
            id:                 escIcon
            objectName:         "escIcon"
            width:              height
            anchors.top:        parent.top
            anchors.bottom:     parent.bottom
            source:             "/qmlimages/EscIndicator.svg"
            fillMode:           Image.PreserveAspectFit
            sourceSize.height:  height
            // 方案 §4.7：图标的**颜色**也要跟 008 的 3-bit 状态走（只改文字不够——
            // 扫图标的人看不到降级）。回退路径（无 008 行）保持原来的文字色。
            color:              _escRow ? getEscStatusColor() : qgcPal.text
        }

        Column {
            id:                     escValuesColumn
            anchors.verticalCenter: parent.verticalCenter
            spacing:                0

            QGCLabel {
                objectName:                 "escCountLabel"
                anchors.horizontalCenter:   parent.horizontalCenter
                // 走 `_escRow` 时台数来自 ESC 流，裁掉后恒为 0：隐藏，不画「0」。
                visible:                    _escRow === null
                color:                      qgcPal.text
                text:                       _onlineMotorCount.toString()
                font.pointSize:             ScreenTools.smallFontPointSize
            }

            QGCLabel {
                objectName:     "escStatusLabel"
                color:          getEscStatusColor()
                text:           _statusText()
                font.pointSize: ScreenTools.smallFontPointSize
            }
        }
    }

    MouseArea {
        anchors.fill:   parent
        onClicked: {
            if (control._escRow) {
                classDialog.openFor(8)
            } else {
                mainWindow.showIndicatorDrawer(escIndicatorPage, control)
            }
        }
    }

    // 有宿主 OpsShell 时弹框贴右栏（与设备状态条的红绿灯查询窗同位同宽）；
    // 没有（FlyView / 界面测试）时按窗口居中 —— 工具栏图标不在 OpsShell 右栏内，
    // 必须给窗口级 parent，否则弹框会贴在这个几像素宽的图标上。
    readonly property var _overlay: Overlay.overlay

    DeviceClassDialog {
        id:         classDialog
        objectName: "deviceClassDialog"
        manager:    control._deviceStatus
        shell:      control.dialogShell
        parent:     control.dialogShell ? control.dialogShell : control._overlay
    }

    Component {
        id: escIndicatorPage

        EscIndicatorPage { }
    }
}
