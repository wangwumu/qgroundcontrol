import QtQuick
import QtQuick.Controls

import QGroundControl
import QGroundControl.Controls
import QGroundControl.OpsView

// Used as the base class control for nboth VehicleGPSIndicator and RTKGPSIndicator

Item {
    id:             control
    width:          gpsIndicatorRow.width
    anchors.top:    parent.top
    anchors.bottom: parent.bottom

    /// 本指示器描述的载具。缺省 = QGC 全局当前载具（FlyView 口径）；OpsShell 经
    /// FlyViewToolBar → FlyViewToolBarIndicators 注入「选中任务对应的载具」——可能为
    /// null（未选中/选中机未建链）⇒ 指示器空态，不回退 `activeVehicle`。多机同屏时
    /// 二者可以不是同一架，判据与右栏红绿灯、`UplinkLightIndicator` 一致。
    property var    vehicle:        QGroundControl.multiVehicleManager.activeVehicle
    readonly property var _activeVehicle: vehicle
    property bool   _rtkConnected:  QGroundControl.gpsRtk.connected.value

    // 2026-12-06（MAVLink 周期下行裁剪实施方案 §4.3）：`VehicleGPSIndicator`
    // 打开本开关后，点击改开设备状态 005 查询窗；未配置 / 80010 未到时回退原页面。
    // 基类同时被 RTKGPSIndicator 继承，默认关闭，保持其行为不变。
    property bool   deviceClassQueryEnabled: false
    /// 由 FlyViewToolBarIndicators 注入的宿主 OpsShell；非空时查询弹框贴右栏
    /// （与设备状态条的红绿灯查询窗同位置），为空时按窗口居中。
    property var    dialogShell: null
    readonly property var _deviceStatus: _activeVehicle ? _activeVehicle.deviceStatus : null
    readonly property var _gpsRow: {
        if (!_deviceStatus || !_deviceStatus.manifestConfigured) {
            return null
        }
        var rows = _deviceStatus.devices
        for (var i = 0; i < rows.length; ++i) {
            if (rows[i].code === 5) {
                return rows[i]
            }
        }
        return null
    }
    readonly property var _overlay: Overlay.overlay

    /// 与 `DeviceStatusBar.qml` / `EscIndicator.qml` 同一判据：取 statusCode 的 b2b1。
    /// `11` 绿 / `10` 蓝 / `01` 黄 / `00` 红。`statusLevel` 分不出蓝/黄，不能用。
    function _statusColor(statusCode) {
        switch ((statusCode >> 1) & 3) {
        case 3:  return qgcPal.colorGreen
        case 2:  return qgcPal.colorBlue
        case 1:  return qgcPal.colorYellow
        default: return qgcPal.colorRed
        }
    }

    QGCPalette { id: qgcPal }

    Row {
        id:             gpsIndicatorRow
        anchors.top:    parent.top
        anchors.bottom: parent.bottom
        spacing:        ScreenTools.defaultFontPixelWidth / 2

        Row {
            anchors.top:    parent.top
            anchors.bottom: parent.bottom
            spacing:        -ScreenTools.defaultFontPixelWidth / 2

            QGCLabel {
                id:                     gpsLabel
                rotation:               90
                text:                   qsTr("RTK")
                color:                  qgcPal.text
                anchors.verticalCenter: parent.verticalCenter
                visible:                _rtkConnected
            }

            QGCColoredImage {
                id:                 gpsIcon
                objectName:         "gpsIcon"
                width:              height
                anchors.top:        parent.top
                anchors.bottom:     parent.bottom
                source:             "/qmlimages/Gps.svg"
                fillMode:           Image.PreserveAspectFit
                sourceSize.height:  height
                opacity:            (_activeVehicle && _activeVehicle.gps.count.value >= 0) ? 1 : 0.5
                // 方案 §4.7：005 行存在时图标颜色跟 3-bit 状态走（与螺旋桨一致）；
                // 未配置 / 80010 未到（无行）时保持原来的文字色，不冒充状态色。
                color:              _gpsRow ? _statusColor(_gpsRow.statusCode) : qgcPal.text
            }
        }

        Column {
            id:                     gpsValuesColumn
            anchors.verticalCenter: parent.verticalCenter
            visible:                _activeVehicle && !isNaN(_activeVehicle.gps.hdop.value)
            spacing:                0

            QGCLabel {
                anchors.horizontalCenter:   hdopValue.horizontalCenter
                color:              qgcPal.text
                text:               _activeVehicle ? _activeVehicle.gps.count.valueString : ""
            }

            QGCLabel {
                id:     hdopValue
                color:  qgcPal.text
                text:   _activeVehicle ? _activeVehicle.gps.hdop.value.toFixed(1) : ""
            }
        }
    }

    MouseArea {
        anchors.fill:   parent
        onClicked: {
            if (control.deviceClassQueryEnabled && control._gpsRow) {
                classDialog.openFor(5)
            } else {
                mainWindow.showIndicatorDrawer(gpsIndicatorPage, control)
            }
        }
    }

    DeviceClassDialog {
        id:         classDialog
        objectName: "deviceClassDialog"
        manager:    control._deviceStatus
        // 有右栏宿主时与设备状态条的红绿灯查询窗完全同位同宽（DeviceClassDialog
        // 内部按 `shell` 的三个几何属性算 x/width/y）；否则挂窗口级 overlay 居中。
        shell:      control.dialogShell
        parent:     control.dialogShell ? control.dialogShell : control._overlay
    }

    Component {
        id: gpsIndicatorPage

        GPSIndicatorPage { }
    }
}
