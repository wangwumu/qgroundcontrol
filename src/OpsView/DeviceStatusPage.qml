import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// @brief 设备状态页（mavlink_devices v1：80010 SUMMARY + 80012 查询响应）。
///
/// 数据源：当前活动载具的 `DeviceStatusManager`（Vehicle.deviceStatus）。
/// 文案全部来自 `device_catalog.json`（名称/分组）与 DeviceStatusManager 的状态映射，
/// 本文件**不写裸枚举码**（01 §6.5）：`000` 类别由管理端过滤，状态文字由
/// `statusText()` 单点给出，这里只按 `statusLevel` 选颜色。
///
/// 打开方式：SelectViewDropdown →「设备状态」→ MainWindow.showDeviceStatusPage()
/// （toolDrawer 全页容器）。未连接飞机时页面只显示提示，不发查询。
Rectangle {
    id: root
    color: qgcPal.window

    readonly property var  _vehicle: QGroundControl.multiVehicleManager.activeVehicle
    readonly property var  _manager: _vehicle ? _vehicle.deviceStatus : null
    readonly property var  _rows:    _manager ? _manager.devices : []
    readonly property real _m:       ScreenTools.defaultFontPixelWidth

    property int _expandedCode: -1

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    function _statusColor(level) {
        switch (level) {
        case "ok":   return qgcPal.colorGreen
        case "warn": return qgcPal.colorOrange
        case "bad":  return qgcPal.colorRed
        default:     return qgcPal.colorGrey
        }
    }

    function _summaryText() {
        if (!_vehicle) {
            return qsTr("未连接飞机")
        }
        if (!_manager || !_manager.summaryReceived) {
            return qsTr("尚未收到设备概要（80010）")
        }
        if (!_manager.manifestConfigured) {
            return qsTr("设备清单未配置（DEV_MANIFEST_VER=0）")
        }
        var age = _manager.summaryAgeSec
        var stale = _manager.summaryStale ? qsTr("（概要已过期，等待恢复）") : ""
        return qsTr("清单版本 v%1 · 概要 %2 秒前%3").arg(_manager.manifestVersion).arg(age).arg(stale)
    }

    ColumnLayout {
        anchors.fill:    parent
        anchors.margins: root._m
        spacing:         root._m * 0.75

        RowLayout {
            Layout.fillWidth: true
            spacing: root._m

            QGCLabel {
                text:           qsTr("设备状态")
                font.pointSize: ScreenTools.largeFontPointSize
            }
            QGCLabel {
                Layout.fillWidth: true
                text:             root._summaryText()
                elide:            Text.ElideRight
                color:            (root._manager && root._manager.summaryStale) ? qgcPal.warningText : qgcPal.text
            }
            QGCButton {
                text:    qsTr("刷新全部")
                enabled: root._manager && root._manager.summaryReceived
                onClicked: {
                    if (root._manager) {
                        root._manager.refreshAll()
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            height:           1
            color:            qgcPal.text
            opacity:          0.2
        }

        QGCLabel {
            Layout.fillWidth:    true
            Layout.alignment:    Qt.AlignHCenter
            horizontalAlignment: Text.AlignHCenter
            visible:             root._rows.length === 0
            wrapMode:            Text.WordWrap
            text:                root._manager && root._manager.summaryReceived
                                 ? qsTr("没有已安装的设备类别")
                                 : qsTr("等待飞机上报设备概要")
        }

        QGCFlickable {
            Layout.fillWidth:  true
            Layout.fillHeight: true
            contentHeight:      rowsColumn.height
            clip:              true

            ColumnLayout {
                id:      rowsColumn
                width:   parent.width
                spacing: root._m * 0.5

                Repeater {
                    model: root._rows

                    delegate: ColumnLayout {
                        id:     rowColumn
                        width:  rowsColumn.width
                        spacing: root._m * 0.25

                        readonly property var  _row:      modelData
                        readonly property bool _expanded: root._expandedCode === _row.code

                        RowLayout {
                            Layout.fillWidth: true
                            spacing:          root._m

                            QGCLabel {
                                text:           rowColumn._row.name
                                font.pointSize: ScreenTools.defaultFontPointSize
                                Layout.minimumWidth: root._m * 9
                            }
                            QGCLabel {
                                text:  rowColumn._row.group
                                color: qgcPal.colorGrey
                            }
                            QGCLabel {
                                text:  rowColumn._row.statusText
                                color: root._statusColor(rowColumn._row.statusLevel)
                                font.bold: true
                            }
                            QGCLabel {
                                color: qgcPal.colorGrey
                                text:  rowColumn._row.queryState === "querying"
                                       ? qsTr("查询中…")
                                       : (rowColumn._row.recordCount > 0
                                          ? qsTr("%1 条记录").arg(rowColumn._row.recordCount)
                                          : qsTr("未查询"))
                            }
                            QGCButton {
                                text: rowColumn._expanded ? qsTr("收起") : qsTr("详情")
                                onClicked: {
                                    if (rowColumn._expanded) {
                                        root._expandedCode = -1
                                    } else {
                                        root._expandedCode = rowColumn._row.code
                                        if (rowColumn._row.recordCount === 0 && root._manager) {
                                            root._manager.queryDeviceClass(rowColumn._row.code)
                                        }
                                    }
                                }
                            }
                        }

                        QGCLabel {
                            Layout.fillWidth: true
                            visible:          rowColumn._expanded
                                     && rowColumn._row.queryState === "failed"
                            color:            qgcPal.warningText
                            text:             qsTr("查询失败：%1").arg(rowColumn._row.queryError)
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            Layout.leftMargin: root._m * 2
                            visible:          rowColumn._expanded && rowColumn._row.records.length > 0
                            spacing:          root._m * 0.15

                            Repeater {
                                model: rowColumn._row.records

                                delegate: ColumnLayout {
                                    id:     recordColumn
                                    Layout.fillWidth: true
                                    spacing: root._m * 0.1

                                    /// 本记录；内层字段 Repeater 的 `modelData` 是字段，
                                    /// 这里先存一份，避免内层遮蔽。
                                    readonly property var _record: modelData

                                    RowLayout {
                                        Layout.fillWidth: true
                                        spacing:          root._m

                                        QGCLabel {
                                            text:  qsTr("实例 #%1").arg(recordColumn._record.instance)
                                            color: qgcPal.colorGrey
                                        }
                                        QGCLabel {
                                            text:  recordColumn._record.statusText
                                            color: root._statusColor(recordColumn._record.statusLevel)
                                        }
                                        QGCLabel {
                                            // 与右栏弹框一致：没有时间戳时显示「不可用」，不要整条隐藏。
                                            text:  recordColumn._record.timestampValid
                                                   ? qsTr("机载时刻 %1 ms").arg(recordColumn._record.timestampMs)
                                                   : qsTr("机载时刻不可用")
                                            color: qgcPal.colorGrey
                                        }
                                        QGCLabel {
                                            text:    qsTr("数值不可用")
                                            color:   qgcPal.warningText
                                            visible: recordColumn._record.valueInvalid
                                        }
                                        QGCLabel {
                                            Layout.fillWidth: true
                                        }
                                    }

                                    // 每个数据项独立一行（与右栏查询结果弹框一致）。
                                    Repeater {
                                        model: recordColumn._record.fields || []

                                        delegate: RowLayout {
                                            Layout.fillWidth: true
                                            Layout.leftMargin: root._m
                                            spacing:          root._m

                                            QGCLabel {
                                                Layout.minimumWidth: root._m * 6
                                                text:  modelData.name
                                                color: qgcPal.colorGrey
                                                elide: Text.ElideRight
                                            }
                                            QGCLabel {
                                                Layout.fillWidth: true
                                                // 不可用项（NaN/哨兵）用告警色；提示文案本身就是占位符，
                                                // 不再拼单位（否则出现「— °C」）。
                                                color:    modelData.valid ? qgcPal.text : qgcPal.warningText
                                                text:     modelData.valid && modelData.unit.length > 0
                                                          ? modelData.value + " " + modelData.unit
                                                          : modelData.value
                                                wrapMode: Text.Wrap
                                            }
                                        }
                                    }

                                    QGCLabel {
                                        Layout.fillWidth: true
                                        Layout.leftMargin: root._m
                                        color:    qgcPal.warningText
                                        visible:  (recordColumn._record.fields || []).length === 0
                                        text:     qsTr("字段解码失败")
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
