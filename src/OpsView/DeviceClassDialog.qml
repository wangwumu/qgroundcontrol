import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

import "OpsCommon.js" as OpsCommon

/*!
    \qmltype DeviceClassDialog
    \brief 设备类别 80011 查询结果弹框（可复用：设备状态条 / 工具栏图标）。

    从 `DeviceStatusBar.qml` 的 `_resultDialog` 抽出（2026-12-06，MAVLink 周期下行
    裁剪实施方案 §4.1）。搬家范围**不止弹框本身**：查询调度（`openFor` /
    `_showResult` / `classQueryFinished`）、超时与重试节拍、字段格式化（中文标签、
    秒、KB/s、2 位小数）都随之搬入，`DeviceStatusBar` 只保留色条本身。

    使用方式：

        DeviceClassDialog {
            id: classDialog
            manager: vehicle.deviceStatus
            shell:   opsShell          // 可为 null：以 `parent` 居中
            parent:  Overlay.overlay   // shell 为 null 时必须给窗口级 parent
        }
        classDialog.openFor(8)         // 008 = ESC

    ‼️ 方法名是 `openFor(code)`，**不是** `open(code)`：`OpsDialog` 继承自 `Dialog`，
    后者已有无参 `open()`；同名 QML 函数会把它盖掉，弹框根本打不开。
*/
OpsDialog {
    id: root

    /// 当前载具的 `DeviceStatusManager`（由调用点注入）。
    property var manager: null
    /// 宿主 OpsShell：弹框宽度/位置与右侧任务卡对齐要用它。null 时按 `parent` 居中。
    property var shell: null

    /// 兜底超时：3 s 分页超时 × 3 次尝试 + 1 s + 2 s 退避 = 12 s（03 §6.2），
    /// 再加 100 ms 查询排队余量。manager 的失败信号必须早于此值，否则界面先弹框。
    readonly property int _pendingTimeoutMs: 14000

    readonly property var _rows: manager ? manager.devices : []

    // ---- 查询状态 ----
    property int  _pendingCode: -1
    property int  _dlgCode: -1
    property var  _dlgRow: null
    property bool _dlgOk: false
    property string _dlgTitle: ""
    /// 「间隔 1 秒查询」勾选状态：勾选后每收到一次结果，再等 1 s 发下一次；
    /// 关框或取消勾选即停。
    property bool _repeatEnabled: false

    parent: shell ? shell : null
    width: shell
           ? OpsCommon.panelDialogWidth(shell.rightPanelWidth, shell.width,
                                        shell.dialogLeftGap, shell.dialogRightGap)
           : Math.round(320 * ScreenTools.uiTextScaleFactor)
    x: shell
       ? OpsCommon.panelDialogX(shell.rightPanelWidth, shell.width, shell.dialogLeftGap)
       : 0
    y: shell
       ? Math.max(0, Math.round((shell.height - height) / 2))
       : 0
    title: root._dlgTitle
    modal: true
    closePolicy: Popup.NoAutoClose

    /// 无 `shell`（工具栏图标）时按窗口居中并夹在 `parent` 内。
    /// ‼️ `y` 不能绑定到自身 `height`：内容随查询结果变化时会反复触发布局
    /// （实测 `possible QQuickItem::polish() loop`）。改为在打开时**和打开后
    /// 每次高度变化时**各算一次；打开后那次尤其重要——重复查询让记录区变高时
    /// `onAboutToShow` 不会再触发，旧 `y` 会把底部按钮推出窗口。
    function _recenter() {
        if (shell || !parent) {
            return
        }
        var maxX = Math.max(0, Math.round(parent.width - width))
        var maxY = Math.max(0, Math.round(parent.height - height))
        x = Math.min(maxX, Math.max(0, Math.round((parent.width - width) / 2)))
        y = Math.min(maxY, Math.max(0, Math.round((parent.height - height) / 2)))
    }

    onAboutToShow: Qt.callLater(root._recenter)
    onHeightChanged: {
        if (opened && !shell) {
            Qt.callLater(root._recenter)
        }
    }
    onWidthChanged: {
        if (opened && !shell) {
            Qt.callLater(root._recenter)
        }
    }

    /// 打开并查询 `code` 类别；结果由 `classQueryFinished` 驱动展示。
    function openFor(code) {
        if (!manager || code < 0) {
            return
        }
        _pendingCode = code
        _dlgCode = code
        _dlgRow = null
        _dlgOk = false
        // 上一轮标题不能留下：若该类别在结果到达前从 devices 里消失，`_showResult`
        // 找不到行、标题会沿用上一次的类别名。
        _dlgTitle = ""
        _pendingTimer.restart()
        manager.queryDeviceClass(code)
    }

    function _rowFor(code) {
        for (var i = 0; i < _rows.length; ++i) {
            if (_rows[i].code === code) {
                return _rows[i]
            }
        }
        return null
    }

    function _showResult(code, ok) {
        _pendingCode = -1
        _pendingTimer.stop()
        _dlgCode = code
        _dlgRow = _rowFor(code)
        _dlgOk = ok
        if (_dlgRow) {
            // `name` 行随 devicesChanged 重建，弹框标题另存一份，避免行消失后标题跟着空。
            _dlgTitle = _dlgRow.name
        }
        root.open()
        // 重复查询：**收到本次结果之后**才开始 1 s 计时（用户 2026-12-05）。
        if (_repeatEnabled) {
            _repeatTimer.restart()
        }
    }

    function _setRepeatEnabled(on) {
        _repeatEnabled = on
        if (on) {
            _repeatTimer.restart()
        } else {
            _repeatTimer.stop()
        }
    }

    /// 只在「勾选 + 框还开着 + 没有在途查询」时发下一次：
    /// 查询慢时不叠请求，等完成信号回来再由 `_showResult` 排下一拍。
    function _sendRepeatQuery() {
        if (!_repeatEnabled || !root.opened || (_dlgCode < 0) || (_pendingCode >= 0)) {
            return
        }
        _pendingCode = _dlgCode
        _pendingTimer.restart()
        if (manager) {
            manager.queryDeviceClass(_dlgCode)
        }
    }

    onClosed: {
        // 关框即停：取消勾选、掐掉节拍，并丢弃在途查询的完成信号
        //（否则它会把刚关掉的框重新弹开）。
        _repeatEnabled = false
        _repeatTimer.stop()
        _pendingCode = -1
        _pendingTimer.stop()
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

    /// 重复查询的 1 s 节拍。**不用 `repeat: true`**：周期从「收到本次结果」起算
    /// （见 `_showResult`），查询慢时不会叠请求。
    Timer {
        id: _repeatTimer
        interval: 1000
        repeat: false
        onTriggered: root._sendRepeatQuery()
    }

    // ---- 字段中文名（显示层文案单点，搬自 `DeviceStatusBar.qml`）----
    /// 协议字段名（`DeviceRecordDecoder` 布局表 / 02 §2）→ 界面标签。只翻译名字，
    /// **单位不在本表重复**（解码器已给）。未收录的名字原样返回，不猜。
    readonly property var _fieldLabels: ({
        "x": "X 轴", "y": "Y 轴", "z": "Z 轴",
        "temperature": "温度", "error_count": "错误数", "clip_counter": "削波计数",
        "samples": "采样数", "pressure": "气压", "latitude_deg": "纬度",
        "longitude_deg": "经度", "altitude_msl_m": "海拔高度", "fix_type": "定位类型",
        "satellites_used": "卫星数", "eph": "水平误差", "epv": "垂直误差",
        "vel_n_m_s": "北向速度", "vel_e_m_s": "东向速度", "vel_d_m_s": "地向速度",
        "heading": "航向", "heading_accuracy": "航向精度", "s_variance_m_s": "速度方差",
        "c_variance_rad": "航向方差", "flags": "标志位", "time_utc_usec": "UTC 时间",
        "jamming_state": "干扰状态", "spoofing_state": "欺骗状态",
        "authentication_state": "认证状态", "system_error": "系统错误",
        "battery_id": "电池编号", "connected": "已连接", "voltage_v": "电压",
        "current_a": "电流", "remaining": "剩余电量", "capacity": "容量",
        "cell_count": "电芯数", "warning": "告警码", "faults": "故障码",
        "cycle_count": "循环次数", "state_of_health": "健康度",
        "max_cell_voltage_delta": "单体压差", "channel_count": "通道数",
        "values": "通道值", "rssi": "原始信号强度", "rc_lost_frame_count": "丢帧数",
        "rc_total_frame_count": "总帧数", "rc_ppm_frame_length": "PPM 帧长",
        "input_source": "输入源", "link_quality": "链路质量", "rssi_dbm": "信号强度（dBm）",
        "actuator_function": "执行器功能", "voltage": "电压", "current": "电流",
        "rpm": "转速", "control": "控制量", "indicated_airspeed_m_s": "指示空速",
        "true_airspeed_m_s": "真空速", "confidence": "置信度",
        "differential_pressure_pa": "压差", "min_distance_cm": "最小距离",
        "max_distance_cm": "最大距离", "current_distance_cm": "当前距离",
        "signal_quality": "信号质量", "type": "类型", "orientation": "朝向",
        "mode": "模式", "pixel_flow": "像素流", "delta_angle": "角增量",
        "distance_m": "距离", "quality": "质量", "integration_timespan_us": "积分时长",
        "pose_frame": "位姿坐标系", "position": "位置", "q": "姿态四元数",
        "velocity_frame": "速度坐标系", "velocity": "速度", "angular_velocity": "角速度",
        "position_variance": "位置方差", "orientation_variance": "姿态方差",
        "velocity_variance": "速度方差", "reset_counter": "重置计数",
        "present": "已安装", "healthy": "工作正常", "deployed": "已展开",
        "error": "错误码", "link_type": "链路类型", "link_flags": "链路标志",
        "data_rate": "数据率", "tx_rate_avg": "发送速率", "rx_rate_avg": "接收速率",
        "tx_error_rate_avg": "发送错误率", "rx_message_lost_rate": "报文丢失率",
        "gimbal_device_id": "云台设备号", "angular_velocity_x": "角速度 X",
        "angular_velocity_y": "角速度 Y", "angular_velocity_z": "角速度 Z",
        "failure_flags": "故障标志", "delta_yaw": "偏航增量",
        "delta_yaw_velocity": "偏航角速度增量", "device_flags": "设备标志",
        "received_from_mavlink": "来自 MAVLink", "active_sys_id": "活动系统号",
        "active_comp_id": "活动组件号", "state": "状态", "payload_type": "载荷类型",
        "data_len": "数据长度", "data": "数据", "total_kb": "总容量",
        "used_kb": "已用容量", "free_kb": "剩余容量", "uptime_ms": "运行时长",
        "cpu_avg": "CPU 占用", "gpu_avg": "GPU 占用", "board_temp": "板温",
        "ram_usage_mb": "内存已用", "ram_total_mb": "内存总量",
        "storage_usage_mb": "存储已用", "storage_total_mb": "存储总量",
        "id_or_mac": "识别码", "operator_latitude": "操作员纬度",
        "operator_longitude": "操作员经度", "operator_altitude_geo": "操作员海拔",
        "area_count": "区域数量", "area_radius": "区域半径",
        "area_ceiling": "区域上限高度", "area_floor": "区域下限高度",
        "category_eu": "欧盟类别", "class_eu": "欧盟等级",
        "last_report_age_ms": "最近报文间隔", "traffic_count": "目标数量",
        "fuel_tank_id": "油箱编号", "fuel_type": "燃料类型",
        "percent_remaining": "燃料余量", "remaining_fuel": "剩余燃料",
        "maximum_fuel_capacity": "最大容量", "fuel_consumption_rate": "燃料消耗率",
        "engine_load_percent": "发动机负荷", "engine_speed_rpm": "发动机转速",
        "coolant_temperature": "冷却液温度", "oil_pressure": "机油压力",
        "fuel_pressure": "燃油压力", "fuel_consumption_rate_cm3pm": "燃料消耗率",
        "throttle_position_percent": "油门开度", "ecu_index": "ECU 序号",
        "humidity": "湿度", "position_pct": "位置百分比", "length_m": "长度",
        "tension_n": "张力", "on": "开启", "brightness_pct": "亮度"
    })

    function _fieldLabel(name) {
        return qsTr(_fieldLabels[name] || name)
    }

    /// 标签列宽 = **本记录最长标签**的实测宽度（与标签同字号），使同一张记录卡里
    /// 所有数值左边缘对齐；同时列宽只由实际标签决定，不会像固定 72 px 那样给短
    /// 标签留出大片空白（用户 2026-12-05：先要缩短间隙，再要纵向对齐）。
    /// 上限 96×缩放只防超长标签挤占数值，超过才省略。
    FontMetrics {
        id: _labelFontMetrics
        font.pixelSize: 12   // 基准字号；列宽按 uiTextScaleFactor 线性放大
    }

    function _labelColumnWidth(fields) {
        var scale = ScreenTools.uiTextScaleFactor
        var width = 0
        for (var i = 0; i < (fields || []).length; ++i) {
            width = Math.max(width, _labelFontMetrics.advanceWidth(_fieldLabel(fields[i].name)))
        }
        return Math.min(Math.ceil(width * scale) + 2, Math.round(96 * scale))
    }

    /// 时间类数值统一按秒显示：毫秒 → `a.aa 秒`（2 位小数，用户 2026-12-05 定精度）。
    /// 只改显示，协议与解码器的单位不动。
    function _secondsText(ms) {
        var sec = Number(ms) / 1000
        if (!isFinite(sec)) {
            return ""
        }
        return qsTr("%1 秒").arg(sec.toFixed(2))
    }

    /// 用户 2026-12-05：这些单位在弹框里统一保留 **2 位小数**。
    /// `deg` 里的经纬度是坐标、不是可读角度，仍按解码器原精度显示
    ///（2 位小数会把 39.9075° 变成 39.91°，约 1 km 误差），见 `_isCoordinateField`。
    readonly property var _twoDecimalUnits: ["m", "m/s", "m/s²", "deg", "rad", "rad/s", "°C"]

    function _isCoordinateField(name) {
        return name === "latitude_deg" || name === "longitude_deg"
               || name === "operator_latitude" || name === "operator_longitude"
    }

    /// 数值（标量或解码器拼好的数组）按 2 位小数重排；非数值原样返回。
    function _twoDecimalText(value) {
        var parts = String(value).split(", ")
        for (var i = 0; i < parts.length; ++i) {
            var n = Number(parts[i])
            if (!isFinite(n)) {
                return value
            }
            parts[i] = n.toFixed(2)
        }
        return parts.join(", ")
    }

    /// 用户 2026-12-05：通信链路的速率按 **KB/s** 显示（协议 B/s ÷ 1024）。
    /// - 发送/接收速率：整数位 ≥ 3 位时不要小数（如 `250 KB/s`），
    ///   不到 3 位保留 2 位小数（如 `1.50 KB/s`）；
    /// - 数据率（配置上限）：`integerOnly=true`，一律不带小数点（如 `3906 KB/s`）。
    function _kbPerSecondText(bytesPerSecond, integerOnly) {
        var kb = Number(bytesPerSecond) / 1024
        if (!isFinite(kb)) {
            return ""
        }
        var text = (integerOnly || Math.abs(kb) >= 100)
                 ? Math.round(kb).toString()
                 : kb.toFixed(2)
        return qsTr("%1 KB/s").arg(text)
    }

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

        // ---- 概览卡（对应电机弹窗顶部的「健康电机 / Total Errors」卡）----
        Text {
            Layout.fillWidth: true
            visible: root._dlgRow !== null
            color: "#9fb3d4"
            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
            font.bold: true
            text: qsTr("状态概览")
        }

        Rectangle {
            Layout.fillWidth: true
            visible: root._dlgRow !== null
            radius: 4
            color: "transparent"
            border.width: 1
            border.color: root._levelColor(root._dlgRow ? root._dlgRow.statusLevel : "")
            implicitHeight: _overviewGrid.implicitHeight
                            + 2 * Math.round(8 * ScreenTools.uiTextScaleFactor)

            GridLayout {
                id: _overviewGrid
                anchors.fill: parent
                anchors.margins: Math.round(8 * ScreenTools.uiTextScaleFactor)
                columns: 2
                columnSpacing: Math.round(10 * ScreenTools.uiTextScaleFactor)
                rowSpacing: Math.round(4 * ScreenTools.uiTextScaleFactor)

                Text {
                    color: "#9fb3d4"
                    font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                    text: qsTr("类别状态")
                }
                Text {
                    Layout.fillWidth: true
                    color: root._levelColor(root._dlgRow ? root._dlgRow.statusLevel : "")
                    font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                    font.bold: true
                    text: root._dlgRow ? root._dlgRow.statusText : ""
                }
                Text {
                    color: "#9fb3d4"
                    font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                    text: qsTr("记录数")
                }
                Text {
                    Layout.fillWidth: true
                    color: "#e6edf7"
                    font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                    text: root._dlgOk
                          ? qsTr("%1 条").arg(root._dlgRow ? root._dlgRow.records.length : 0)
                          : qsTr("查询失败")
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: !root._dlgOk && root._dlgRow !== null
            color: "#ff6b6b"
            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
            wrapMode: Text.Wrap
            text: qsTr("查询失败：%1").arg(root._dlgRow && root._dlgRow.queryError
                                           ? root._dlgRow.queryError : qsTr("未知原因"))
        }

        Text {
            Layout.fillWidth: true
            visible: root._dlgRow === null
            color: "#e6edf7"
            font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
            wrapMode: Text.Wrap
            text: qsTr("查询未返回结果")
        }

        // 逐字段成行后记录区可能很高（GPS：2 条 × 20 项）。弹框是 NoAutoClose
        // 模态框，若内容撑出屏幕，「知道了」会被推出可视区、用户无法关闭 ——
        // 因此记录区必须限高并滚动。
        // ‼️ 上限取「窗口可用高 − 弹框自身开销」而不是固定 360：008 电调与电机
        // 每台记录约 130 高，4 台就超过 360，用户只能滚动看到一半；2026-12-05
        // 要求「一次性显示所有电机的数据」⇒ 用满可用高度，只给标题/概览卡/
        // 按钮留出固定开销（≈230×字号因子）。常规字号缩放下「知道了」在窗内；
        // 4× 极端缩放（UI 200% × 字号 200%）时固定开销本身就可能超过窗口，
        // 该边界下弹框仍会出屏（且本弹框 NoAutoClose、无第二关闭入口）。
        QGCFlickable {
            id: _recordsFlick

            Layout.fillWidth: true
            // 宿主高度取真实值：工具栏路径 `shell` 为空，用弹框自己的 `parent`
            // （窗口 contentItem），不再硬编码 700 —— 窗口更矮时记录区会顶出窗口。
            Layout.maximumHeight: {
                var hostHeight = root.shell ? root.shell.height
                                            : (root.parent ? root.parent.height : 700)
                return Math.max(Math.round(120 * ScreenTools.uiTextScaleFactor),
                                Math.round(hostHeight - 230 * ScreenTools.uiTextScaleFactor))
            }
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
                        readonly property int _pad: Math.round(8 * ScreenTools.uiTextScaleFactor)
                        /// 本记录所有标签共用的列宽：取最长标签的实测宽，使卡内
                        /// 各行的数值左边缘对齐（不是固定 72 px）。
                        readonly property real _labelWidth: root._labelColumnWidth(_record.fields)

                        Layout.fillWidth: true
                        spacing: Math.round(4 * ScreenTools.uiTextScaleFactor)

                        // 记录标题（对应电机弹窗的「电机 N」一行）。
                        Text {
                            Layout.fillWidth: true
                            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                            font.bold: true
                            wrapMode: Text.Wrap
                            color: root._levelColor(recordColumn._record.statusLevel)
                            text: {
                                var r = recordColumn._record
                                var s = qsTr("实例 #%1 · %2").arg(r.instance).arg(r.statusText)
                                s += r.timestampValid
                                     ? qsTr(" · 机载时刻 %1").arg(root._secondsText(r.timestampMs))
                                     : qsTr(" · 机载时刻不可用")
                                if (r.valueInvalid) {
                                    s += qsTr(" · 数值不可用")
                                }
                                return s
                            }
                        }

                        // 记录卡（对应电机弹窗的绿框/红框）：字段两列排布、左中文标签、
                        // 右值+单位。右栏窄时两列会把长中文标签压成省略号 ⇒ 按可用宽切回单列。
                        Rectangle {
                            Layout.fillWidth: true
                            radius: 4
                            color: "transparent"
                            border.width: 1
                            border.color: root._levelColor(recordColumn._record.statusLevel)
                            implicitHeight: _fieldsGrid.implicitHeight + 2 * recordColumn._pad

                            GridLayout {
                                id: _fieldsGrid
                                anchors.fill: parent
                                anchors.margins: recordColumn._pad
                                columns: recordColumn.width >= Math.round(260 * ScreenTools.uiTextScaleFactor)
                                         ? 2 : 1
                                columnSpacing: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                rowSpacing: Math.round(4 * ScreenTools.uiTextScaleFactor)

                                Repeater {
                                    model: recordColumn._record.fields || []

                                    delegate: RowLayout {
                                        Layout.fillWidth: true
                                        spacing: Math.round(6 * ScreenTools.uiTextScaleFactor)

                                        Text {
                                            // 标签列宽 = 本记录最长标签宽（见 `_labelWidth`）：
                                            // 卡内数值左边缘对齐，短标签也不会留出固定 72 px
                                            // 那样的大段空白（用户 2026-12-05）。超过 96×缩放
                                            // 的极长标签才省略。
                                            Layout.preferredWidth: recordColumn._labelWidth
                                            Layout.alignment: Qt.AlignTop
                                            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                            color: "#9fb3d4"
                                            elide: Text.ElideRight
                                            text: root._fieldLabel(modelData.name)
                                        }
                                        Text {
                                            objectName: "_deviceFieldValue"
                                            Layout.fillWidth: true
                                            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                            // 不可用项（NaN/哨兵）用告警色；提示文案本身就是占位符，
                                            // 不再拼单位（否则出现「— °C」）。
                                            color: modelData.valid ? "#e6edf7" : "#ffc107"
                                            wrapMode: Text.Wrap
                                            text: {
                                                if (!modelData.valid) {
                                                    return modelData.value
                                                }
                                                // 时间类字段按秒显示（2 位小数），
                                                // 不再显示裸毫秒数。
                                                if (modelData.unit === "ms") {
                                                    return root._secondsText(modelData.value)
                                                }
                                                // 通信链路的速率：B/s → KB/s。
                                                // 数据率是配置上限，不要小数点。
                                                if (modelData.name === "data_rate") {
                                                    return root._kbPerSecondText(modelData.value, true)
                                                }
                                                if (modelData.name === "tx_rate_avg"
                                                    || modelData.name === "rx_rate_avg") {
                                                    return root._kbPerSecondText(modelData.value)
                                                }
                                                // 长度/速度/角度/弧度/加速度/温度：
                                                // 统一 2 位小数（经纬度除外，保原精度）。
                                                var twoDecimal = root._twoDecimalUnits.indexOf(modelData.unit) >= 0
                                                                 && !(modelData.unit === "deg"
                                                                      && root._isCoordinateField(modelData.name))
                                                var text = twoDecimal
                                                         ? root._twoDecimalText(modelData.value)
                                                         : modelData.value
                                                return modelData.unit.length > 0
                                                     ? text + " " + modelData.unit
                                                     : text
                                            }
                                        }
                                    }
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

        Text {
            Layout.fillWidth: true
            visible: root._dlgOk && root._dlgRow && root._dlgRow.records.length === 0
            color: "#9fb3d4"
            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
            wrapMode: Text.Wrap
            text: qsTr("该类没有可返回的实例记录")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Math.round(8 * ScreenTools.uiTextScaleFactor)

            // 「间隔 1 秒查询」（用户 2026-12-05）：勾选后收到本次结果再等 1 s
            // 发下一次。色值跟弹框深底走（OpsDialog 文件头的实算表）：
            // 正文 #e6edf7；勾选框图标复用 OpsView 那对的/未选中的图标。
            CheckBox {
                id: _repeatCheck
                text: qsTr("间隔 1 秒查询")
                checked: root._repeatEnabled
                onToggled: root._setRepeatEnabled(checked)

                contentItem: Text {
                    leftPadding: _repeatCheck.indicator.width + _repeatCheck.spacing
                    verticalAlignment: Text.AlignVCenter
                    text: _repeatCheck.text
                    color: "#e6edf7"
                    font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                }
                indicator: Rectangle {
                    implicitWidth:  Math.round(ScreenTools.defaultFontPixelHeight * 1.4)
                    implicitHeight: implicitWidth
                    anchors.verticalCenter: parent.verticalCenter
                    color: "transparent"
                    Image {
                        anchors.fill: parent
                        source: _repeatCheck.checked ? "/res/selected.svg" : "/res/unselected.svg"
                        fillMode: Image.PreserveAspectFit
                        mipmap: true
                    }
                }
            }

            Item { Layout.fillWidth: true }
            OpsDialogButton {
                text: qsTr("知道了")
                kind: "cancel"
                onClicked: root.close()
            }
        }
    }
}
