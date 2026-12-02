import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

import "OpsCommon.js" as OpsCommon

/*!
    \qmltype DeviceStatusBar
    \brief 设备状态条（OpsView / RomView 右栏，飞行仪表下方一行等宽色块）。

    用户 2026-11-30 要求：按**实际画出的色块数** `_slots`（`DeviceStatusManager.devices`
    的已装备行数 + 完好性块 015；`000` 已由管理端过滤）**均分**整条宽度，每类一块。
    ‼️ 不是按 `devices` 行数均分：虚拟类 015 不在 `devices` 里，但占用一个色块。
    条的宽度**由父项锚点给出**——OpsShell 里是右栏通栏、左右两边贴右栏
    两条边（2026-12-01 用户订正）；本组件只管把 `width` 均分，不自己定宽。
    块底色取该 3-bit 状态码的 **b2b1（bit2 为高位）**：

        `11` → 绿（`OK` = `111`）
        `10` → 蓝（`CRITICAL` = `101`）
        `01` → 黄（`WARN` = `011`）
        `00` → 红（`FAIL` = `001`）

    ‼️ 这里**不**用 `statusLevel`：它把 `3`(WARN) 与 `5`(CRITICAL) 都归 `warn`
    （见 `DeviceStatusManager::statusLevel`），分不出蓝/黄两档。色是用户按位定义的，
      判据只有 `(statusCode >> 1) & 3`。

    图标是白色线条 SVG，文件名 `<编号>-<key>.svg`（`resources/device_icons/`，
    已注册为 `/res/device_icons/…`）。**不给 catalog 加 icon 字段**：那份 JSON 由 dc
    工具生成，加了会被下次生成冲掉；`code` + `key` 已在行里，路径是纯拼装。

    交互：悬停显示中文名；点击发起该类别的 80011 查询，**多页组合完成**后
    （`classQueryFinished`，不是收到第一页就弹）再弹 `OpsDialog` 显示格式化结果。
    重试期间不算完成；重试耗尽或超时按失败框显示。界面侧另有兜底超时，防
    「查询根本发不出去」（未建链时 `_sendQuery` 只重新入队、不发信号）。

    虚拟类 `015`（设备完好性）**人为固定为第一位**（左端，用户 2026-12-01 要求）：
    它不在 `devices` 行里（无实例、无查询入口），状态只来自 SUMMARY_V2 的 bit29。
    与物理类同宽同高、带自己的图标（`015-device_integrity.svg`）。
    未知（只收到 type=0 / 概要过期）时不画这一块，物理类回到从 0 起的排布；
    `111` 绿 / `100` 红 / 可选 `110` 黄。
*/
Rectangle {
    id: root

    /// 当前选中载具的 `DeviceStatusManager`（OpsShell 注入）。
    property var manager: null
    /// 宿主 OpsShell：弹框宽度/位置与右栏对齐要用它。
    property var shell: null

    /// 条高：与底部状态栏同高（用户要求「高度与状态栏相同」）。
    readonly property real _barHeight: ScreenTools.statusBarHeightFor(shell ? shell.height : 0)

    /// 未收到 SUMMARY（无已装备类别、完好性也未知）时高度收为 0，不在仪表下方留一条空带。
    /// ‼️ 判据是 `_slots` 不是 `_count`：收到 V2 后即使没有物理类，只有虚拟类 015
    ///    也要显示（否则 `111` 的绿块在"无已知设备"的飞机上永远不出现）。
    height: _slots > 0 ? _barHeight : 0
    color: "transparent"

    readonly property var  _rows:    manager ? manager.devices : []
    readonly property int  _count:   _rows.length

    /// 虚拟类 `015` 设备完好性：固定在**第一位**，不参与 devices 行（无实例、无查询）。
    /// -1 = 未知（只收到 type=0 / 概要过期）；不显示「未知」块，只留物理类色块。
    readonly property int  _integrity:      manager ? manager.integrityStatus : -1
    readonly property bool _integrityKnown: _integrity >= 0
    readonly property int  _slots:  _count + (_integrityKnown ? 1 : 0)
    readonly property real _blockW: _slots > 0 ? width / _slots : 0

    /// 虚拟类块的图标：路径规则与物理类相同（`<编号>-<key>.svg`，见 `_iconFor`），
    /// 但 015 不在 `devices` 行里，没有行对象可取 code/key，故在此拼死。
    /// 换图标时**文件名要与 `device_catalog.json` 的 code/key 对齐**，别另起一套命名。
    readonly property string _integrityIcon:
        "/res/device_icons/015-device_integrity.svg"

    /// 悬停文案：只描述"整机设备是否可用"，不出现"虚拟"这类实现细节
    /// （用户 2026-12-01：「别用『虚拟设备』之类的」）。
    /// 状态词仍由 `DeviceStatusManager::integrityText` 单点给出，这里只拼前缀。
    readonly property string _integrityTooltip:
        manager ? qsTr("设备完好性：%1").arg(manager.integrityText) : ""

    /// 兜底超时：3 s 分页超时 × 3 次尝试 + 1 s + 2 s 退避 = 12 s（03 §6.2），
    /// 再加 100 ms 查询排队余量。manager 的失败信号必须早于此值，否则界面先弹框。
    readonly property int _pendingTimeoutMs: 14000

    QGCPalette { id: qgcPal; colorGroupEnabled: true }

    // ---- 状态码 → 颜色（用户定义：取 b2b1，不是 statusLevel）----
    function _colorFor(statusCode) {
        switch ((statusCode >> 1) & 3) {
        case 3:  return qgcPal.colorGreen
        case 2:  return qgcPal.colorBlue
        case 1:  return qgcPal.colorYellow
        default: return qgcPal.colorRed
        }
    }

    function _iconFor(row) {
        return "/res/device_icons/" + ("000" + row.code).slice(-3) + "-" + row.key + ".svg"
    }

    function _rowFor(code) {
        for (var i = 0; i < _rows.length; ++i) {
            if (_rows[i].code === code) {
                return _rows[i]
            }
        }
        return null
    }

    // ---- 点击查询 → 等组合完成 → 弹框 ----
    property int  _pendingCode: -1
    property var  _dlgRow: null
    property bool _dlgOk: false

    function _requestQuery(row) {
        if (!manager) {
            return
        }
        _pendingCode = row.code
        _dlgRow = null
        _dlgOk = false
        // 上一轮的标题不能留下：若该类别在结果到达前从 devices 里消失，`_showResult`
        // 找不到行、标题会沿用上一次的类别名。
        _dlgTitle = ""
        _pendingTimer.restart()
        manager.queryDeviceClass(row.code)
    }

    function _showResult(code, ok) {
        _pendingCode = -1
        _pendingTimer.stop()
        _dlgRow = _rowFor(code)
        _dlgOk = ok
        if (_dlgRow) {
            // `name` 行随 devicesChanged 重建，弹框标题另存一份，避免行消失后标题跟着空。
            _dlgTitle = _dlgRow.name
        }
        _resultDialog.open()
    }

    property string _dlgTitle: ""

    /// 结果框是否已打开（界面测试的判据；运行期无其它用途）。
    readonly property bool _dialogOpen: _resultDialog.opened

    /// 第 `i` 块的 Item（界面测试入口）。取委托只能用 `Repeater.itemAt()`：
    /// 委托根的 `objectName` 虽然设了，但宿主侧按名字找不到 —— 2026-12-01 实测
    /// `barItem->findChild<QQuickItem*>("deviceBlock_1")` 返回空指针，而 `itemAt(0)`
    /// 读到的同一个对象 `objectName` 正是 `deviceBlock_1`。原因未查明，别把判据建在
    /// `findChild` 上。
    function _blockAt(i) {
        return blocksRepeater.itemAt(i)
    }

    Connections {
        target: root.manager
        function onClassQueryFinished(code, ok) {
            if (code === root._pendingCode) {
                root._showResult(code, ok)
            }
        }
    }

    Timer {
        id: _pendingTimer
        interval: root._pendingTimeoutMs
        repeat: false
        onTriggered: {
            if (root._pendingCode >= 0) {
                root._showResult(root._pendingCode, false)
            }
        }
    }

    Row {
        anchors.fill: parent
        visible: root._slots > 0

        // 虚拟类 015（设备完好性）固定在**第一位**：无实例、无查询入口，
        // 只有一色块 + 图标 + 悬停文案。颜色映射与物理类相同（111 绿 / 100 红 / 110 黄），
        // 判据仍是 (statusCode >> 1) & 3。
        Item {
            objectName: "deviceIntegrityBlock"
            readonly property color _fillColor: root._colorFor(root._integrity)

            visible: root._integrityKnown
            width:  root._integrityKnown ? root._blockW : 0
            height: root.height

            Rectangle {
                id: integrityFill
                objectName: "deviceIntegrityFill"
                anchors.fill: parent
                // 与右侧第一块物理类留 1 px 缝；它独占整条时不留（否则右端多一条空缝）。
                anchors.rightMargin: root._count > 0 ? 1 : 0
                color: parent._fillColor
            }

            Image {
                objectName: "deviceIntegrityIcon"
                anchors.centerIn: integrityFill
                // 尺寸公式与物理类图标逐字相同：块窄时随块缩，白色线条为深色块而画。
                width:  Math.max(6, Math.round(Math.min(integrityFill.width, integrityFill.height) * 0.62))
                height: width
                source: root._integrityIcon
                sourceSize.width:  width * 2
                sourceSize.height: height * 2
                fillMode: Image.PreserveAspectFit
                smooth: true
            }

            MouseArea {
                id: integrityHoverArea
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.ArrowCursor
            }

            ToolTip.visible: integrityHoverArea.containsMouse
            ToolTip.delay:   400
            ToolTip.text:    root._integrityTooltip
        }

        Repeater {
            id: blocksRepeater
            model: root._rows

            delegate: Item {
                id: block

                // 界面测试按编号找块（`deviceBlock_<code>` / `deviceBlockFill_<code>`）。
                objectName: "deviceBlock_" + modelData.code

                readonly property var _row: modelData
                /// 非末块右留 1 px，避免两色直接相接糊成一块。
                /// 虚拟类固定在第一位 ⇒ 最后一个物理块**永远是最后一个槽位**，故不再看 `_integrityKnown`。
                readonly property int _gap: index === root._count - 1 ? 0 : 1
                // 测试直接读这两个值（比穿透到 Rectangle/Image 的子项更稳）。
                readonly property color  _fillColor:  root._colorFor(block._row.statusCode)
                readonly property string _iconSource: root._iconFor(block._row)

                width:  root._blockW
                height: root.height

                Rectangle {
                    id: fill
                    objectName: "deviceBlockFill_" + block._row.code
                    anchors.fill: parent
                    anchors.rightMargin: block._gap
                    color: block._fillColor
                }

                Image {
                    objectName: "deviceIcon_" + block._row.code
                    anchors.centerIn: fill
                    // 块窄（20 类时约 13 px）时图标随块缩，不溢出；白色线条本就为深色块而画。
                    width:  Math.max(6, Math.round(Math.min(fill.width, fill.height) * 0.62))
                    height: width
                    source: block._iconSource
                    sourceSize.width:  width * 2
                    sourceSize.height: height * 2
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                }

                MouseArea {
                    id: hoverArea
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: root.manager !== null
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root._requestQuery(block._row)
                }

                ToolTip.visible: hoverArea.containsMouse
                ToolTip.delay:   400
                ToolTip.text:    block._row.name
            }
        }
    }

    // ---- 查询结果弹框（多页组合完成后才弹：见 classQueryFinished）----
    OpsDialog {
        id: _resultDialog
        parent: root.shell ? root.shell : root
        width: root.shell
               ? OpsCommon.panelDialogWidth(root.shell.rightPanelWidth, root.shell.width,
                                            root.shell.dialogLeftGap, root.shell.dialogRightGap)
               : Math.round(320 * ScreenTools.uiTextScaleFactor)
        x: root.shell
           ? OpsCommon.panelDialogX(root.shell.rightPanelWidth, root.shell.width, root.shell.dialogLeftGap)
           : 0
        y: root.shell ? Math.max(0, Math.round((root.shell.height - height) / 2)) : 0
        title: root._dlgTitle
        modal: true
        closePolicy: Popup.NoAutoClose

        function _levelColor(level) {
            switch (level) {
            case "ok":   return "#4cc38a"
            case "warn": return "#ffc107"
            case "bad":  return "#ff6b6b"
            default:     return "#9fb3d4"
            }
        }

        ColumnLayout {
            width: parent.width
            spacing: Math.round(8 * ScreenTools.uiTextScaleFactor)

            Text {
                Layout.fillWidth: true
                color: "#e6edf7"
                font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                text: {
                    if (!root._dlgRow) {
                        return qsTr("查询未返回结果")
                    }
                    var lines = [qsTr("类别状态：%1").arg(root._dlgRow.statusText)]
                    if (root._dlgOk) {
                        lines.push(qsTr("记录：%1 条").arg(root._dlgRow.records.length))
                    } else {
                        lines.push(qsTr("查询失败：%1").arg(root._dlgRow.queryError || qsTr("未知原因")))
                    }
                    return lines.join("\n")
                }
            }

            // 逐字段成行后记录区可能很高（GPS：2 条 × 20 项）。弹框是 NoAutoClose
            // 模态框，若内容撑出屏幕，「知道了」会被推出可视区、用户无法关闭 ——
            // 因此记录区必须限高并滚动。
            QGCFlickable {
                id: _recordsFlick

                Layout.fillWidth: true
                Layout.maximumHeight: Math.max(Math.round(120 * ScreenTools.uiTextScaleFactor),
                                               Math.min(Math.round(360 * ScreenTools.uiTextScaleFactor),
                                                        (root.shell ? root.shell.height : 700) * 0.55))
                Layout.preferredHeight: Math.min(contentHeight, Layout.maximumHeight)
                contentHeight: _recordsColumn.height
                clip: true

                ColumnLayout {
                    id: _recordsColumn
                    width: _recordsFlick.width
                    spacing: Math.round(8 * ScreenTools.uiTextScaleFactor)

                    Repeater {
                        model: root._dlgOk && root._dlgRow ? root._dlgRow.records : []

                        delegate: ColumnLayout {
                            id: recordColumn

                            /// 本记录（外层的 Repeater 模型项）。内层字段 Repeater 的 modelData
                            /// 是字段，所以这里先存一份，避免内层遮蔽。
                            readonly property var _record: modelData

                            Layout.fillWidth: true
                            spacing: Math.round(3 * ScreenTools.uiTextScaleFactor)

                            Text {
                                Layout.fillWidth: true
                                font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                                font.bold: true
                                wrapMode: Text.Wrap
                                color: _resultDialog._levelColor(recordColumn._record.statusLevel)
                                text: {
                                    var r = recordColumn._record
                                    var s = qsTr("实例 #%1 · %2").arg(r.instance).arg(r.statusText)
                                    s += r.timestampValid
                                         ? qsTr(" · 机载时刻 %1 ms").arg(r.timestampMs)
                                         : qsTr(" · 机载时刻不可用")
                                    if (r.valueInvalid) {
                                        s += qsTr(" · 数值不可用")
                                    }
                                    return s
                                }
                            }

                            // 每个数据项独立一行：左=协议字段名，右=值 + 单位。
                            Repeater {
                                model: recordColumn._record.fields || []

                                delegate: RowLayout {
                                    Layout.fillWidth: true
                                    spacing: Math.round(8 * ScreenTools.uiTextScaleFactor)

                                    Text {
                                        Layout.preferredWidth: Math.round(recordColumn.width * 0.42)
                                        Layout.alignment: Qt.AlignTop
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        color: "#9fb3d4"
                                        elide: Text.ElideRight
                                        text: modelData.name
                                    }
                                    Text {
                                        objectName: "_deviceFieldValue"
                                        Layout.fillWidth: true
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        // 不可用项（NaN/哨兵）用告警色；提示文案本身就是占位符，
                                        // 不再拼单位（否则出现「— °C」）。
                                        color: modelData.valid ? "#e6edf7" : "#ffc107"
                                        wrapMode: Text.Wrap
                                        text: modelData.valid && modelData.unit.length > 0
                                              ? modelData.value + " " + modelData.unit
                                              : modelData.value
                                    }
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                color: "#ffc107"
                                visible: (recordColumn._record.fields || []).length === 0
                                text: qsTr("字段解码失败")
                            }
                        }
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Item { Layout.fillWidth: true }
                OpsDialogButton {
                    text: qsTr("知道了")
                    kind: "cancel"
                    onClicked: _resultDialog.close()
                }
            }
        }
    }
}
