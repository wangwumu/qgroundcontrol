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

    /// 字段中文名（显示层文案**单点**）：协议字段名（`DeviceRecordDecoder` 布局表 /
    /// 02 §2）→ 界面标签。只翻译名字，**单位不在本表重复**（解码器已给）。
    /// 未收录的名字原样返回，不猜。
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
        _dlgCode = row.code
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
        _dlgCode = code
        _dlgRow = _rowFor(code)
        _dlgOk = ok
        if (_dlgRow) {
            // `name` 行随 devicesChanged 重建，弹框标题另存一份，避免行消失后标题跟着空。
            _dlgTitle = _dlgRow.name
        }
        _resultDialog.open()
        // 重复查询：**收到本次结果之后**才开始 1 s 计时（用户 2026-12-05）。
        if (_repeatEnabled) {
            _repeatTimer.restart()
        }
    }

    /// 「间隔 1 秒查询」勾选状态与结果框当前类别（用户 2026-12-05）：
    /// 勾选后每收到一次结果，再等 1 s 发下一次；关框或取消勾选即停。
    property bool _repeatEnabled: false
    property int  _dlgCode: -1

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
        if (!_repeatEnabled || !_resultDialog.opened || (_dlgCode < 0) || (_pendingCode >= 0)) {
            return
        }
        _pendingCode = _dlgCode
        _pendingTimer.restart()
        if (manager) {
            manager.queryDeviceClass(_dlgCode)
        }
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

    /// 重复查询的 1 s 节拍。**不用 `repeat: true`**：周期从「收到本次结果」起算
    /// （见 `_showResult`），查询慢时不会叠请求。
    Timer {
        id: _repeatTimer
        interval: 1000
        repeat: false
        onTriggered: root._sendRepeatQuery()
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

        onClosed: {
            // 关框即停：取消勾选、掐掉节拍，并丢弃在途查询的完成信号
            //（否则它会把刚关掉的框重新弹开）。
            root._repeatEnabled = false
            root._repeatTimer.stop()
            root._pendingCode = -1
            root._pendingTimer.stop()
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
                border.color: _resultDialog._levelColor(root._dlgRow ? root._dlgRow.statusLevel : "")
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
                        color: _resultDialog._levelColor(root._dlgRow ? root._dlgRow.statusLevel : "")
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
                Layout.maximumHeight: Math.max(Math.round(120 * ScreenTools.uiTextScaleFactor),
                                               (root.shell ? root.shell.height : 700)
                                               - Math.round(230 * ScreenTools.uiTextScaleFactor))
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
                                color: _resultDialog._levelColor(recordColumn._record.statusLevel)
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
                                border.color: _resultDialog._levelColor(recordColumn._record.statusLevel)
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
                    onClicked: _resultDialog.close()
                }
            }
        }
    }
}
