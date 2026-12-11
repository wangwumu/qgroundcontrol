import QtQuick
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

import "OpsCommon.js" as OpsCommon

/// @brief 飞行监控主界面 —— **航线监控员（ROUTE_MONITOR）视图**
/// 设计见 docs/qgc/航线监控员主界面设计-20260922.md。
///
/// 与 `OpsView.qml`（站点操作员）是**并列的两个视图**，骨架/数据源完全相同——地图、右栏容器、
/// 命令条、底部状态栏、姿态仪/罗盘、轮询与全部 HTTP、交接弹框全在 `OpsShell.qml` 里。
/// 本文件只写两者**不同**的那部分：
///
///   1. `routeLayersEnabled: true` —— 开航线图层（① 缓存 + ② 航点 + ③ 轮询），
///      地图的 L1/L2/L3 与右栏上段都吃它；
///   2. 右栏三段（§4.1 / §6）：上段**航线列表（常驻）** + 中段**航班列表** + 下段**机载告警**，
///      没有机位平面图。下段吃的 C++ 面是 `Vehicle::statusTextMessages`（§6.1 路 B，
///      已在 `StatusTextHandler` / `Vehicle` 里补好）。
///   3. `overviewView: "route"` —— 保留但已**降级为兜底**，见下方该行的注释。
///
/// ‼️ 本视图连 `polled()`，但**只为超时检查**（§3.6.2）：每 2s 看一遍登记集合里有没有飞机
///    超过阈值没来帧，定向加速重发。推监控清单改挂 `routeTasksUpdated`（③ 成功之后）。
///    机位仍**不拉**——那是站点专属数据，监控员拉它没有消费者。
///
/// ‼️ 本视图**不填** `commandBarExtras`。出站/进站（本站语义）与机位朝向（无机位图可转）
///    都是站点专属；槽留空后，命令条上就只剩骨架自带的操作员名/时间与窗口按钮。
///    命令条右侧让开原生载具指示器区的让位逻辑在骨架里，两个视图自动共享，此处无需关心。
///
/// ‼️ 本视图**不认识** SITE_ATC。分流判据只有一处，在 `MainWindow.qml` 的
///    `_onLoginSucceededForRole()`——用户 2026-09-21 裁定两个身份不允许重叠、不存在双身份，
///    故这里是"登录身份**就是**监控员"，不是"监控员分支"。视图内若再判一次角色，
///    就又多出一份会漂移的判据副本。
OpsShell {
    id: romView

    //-------------------------------------------------------------------------
    // 骨架输入
    //-------------------------------------------------------------------------
    // 数据源参数（吃进 GET /api/snapshot/ops/overview?view=）。**不是**显示开关。
    // ⚠️ `view=route` 现已被本视图**降级为兜底**：它的判据是「任务 IN_FLIGHT 或存在 PENDING
    //    的航线移交」，与裁定 ③ 要求的「航线常驻、不看有没有航班」**不是一回事**（真库实测
    //    该端点恒回 0 条——全库没有 IN_FLIGHT 的任务）⇒ 右栏中段曾长期必然是空的。
    //    真正的数据源是本视图下面开的 `routeLayersEnabled`（① 缓存 + ③ 轮询）。
    overviewView: "route"
    // 开航线图层：骨架据此跑 §7.2 的首拉序列（① → ② → ③）、推监控清单、并把地图的
    // L1/L3 改吃航线缓存与 `devices`。**站点视图保持 false**，不受影响。
    routeLayersEnabled: true
    // `rightPanelWidth` **刻意不传**，用骨架缺省值 `_rightPanelMinW`（按窗口宽比例折算）：本视图
    // 没有机位平面图，也就没有"按图所需宽在下限与上限之间伸缩"这回事。写这一行是为了让
    // "为什么没有"有个落点，免得日后有人以为漏了。

    //-------------------------------------------------------------------------
    // 会话与身份
    //-------------------------------------------------------------------------
    // 读 roles 属性（NOTIFY rolesChanged）而非 hasRole() 方法：方法调用不注册 QML 绑定依赖，
    // 登录后才填充的 roles 不会触发重估 → 视图永不显示。indexOf 读属性值，登录后绑定自动更新。
    readonly property bool _isRouteMon: AuthController.roles.indexOf("ROUTE_MONITOR") >= 0

    //=========================================================================
    // 「继续完成航线任务」（RESUME）：异常派生状态 + n 秒抑制窗口
    //=========================================================================
    // 设计稿《应急情况处理》§5.1（2026-11-07 定稿）。无人机不是只发**一次**异常，而是连续
    // 重复下发一串 RTL/悬停状态 ⇒ 本端按设备维护**派生状态**，不按单条报文置位/清除。
    //
    // 状态机（逐条对应设计稿）：
    //   收到 RTL/悬停        ⇒ 置位并刷新 `lastAnomalyAt`
    //   遥测正常且 n 秒无异常 ⇒ 自动清除
    //   按下 RESUME 后        ⇒ t0（`AUTO_MISSION` 发送成功）起进入 n 秒抑制期：
    //                          期内报文不置位、但刷新 `lastAnomalyAt`；菜单保持置灰
    //                          t0+n 时最近 n 秒仍有异常 ⇒ 重新置位，并提示"恢复未生效"
    //   链路中断             ⇒ 不自动清除；恢复后重新开始 n 秒计时
    //
    // ‼️ 状态只在本端内存里，不落库：记录由**发命令前**的那次写库补上（§5.1「落库与状态修正」）。

    /// 异常判定 / 抑制窗口 n（毫秒）。设计稿要求"实现时落为可配置项"——这是唯一落点，
    /// 将来接设置项时只改这一处。5 秒是容忍上限：再长就"来得及处置"了（用户 2026-11-07）。
    property int resumeAnomalyWindowMs: 5000

    /// 抑制 / 异常状态的版本号。`_resumeStates` 是普通 JS 对象（QML 不观察其内容），
    /// 1s 刷新时自增它 ⇒ `TaskListPanel` 里 `enabled` 的绑定经函数调用读到它，会自动重估。
    property int _resumeRevision: 0

    /// deviceID -> {
    ///   active:         处理中派生出的"异常状态存在"
    ///   lastAnomalyAt:  最后一次观测到 RTL/悬停的时刻（抑制期内也刷新）
    ///   anomalySince:   本轮异常首次观测时刻（写进操作记录，供事后关联）
    ///   suppressedUntil: 抑制期结束时刻；0 = 不在抑制期
    ///   linkWasLost:    上次是否因链路中断而暂停自动清除
    ///   failNotified:   本轮抑制期是否已提示过"恢复未生效"
    ///   linkNotified:   本轮抑制期是否已提示过"链路中断，无法确认恢复"
    ///   sawNormalSinceCommand: 抑制期内是否**回读过**非 RTL/悬停模式（见抑制期结束的判据）
    /// }
    property var _resumeStates: ({})

    /// 待确认的任务（确认框打开期间非 null）。
    property var _resumePendingTask: null

    /// 写库请求是否在途。在途期间菜单置灰（防重复提交），并且超时后**丢弃迟到的响应**——
    /// 已经告诉用户"指令未发出"之后再补发 AUTO_MISSION，是更严重的谎报。
    property bool _resumeRequestPending: false

    /// 写库请求的代次。只判 `_resumeRequestPending` 不够：第 1 次超时后用户立刻重试，
    /// 第 1 次的迟到 200 会在第 2 次在途时到达，被当成第 2 次的成功 ⇒ 发两次 AUTO_MISSION。
    /// 回调只认自己那一代，超时/重试都自增把旧回调作废。
    property int _resumeRequestSeq: 0

    Timer {
        // 与骨架的 `_now` 时钟同频（1s），但**不复用**它：`_now` 只是界面时钟，
        // 本状态机还要在抑制期结束时弹提示，需要自己的触发点。
        interval: 1000; repeat: true
        running: romView.visible && AuthController.loggedIn
        onTriggered: romView._refreshResumeStates()
    }

    // 写库请求的超时兜底。**不能用 `xhr.timeout`**：Qt 6.11 的 QML XMLHttpRequest 没实现它
    // （赋值能读回、永不触发，见 `OpsView.qml` 里同款注释）。没有这一条，请求卡在网络上时
    // 弹框已关、菜单已灰，界面上就是"点了没反应"——应急处置里最不能出现的那种。
    Timer {
        id: resumeRequestTimer
        interval: 10000; repeat: false
        onTriggered: {
            if (!romView._resumeRequestPending) return
            romView._resumeRequestPending = false
            romView._resumeRequestSeq++   // 作废这一代的迟到响应（见 `_resumeRequestSeq` 注释）
            QGroundControl.showMessageDialog(romView, qsTr("继续任务未确认"),
                qsTr("请求超时：未收到服务器回应，AUTO_MISSION 未下发。\n"
                     + "数据库是否写入未能确认，请核对后决定是否重试（重试会再写一条记录）。"))
        }
    }

    //=========================================================================
    // 迫降（EMERGENCY_LANDING）：确认框 → 先写库 → 再下发「就地降落」
    //=========================================================================
    // 用户 2026-11-08：「点击迫降后，需要弹出对话框来确认（"确认"按钮要用红色），确认后…
    // 先写库，再发指令」。顺序与全项目同一条口径（RESUME / 回航 / 降落 / 停泊）：
    // **写库失败 ⇒ 一条飞控指令都不发**；写库成功而指令没发出 ⇒ 明确报「记录已写、指令未发出」。
    //
    // ⚠️ 与 RESUME 的状态机不同，这里**不做抑制期/派生状态**：迫降是一次性宣告，
    //    「是否真的落地」由落地检测（`_onGround`）与善后界面负责，不靠本端推演。

    /// 待确认的任务（迫降确认框打开期间非 null）。
    property var _emergencyPendingTask: null

    /// 写库请求是否在途（防重复提交；超时后丢弃迟到的响应）。
    property bool _emergencyRequestPending: false

    /// 写库请求代次。理由与 `_resumeRequestSeq` 逐字相同：只判 pending 会让
    /// 「第 1 次超时后重试」把迟到的 200 当成第 2 次的成功 ⇒ 发两次降落指令。
    property int _emergencyRequestSeq: 0

    /// 写库超时兜底（QML 的 XHR 没有 timeout，见 `resumeRequestTimer` 的注释）。
    /// 超时**不自动重发**：写库可能已在服务端生效，重发会再写一条流水。
    Timer {
        id: emergencyRequestTimer
        interval: 10000; repeat: false
        onTriggered: {
            if (!romView._emergencyRequestPending) return
            romView._emergencyRequestPending = false
            romView._emergencyRequestSeq++   // 作废这一代的迟到响应
            QGroundControl.showMessageDialog(romView, qsTr("迫降未确认"),
                qsTr("请求超时：未收到服务器回应，降落指令未下发。\n"
                     + "数据库是否写入未能确认，请核对后再决定是否重试（重试会再写一条记录）。"))
        }
    }

    /// 按 `task.device_id` 定位载具。与 `OpsView._vehicleForTask` 同解——`RomView` 是
    /// `OpsShell` 的子类而不是 `OpsView` 的子类，够不到那一份，故在此重写（逻辑只有一行）。
    function _vehicleForTask(task) {
        if (!task || !task.device_id) return null
        var vs = QGroundControl.multiVehicleManager.vehicles
        if (!vs || vs.count === 0) return null
        return OpsCommon.matchDeviceToVehicle(task, vs)
    }

    /// 任务对应无人机的降落伞配置（③ `devices[]` 的飞机字段，`table_uav` v47 列）。
    /// 判据全在 `OpsCommon.parachuteEquippedFor`（纯函数、`tst_OpsCommon.qml` 有用例）：
    /// 查不到/缺字段一律 false（fail-closed，按「未配备」处理）。
    /// ‼️ 读 `romView._routeDevices` 顺带建立绑定依赖：③ 每轮轮询换引用 ⇒ 标签跟着刷新。
    function _parachuteEquipped(task) {
        return OpsCommon.parachuteEquippedFor(romView._routeDevices,
                                              task ? task.device_id : 0)
    }

    /// 应急菜单「锁桨抛伞 / 锁桨坠机」当前是否可点（用户 2026-12-01）：
    /// 与虚拟类 `015` 设备完好性绑定 —— **只有 `100`（危机）放行**；`111`（完好）/
    /// `110`（无法评估）/未知一律置灰。
    /// 判据本体在 `OpsCommon.flightTerminationAllowed`（纯函数、`tst_OpsCommon.qml` 有用例），
    /// 这里只负责取数；任务在飞/载具在/链路在这三条前置与 `_beginFlightTerminationConfirm`
    /// 同一份，不另写一套。
    /// ‼️ `v.deviceStatus.integrityStatus` 是 Q_PROPERTY（NOTIFY `summaryChanged`），
    ///    在绑定求值里读到它即登记依赖 ⇒ 完好性一变，菜单项跟着变灰/变亮，不用另开 Timer。
    /// ‼️ 载具对象没有 `deviceStatus`、或它尚未收到 SUMMARY_V2 ⇒ 读到 `undefined`/`-1`，
    ///    两次兜底都落到"不可点"（fail-closed）：宁可点不到，也不要在状态未知时放行。
    function _flightTerminationAvailable(task) {
        try {
            // 上一次写库仍在途：置灰，避免二次确认落到 `_execFlightTermination` 的静默 return。
            if (romView._terminationRequestPending) return false
            var fresh = romView._freshTask(task)
            if (!fresh) return false
            if (fresh.status !== "IN_FLIGHT") return false
            var v = romView._vehicleForTask(fresh)
            if (!v) return false
            if (romView._vehicleLinkLost(v)) return false
            var ds = v.deviceStatus
            var status = ds ? ds.integrityStatus : -1
            return OpsCommon.flightTerminationAllowed(status)
        } catch (e) {
            console.warn("RomView._flightTerminationAvailable 判据异常:", e)
            return false
        }
    }

    /// ‼️ 模式比较一律用 `Vehicle` 给出的模式名**属性**，不得写 `"Return"` / `"Hold"` 字面量：
    /// PX4 插件里的 `rtlFlightModeName = tr("Return")` 在中文界面会被翻译成「返航Return」。
    function _isAnomalyMode(v) {
        if (!v) return false
        return v.flightMode === v.rtlFlightMode || v.flightMode === v.pauseFlightMode
    }

    /// 读不到链路状态 ⇒ 按"不能确认恢复"处理（fail-closed）。
    function _vehicleLinkLost(v) {
        if (!v || !v.vehicleLinkManager) return true
        return v.vehicleLinkManager.communicationLost === true
    }

    /// 1s 推进一次派生状态。只碰当前仍连在本端的载具；已消失的载具条目会被清掉，
    /// 免得同一 deviceID 重连时带着上一轮的抑制窗口。
    function _refreshResumeStates() {
        var now = Date.now()
        var n = romView.resumeAnomalyWindowMs
        var vs = QGroundControl.multiVehicleManager.vehicles
        var states = romView._resumeStates
        var alive = {}
        var count = vs ? vs.count : 0
        for (var i = 0; i < count; i++) {
            var v = vs.get(i)
            if (!v) continue
            var deviceID = Number(v.deviceID())
            if (!(deviceID > 0)) continue
            alive[deviceID] = true
            var st = states[deviceID]
            if (!st) {
                st = { active: false, lastAnomalyAt: 0, anomalySince: 0,
                       suppressedUntil: 0, linkWasLost: false, failNotified: false,
                       linkNotified: false, sawNormalSinceCommand: false }
                states[deviceID] = st
            }
            // ‼️ 重新见到一辆**消失过**的载具（单链路断连会把 Vehicle 移出列表）：抑制期与
            //    异常状态都不许丢（§5.1「链路中断不自动清除、菜单不重新激活」）。
            //    · 抑制期内的断链 ⇒ 从"重新见到它"起重新计时 n 秒（恢复后的第一个 tick
            //      起才是完整的新窗口）；
            //    · 无抑制期但异常成立 ⇒ 把 n 秒自动清除的计时起点重置到现在（断链期间
            //      不能算"没有异常"）。
            if (st.linkWasLost) {
                st.linkWasLost = false
                if (st.suppressedUntil > 0) {
                    st.suppressedUntil = now + n
                    romView._notifyResumeLinkLost(st)
                    continue
                }
                st.lastAnomalyAt = now
            }
            var anomalous  = romView._isAnomalyMode(v)
            var linkLost   = romView._vehicleLinkLost(v)
            var suppressing        = st.suppressedUntil > now
            var suppressionExpired = st.suppressedUntil > 0 && now >= st.suppressedUntil

            // ‼️ 链路中断优先于一切**模式**判定：`flightMode` 是**最后一次收到的心跳里的模式**，
            //    断链后它只会停在旧值（多半还是 Return/Hold），而 `communicationLost` 有 3.5s
            //    去抖 ⇒ 断链恰好落在到期那几秒时，照常读缓存模式会把"读不到遥测"判成
            //    "仍有返航报文"并误报"切换未生效"。链路断 ⇒ 抑制期顺延、异常状态不置位、
            //    提示一次"无法确认恢复"（§5.1 明确要求这句提示）。
            if (linkLost && (suppressing || suppressionExpired)) {
                st.active = false
                st.suppressedUntil = now + n
                st.linkWasLost = true
                romView._notifyResumeLinkLost(st)
            } else if (anomalous) {
                // 抑制期内的报文是命令前那串重复报文的尾巴 / 模式切换的过渡残留：
                // 不置位，但**仍刷新** `lastAnomalyAt`，供抑制期结束时判断。
                st.lastAnomalyAt = now
                if (!st.anomalySince) st.anomalySince = now
                st.linkWasLost = linkLost
                if (suppressionExpired) {
                    st.suppressedUntil = 0
                    // **模式回读优先**（§5.1）：抑制期内只要回读到过一次非 RTL/悬停模式，
                    // 说明切换已生效 ⇒ 判成功、状态保持清除。到期这一刻仍为异常不算失败
                    // ——那是切换的过渡残留被 1 秒采样捞到。真正的"恢复后再次触发"会在
                    // 下一个 tick 作为**新的**异常重新置位（并重新给出判定），不在这里误报。
                    if (st.sawNormalSinceCommand) {
                        st.active = false
                        st.anomalySince = 0
                    } else {
                        st.active = true
                        romView._notifyResumeFailed(st)
                    }
                } else if (!suppressing) {
                    st.active = true
                }
            } else if (suppressing) {
                st.active = false
                st.linkWasLost = linkLost
                // 模式回读已经离开 RTL/悬停 ⇒ 指令确实生效过。记下它，抑制期结束时用来
                // 把"模式切换那一下的过渡残留"与"真正没生效"分开（见上一条判据）。
                st.sawNormalSinceCommand = true
            } else if (suppressionExpired) {
                // t0+n：最近 n 秒内仍有异常下发 ⇒ 重新成立；否则保持清除。
                // ‼️ 但若窗口内**已经回读到非 RTL/悬停模式**，说明切换生效过，此时仍在
                //    `lastAnomalyAt` 窗口里多半是切换那 1-2 秒的过渡残留（1s tick 采样，
                //    残留必然落在窗口前段）⇒ 判成功。只有"整段抑制期都没回读到正常模式"
                //    才用时间窗兜底。设计稿的口径是"模式回读 + 最近 n 秒是否仍有异常"，
                //    两者是合取，不是只看后一半。
                st.active = !st.sawNormalSinceCommand
                            && st.lastAnomalyAt > 0 && (now - st.lastAnomalyAt < n)
                st.suppressedUntil = 0
                if (st.active) {
                    romView._notifyResumeFailed(st)
                } else {
                    st.anomalySince = 0
                }
            } else if (linkLost) {
                // 遥测不正常不满足"正常情况" ⇒ 不自动清除。恢复后重新开始 n 秒计时（见上）。
                st.linkWasLost = true
            } else {
                if (st.active && now - st.lastAnomalyAt >= n) {
                    st.active = false
                    st.anomalySince = 0
                }
            }
        }
        for (var key in states) {
            if (!alive[Number(key)]) {
                var gone = states[key]
                // 载具暂时消失（断连会把 Vehicle 从列表移除）⇒ 抑制期/异常状态保留。
                // 直接删条目会让同一 deviceID 重连后读到 RTL 时**立刻**可点：既没有剩余
                // 抑制期，也没有"未生效"提示。只有"无异常也不在抑制期"的条目才清掉，
                // 避免状态表随历史设备无限增长。
                if (gone.suppressedUntil > 0 || gone.active === true) {
                    gone.linkWasLost = true
                } else {
                    delete states[key]
                }
            }
        }
        romView._resumeRevision++
    }

    /// 抑制期结束仍判为异常 ⇒ 提示"恢复未生效"。每个抑制期只提示一次。
    /// 设计稿要求"结合无人机轨迹判断是切换未生效还是恢复后再次触发"——轨迹判读是人的事，
    /// 这里只把两种可能都摆出来，不替操作员下结论。
    function _notifyResumeFailed(st) {
        if (st.failNotified) return
        st.failNotified = true
        QGroundControl.showMessageDialog(romView, qsTr("继续任务未生效"),
            qsTr("指令已下发，但未能确认飞机已恢复航线任务（最近 %1 秒内仍有返航/悬停状态）。\n"
                 + "可能是模式切换未生效，也可能是异常原因仍未解除；"
                 + "请结合飞机航迹判断后重新处置。")
                .arg(Math.round(romView.resumeAnomalyWindowMs / 1000)))
    }

    /// 抑制期内链路中断 ⇒ 提示"无法确认恢复"（§5.1 明确要求）。每个抑制期只提示一次。
    /// ‼️ 措辞不得写成"仍有返航/悬停"或"切换未生效"：断链时模式是缓存值，我们**不知道**
    ///    飞机当前在做什么；把它说成任一结论都是无依据的断言。
    function _notifyResumeLinkLost(st) {
        if (st.linkNotified) return
        st.linkNotified = true
        QGroundControl.showMessageDialog(romView, qsTr("链路中断，无法确认恢复"),
            qsTr("恢复指令已下发，但之后与飞机的链路中断，无法确认是否已切回航线任务。\n"
                 + "链路恢复后将重新观察 %1 秒；请确认链路恢复后再处置。")
                .arg(Math.round(romView.resumeAnomalyWindowMs / 1000)))
    }

    /// 取**当前**任务行（按 task_id 从最新一轮轮询结果里找）。
    /// ‼️ `TaskListPanel` 传进来的 `modelData` 是**渲染快照**，停在模型刷新那一刻。确认框
    ///    是模态的、可以开着很久：期间降落站接受交接、任务状态/处置方式都可能变化 ⇒
    ///    发指令前必须按 task_id 重新取当前行，不能拿快照当"现在的状态"。
    function _freshTask(task) {
        if (!task) return null
        var rows = romView._routeTasks
        if (!rows) return null
        for (var i = 0; i < rows.length; i++) {
            if (rows[i] && Number(rows[i].task_id) === Number(task.task_id)) return rows[i]
        }
        return null
    }

    /// 「继续完成航线任务」是否可点（§5.1「菜单项置灰」唯一的判据实现点）。
    /// 前置的 `IN_FLIGHT` / 指令权 / 降落交接条件由 `TaskListPanel._monitorHandoverVisible`
    /// 保证（菜单借此才可见），这里补的是 RESUME 特有的四条。
    function _resumeAvailable(task) {
        // ‼️ 读 `_resumeRevision` 是本函数对 1s 刷新的**唯一**绑定依赖：`_resumeStates`
        //    是普通 JS 对象，改内容不会通知 QML；不读它，抑制期结束/自动清除后按钮不会变灰/变亮。
        //    条件永不成立，只为在绑定求值时登记这次属性读取（写成裸表达式会被编译器当无副作用丢弃）。
        if (romView._resumeRevision < 0) return false
        if (!task) return false
        // 上一次写库请求还没回来 ⇒ 不可重复提交（两次请求会产生两条记录、两条指令）。
        if (romView._resumeRequestPending) return false
        // 抛异常（如载具对象在求值途中被销毁）一律按"不可用"——否则绑定求值失败会得到
        // undefined，而 `enabled:` 把 undefined 当"无绑定值"退回 true，菜单反而可点。
        try {
            // ‼️ 用**当前**任务行，不用调用方给的渲染快照（见 `_freshTask`）。
            var fresh = romView._freshTask(task)
            if (!fresh) return false   // 已不在列表里 ⇒ 不处置
            if (fresh.status !== "IN_FLIGHT") return false
            // 已人工回航/备降/迫降：原任务不再是要执行的对象（§5.1「边界」）。缺字段 ⇒ fail-closed。
            if (fresh.disposition !== "NONE") return false
            // 指令权（与卡片出现条件**同一份**判据，见 `TaskListPanel._monitorHandoverVisible`）：
            // 确认框是模态的、可以开着很久，期间降落站可能已接受 LANDING 交接 ⇒ 卡片上的
            // 按钮会消失，但快照里的字段不会变。不在这里重判，就会对已移交的飞机发指令。
            if (!OpsCommon.signedIn(fresh)) return false
            if (OpsCommon.pendingPhase(fresh, "LANDING", romView._handoverById)) return false
            if (OpsCommon.landingState(fresh) === "ACCEPTED") return false
            var v = romView._vehicleForTask(fresh)
            if (!v) return false
            if (romView._vehicleLinkLost(v)) return false
            // 只有 RTL/悬停两种模式视为"可恢复"；Mission/Land/Offboard 一律置灰。
            if (!romView._isAnomalyMode(v)) return false
            var st = romView._resumeStates[Number(fresh.device_id)]
            // ‼️ `=== true`：状态缺失时 `st && st.active` 会求值成 undefined，
            //    而 QML 的 `enabled:` 把 undefined 当"绑定无值"退回默认值 true（fail-open）。
            return !!(st && st.active === true)
        } catch (e) {
            console.warn("RomView._resumeAvailable 判据异常:", e)
            return false
        }
    }

    //=========================================================================
    // 接引清单与超时（设计文档 §3.5.3 / §3.6）
    //=========================================================================
    // 上次**成功**推送的清单。超时检查用它遍历；请求失败时**保留不动**（§3.5.4）。
    property var _monitorIds: []
    // 阈值**不在前端写死**：由 ③ 的 `frame_timeout_ms` 下发（骨架 `_routeFrameTimeoutMs`，
    // 初值等于 `CryptoController::DEFAULT_FRAME_TIMEOUT_MS`，用于"从未成功轮询过"的兜底）。
    readonly property int _frameTimeoutMs: romView._routeFrameTimeoutMs

    /// ③ **成功**后由骨架发 `routeTasksUpdated` 触发；把清单与阈值推给 C++。
    /// ‼️ 失败时**什么都不做**——把"请求失败"当成"没有需要监控的飞机"会让登记集合
    ///    清空，全部飞机在 60s TTL 后集体掉线，而失败原因可能只是一次网络抖动（§3.5.4）。
    /// ‼️ **不再自己发 ③ 的请求**：骨架的 `_poll()` 已经拉了，这里再拉一次会让同一次轮询
    ///    打两个 ③、且两个响应到达次序不定 ⇒ 推送的清单可能与界面上的列表不是同一份快照。
    function _pushMonitorDevices() {
        var ids = OpsCommon.monitorDeviceIds(romView._routeDevices)
        // ‼️ 异常闸：有行但一个合法 ID 都没有 ⇒ **不推**。`setMonitorDevices` 是整份替换
        //    且无条件把 `_monitorListActive` 置真 ⇒ 推空集会立刻清掉 C++ 侧名册，
        //    这一侧刚接手的飞机从下一次合法响应之前都收不到下行（mavp2p 侧该配对在
        //    `qgcSeen` 超过 `MAP_TTL` 后停止投递，默认 60s）。数据源异常 ≠ 名册清空。
        if (OpsCommon.deviceRowsAreAnomalous(romView._routeDevices)) {
            OpsCommon.warnDeviceIdAnomaly(romView._routeDevices.length)
            return
        }
        _monitorIds = ids
        // ⚠️ 清单与阈值**同一次**传入：两个 setter 会造出"新阈值配旧清单"的中间态（§3.6.4）
        cryptoController.setMonitorDevices(ids, _frameTimeoutMs)
    }

    /// 每 2s 的超时检查（与轮询同相，§3.6.2）。**只重发，绝不改清单。**
    /// ⚠️ `since < 0` 表示"从未收到过帧"，同样判超时——那正是**接引失败**的形状，
    ///    也恰恰是本机制最该自愈的场景（设计文档 §3.6.3 的场景表第 2 行）。
    function _checkFrameTimeouts() {
        for (var i = 0; i < _monitorIds.length; i++) {
            var id = _monitorIds[i]
            var since = cryptoController.msSinceLastFrame(id)
            if (since < 0 || since > _frameTimeoutMs) {
                cryptoController.reRegisterDevice(id)
            }
        }
    }

    /// ③ **成功**后由骨架发 `routeTasksUpdated` 触发；推**指令权**名单（起/终维，§2.7.2 h）。
    ///
    /// ‼️ 与 `_pushMonitorDevices` 是**两份不同的清单**，绝不合并——差别与各自的失败形状见
    ///    `OpsCommon.initiatorDeviceIds` 的头注：那份管 80005 登记（本端名册上的**全部**飞机，
    ///    掉了就集体掉线），本份管建链权（**当前**签入的那一架，错了就两端同时说话）。
    ///
    /// ‼️ **每轮整份替换**，不能塞进"清单变了才推"的 diff：`landing_accepted` 能在行的集合
    ///    **完全不变**时翻转（降落站签入那一刻本端就该让出）⇒ 靠 diff 判必漏这一格。
    /// ⚠️ 失败时不推（`routeTasksUpdated` 本来就不发），理由与 `_pushMonitorDevices` 同：
    ///    把"请求失败"当成"本端不持有任何一架的指令权"会让本端在监控员阶段**静默让出**上行权，
    ///    而失败原因可能只是一次网络抖动（§3.5.4）——那时本端仍该说话。
    function _pushInitiatorDevices() {
        // 监控员**永远没有引入权**（用户 2026-11-10 裁定：引入只能由飞机所在场地的
        // 站点操作员完成）。这一条与本轮数据无关 ⇒ 在异常闸**之前**无条件推空，
        // 不能等"数据正常时再推"：那样第一次轮询异常时它会停在 fail-open，
        // 监控员就有可能在 PX4 待命时把链路建起来。
        cryptoController.setIntroducerDevices([])
        // ‼️ 与登记名册**共用同一个异常闸**（`deviceRowsAreAnomalous`）：全非法行集会算出
        //    空名单，而 `CryptoController::setInitiatorDevices([])` 把它当作**有效结论**
        //    （`_initiatorScopeValid=true`、全拒），且当前不在 Standby 时会当场
        //    `returnToStandby()` —— 一次脏响应就会打断在飞链路。数据源异常 ≠ 责任方消失。
        if (OpsCommon.deviceRowsAreAnomalous(romView._routeDevices)) {
            OpsCommon.warnDeviceIdAnomaly(romView._routeDevices.length)
            return
        }
        var _initIds = OpsCommon.initiatorDeviceIds(romView._routeDevices)
        cryptoController.setInitiatorDevices(_initIds)
    }

    // ③ 每次**成功**后推清单（§3.5.3）。⚠️ 不能挂在 `onPolled` 上：`_poll()` 发出信号时
    // ③ 的异步响应还没回来，那时读到的是**上一轮**的 devices，首拉时更是空的。
    // ⚠️ 两份清单**同一次**推：登记集合与指令权名单取自**同一份** `_routeDevices` 快照，
    //    分两个处理器读会让两者可能落在不同轮次上（指令权名单与登记集合短暂不一致）。
    // ‼️ 顺序**不可颠倒**：`setMonitorDevices` 会触发取密钥/登记（异步的），而
    //    `isInitiatorFor` 在**首次**推名单之前是 **fail-open**（`_initiatorScopeValid`
    //    为假 ⇒ 任何有密钥的 deviceID 都放行）。先推登记集合，就会留下一段"密钥到了、
    //    名单还没到"的窗口——那窗口里本端会对**整份名册**开闸，而不只是签入的那一架。
    //    先推指令权名单把这个窗口压成零。
    onRouteTasksUpdated: {
        _pushInitiatorDevices()
        _pushMonitorDevices()
    }
    // 超时检查与轮询同相、每 2s 一次（§3.6.2）：**即使 ③ 失败也要跑**——超过阈值收不到帧
    // 正是它要自愈的场景，而那种时刻 ③ 往往也在失败。
    onPolled: _checkFrameTimeouts()

    /// 回航流程（2026-11-07）：`OpsShell` 只提供骨架（HTTP / 轮询）与实例；
    /// 取飞机必须由本视图注入 —— `_vehicleForTask` 是本文件私有的匹配逻辑。
    /// ⚠️ 本视图不持有 `OpsRouteSync`，`routeResetFn` 保持 null（没有原航线轮询要停）。
    Component.onCompleted: {
        returnFlow.vehicleFn = function (task) { return romView._vehicleForTask(task) }
        // 备降同理（2026-11-09）：与回航共用同一份「任务 → 飞机」匹配逻辑。
        divertFlow.vehicleFn = function (task) { return romView._vehicleForTask(task) }
    }

    /// 卡片上的「应急情况处理」菜单（用户 2026-11-06）。
    /// 2026-11-07：`RESUME` 与 `RETURN` 已接线；2026-11-08：`EMERGENCY_LANDING` 已接线；
    /// 2026-11-09：`DIVERT` 已接线（《备降选点-设计稿》§7）。
    /// 2026-12-01：`FLIGHT_TERMINATION` 已接线（写库 → `MAV_CMD_DO_FLIGHTTERMINATION(185)`）。
    /// 五个动作都有真实链路；走到末尾的兜底分支只应出现在后端/前端菜单不同步的情况，
    /// 届时明确告诉用户"尚未接入"，而不是假装下发成功。
    /// ⚠️ 各链路的差别：
    ///    · `RESUME`  → 确认框 → `POST /tasks/:id/resume` → 切 `AUTO_MISSION`。
    ///    · `RETURN`  → 选点流程（`OpsReturnFlow.begin`）：查候选 → 选点 → 写库 →
    ///      构造倒序航线并上传。写库与上传都在流程内完成；**不发 RTL**。
    ///    · `DIVERT`  → 选点流程（`OpsDivertFlow.begin`）：查候选（按距离三类）→ 选点 →
    ///      `POST /tasks/:id/divert` → 构造备降航线并上传。**同样不发 RTL**。
    ///    · `EMERGENCY_LANDING` → 确认框（红确认）→ `POST /tasks/:id/disposition` →
    ///      写库成功后下发 `MAV_CMD_NAV_LAND`（就地降落）。见 `_execEmergencyLanding`。
    ///    · `FLIGHT_TERMINATION` → 确认框（红确认，按带伞/无伞显示不同后果）→
    ///      `POST /tasks/:id/terminate` → 写库成功后下发 `MAV_CMD_DO_FLIGHTTERMINATION(185)`。
    ///      见 `_execFlightTermination` / `_sendFlightTerminationCommand`。
    function _onEmergencyAction(task, action) {
        if (action === "RESUME") {
            romView._beginResumeConfirm(task)
            return
        }
        if (action === "RETURN") {
            // `returnFlow` 由 `OpsShell` 以 `property alias` 暴露；RomView 是它的子视图，直接可见。
            // 若将来 RomView 被提到独立窗口导致作用域断开，改为在实例化时注入回调。
            returnFlow.begin(task)
            return
        }
        if (action === "DIVERT") {
            // 备降选点流程（2026-11-09）：查候选 → 选点 → 写库 → 构造并上传航线。
            // `divertFlow` 由 `OpsShell` 以 `property alias` 暴露，作用域同 `returnFlow`。
            divertFlow.begin(task)
            return
        }
        if (action === "EMERGENCY_LANDING") {
            romView._beginEmergencyLandingConfirm(task)
            return
        }
        if (action === "FLIGHT_TERMINATION") {
            romView._beginFlightTerminationConfirm(task)
            return
        }
        var labels = {
            "RESUME":            qsTr("继续完成航线任务"),
            "RETURN":            qsTr("回航"),
            "DIVERT":            qsTr("备降"),
            "EMERGENCY_LANDING": qsTr("迫降"),
            "FLIGHT_TERMINATION": qsTr("空中停止")
        }
        var label = labels[action] !== undefined ? labels[action] : action
        QGroundControl.showMessageDialog(romView,
            qsTr("「%1」尚未接入").arg(label),
            qsTr("数据库与飞机均未做任何改动。")
            + qsTr("\n任务 %1 仍在原航线上。")
                .arg(task && task.task_no ? task.task_no : "—"))
    }

    /// 打开「迫降」确认框（用户 2026-11-08：先弹框，确认按钮为红）。
    /// ‼️ 本函数**不写库、不发指令**：只是把后果摆给用户看，等 `_execEmergencyLanding`。
    /// 打开之前把能挡的都挡掉 —— 让用户拿到一句人话，而不是确认完之后收到一个 HTTP 409。
    function _beginEmergencyLandingConfirm(task) {
        var fresh = romView._freshTask(task)
        if (!fresh) {
            QGroundControl.showMessageDialog(romView, qsTr("无法迫降"),
                qsTr("该任务已不在当前任务列表中（可能已结束或被撤销），本次未生效。"))
            return
        }
        // ⚠️ 与后端同一判据：`ReportDisposition` 对非 `IN_FLIGHT` 回 409
        //    （`recordDispositionTx` 的 `ErrTaskNotInFlight`）。
        if (fresh.status !== "IN_FLIGHT") {
            QGroundControl.showMessageDialog(romView, qsTr("无法迫降"),
                qsTr("任务当前状态为 %1，只有飞行中（IN_FLIGHT）的任务可以迫降。\n"
                     + "数据库与飞机均未做任何改动。").arg(fresh.status ? fresh.status : "—"))
            return
        }
        var v = romView._vehicleForTask(fresh)
        if (!v) {
            QGroundControl.showMessageDialog(romView, qsTr("无法迫降"),
                qsTr("未找到该任务（%1）对应无人机的连接，请检查现场链路。\n"
                     + "数据库与飞机均未做任何改动。")
                    .arg(fresh.uav_no ? fresh.uav_no : "—"))
            return
        }
        if (romView._vehicleLinkLost(v)) {
            QGroundControl.showMessageDialog(romView, qsTr("无法迫降"),
                qsTr("该无人机链路中断，无法确认其当前位置。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        // 迫降的位置要写进库（后端对 `EMERGENCY_LANDING` 强制要求非零 lat/lon），
        // 也要作为就地降落的落点 ⇒ 拿不到位置就不进确认框。
        if (!(v.coordinate && OpsCommon.isValidWaypoint(v.coordinate.latitude, v.coordinate.longitude))) {
            QGroundControl.showMessageDialog(romView, qsTr("无法迫降"),
                qsTr("未收到该无人机的有效位置，无法确定迫降位置。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        romView._emergencyPendingTask = fresh
        emergencyLandingConfirmDialog.open()
    }

    /// 确认框里「确认迫降」：**先写库、写成功后才发降落指令**（用户 2026-11-08 定）。
    ///
    /// 失败语义沿用 `_execResume`（全项目同一条）：
    ///   · 写库失败（4xx 明确拒绝）⇒ 一条飞控指令都不发，提示"本次未生效、指令未发出"；
    ///   · 写库结果未知（超时 / 5xx / 2xx 但不合契约）⇒ 同样不发，且**不替服务端担保**
    ///     "库未写"；
    ///   · 写库成功而指令没发出 ⇒ 提示"记录已写、指令未发出"，由用户决定下一步。
    function _execEmergencyLanding() {
        var task = romView._emergencyPendingTask
        romView._emergencyPendingTask = null
        if (!task) return
        // 上一轮还在写库 ⇒ 忽略（两次请求 = 两条流水 + 两条指令）。
        if (romView._emergencyRequestPending) return

        // 确认框开着的时候条件可能已经变化（任务结束、飞机掉线、模式被改）⇒ 全部重查。
        var fresh = romView._freshTask(task)
        if (!fresh || fresh.status !== "IN_FLIGHT") {
            QGroundControl.showMessageDialog(romView, qsTr("迫降已取消"),
                qsTr("等待确认期间任务状态已变化，本次未生效。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        var v = romView._vehicleForTask(fresh)
        if (!v || romView._vehicleLinkLost(v)) {
            QGroundControl.showMessageDialog(romView, qsTr("迫降已取消"),
                qsTr("等待确认期间无人机链路中断，无法确认其位置，本次未生效。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        var lat = v.coordinate ? v.coordinate.latitude : NaN
        var lon = v.coordinate ? v.coordinate.longitude : NaN
        if (!OpsCommon.isValidWaypoint(lat, lon)) {
            QGroundControl.showMessageDialog(romView, qsTr("迫降已取消"),
                qsTr("等待确认期间丢失了无人机位置，本次未生效。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }

        // 写的是**确认这一刻**的位置（后端口径：「宣布那一刻」的初值，允许后续更新）。
        // 真正下发给飞机的落点另取一次（见 `_sendEmergencyLandingCommand`）：往返期间飞机会动。
        var body = {
            event:  "EMERGENCY_LANDING",
            // ⚠️ 服务端解析但**当前不使用** `source`（`ReportDisposition` 注释「留作扩展」）。
            source: "qgc",
            reason: qsTr("监控员在飞行监控界面确认迫降（就地降落）"),
            lat: lat,
            lon: lon
        }
        var seq = ++romView._emergencyRequestSeq
        romView._emergencyRequestPending = true
        emergencyRequestTimer.restart()
        romView._post("/api/tasks/" + fresh.task_id + "/disposition", body, function(status, data) {
            // 超时兜底已经向用户报过"未确认、指令未下发" ⇒ 迟到的响应一律丢弃。
            // ‼️ 判代次而不只判 pending（理由同 `_execResume`）。
            if (seq !== romView._emergencyRequestSeq) return
            romView._emergencyRequestPending = false
            emergencyRequestTimer.stop()
            if (status === 0) {
                // 请求没发出去 / 响应丢了：两种情况下我们都**不知道**库写了没有。
                QGroundControl.showMessageDialog(romView, qsTr("迫降未确认"),
                    qsTr("与服务器的通信中断，无法确认写库结果，降落指令未下发。\n"
                         + "请先确认飞机状态，再决定是否重试（重试会再写一条记录）。"))
                console.warn("RomView 迫降无响应（status 0）")
                return
            }
            // ‼️ 成功 = 200 **且回执明确说这是 EMERGENCY_LANDING**。中间层 200 HTML 错误页、
            //    被截断的 JSON 都必须按"写库结果未确认"处理。`idempotent:true`（重复上报）
            //    同样是成功 —— 后端已明确把它当"已在处置中"。
            if (status !== 200 || !data || data.status !== "EMERGENCY_LANDING") {
                if (status >= 400 && status < 500) {
                    // 4xx = 服务端**明确拒绝** ⇒ "库未写、指令未发"是确定的。
                    QGroundControl.showMessageDialog(romView, qsTr("迫降未生效"),
                        ((data && (data.error || data.reason)) || ("HTTP " + status))
                        + qsTr("\n本次未生效，降落指令未发出。"))
                } else {
                    QGroundControl.showMessageDialog(romView, qsTr("迫降未确认"),
                        qsTr("服务器未确认迫降记录已写入（HTTP %1），降落指令未下发。\n"
                             + "数据库是否写入未能确认，请核对后决定是否重试（重试会再写一条记录）。")
                            .arg(status))
                }
                console.warn("RomView 迫降写库失败:", status, JSON.stringify(data))
                return
            }
            // ---- 库已写：从这里开始，失败一律报「记录已写、指令未发出」----
            romView._sendEmergencyLandingCommand(fresh)
        })
    }

    /// 写库成功之后才走到这里：给飞机下发**就地降落**。
    ///
    /// ‼️ 载体是 `MAV_CMD_NAV_LAND(21)`，本函数把 `param5/param6` 填成**下发这一刻的坐标**。
    ///    ⚠️ **PX4 并不读这两个参数**（2026-11-08 读源码核实）：
    ///    `commander/Commander.cpp:1148-1165` 收到该命令只做一件事 —— 切到
    ///    `NAVIGATION_STATE_AUTO_LAND`（日志 "Landing at current position"），四个 param 一个不读；
    ///    随后 `navigator/land.cpp:50-66` → `mission_block.cpp:set_land_item()` 把落点取成
    ///    **收到命令时**飞控自己的 `get_global_position()`，`force_vtol()` 为真（VTOL）时它还
    ///    先发 `NAV_CMD_DO_VTOL_TRANSITION` 转 MC —— **会换机型**。
    ///    我们仍填坐标的用途只有两个：① 兼容会读这两个参数的实现；② 与紧随其后的
    ///    80009 通告共享同一组坐标，上位机可据此比对「同一次迫降」。
    ///    ⚠️ **这不是设计定稿**：05 §3.14-3 规划走本系统扩展 80000–80003，而该命令
    ///    格式至今未定义（60824.0 协议 §5.2：`MAV_CMD_USER_DEFINED_EMERGENCY`「命令号
    ///    待注册」；80000–80003 是天气/备降场/传感器/视频，没有迫降）。扩展命令注册后
    ///    应改走扩展，本处只是**当前唯一可执行**的载体。
    function _sendEmergencyLandingCommand(fresh) {
        // 写库往返期间载具可能掉线 ⇒ 重新定位（`Vehicle` 只在建链时重建）。
        var live = romView._vehicleForTask(fresh)
        if (!live) {
            QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                qsTr("未找到该任务无人机（deviceID %1）的连接。\n"
                     + "迫降记录已写入数据库；链路恢复后点卡片上的【重新迫降】补发（不必再写库）。")
                    .arg(fresh && fresh.device_id ? fresh.device_id : "—"))
            return
        }
        if (romView._vehicleLinkLost(live)) {
            QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                qsTr("链路中断，降落指令未下发。\n"
                     + "迫降记录已写入数据库；链路恢复后点卡片上的【重新迫降】补发（不必再写库）。"))
            return
        }
        // ‼️ **不拿 `flying === false` 当"已落地、不用再发"的闸**：`Vehicle::flying` 只由
        //    合成后的 `EXTENDED_SYS_STATE` 驱动，而旧载具在**还没收到过**该消息时该值是
        //    `false`（`TaskListPanel.qml` 里那条 fail-open 注释同一件事）。把它当"已在地面"
        //    会在"其实还在飞、只是没收到落地检测帧"时**吞掉迫降指令**——这比多发一条
        //    `NAV_LAND`（PX4 拒收，QGC 弹一条错误）严重得多。宁多勿漏。
        // ‼️ 坐标取自**下发这一刻**，不是写库那一刻：往返期间飞机已经移动。
        //    对 PX4 的落点判定没有影响（它用自己收到命令时的位置，见函数头），
        //    但 80009 通告里带的就是这组坐标，上位机以此认「同一次迫降」。
        //    拿不到有效坐标就不发 —— 把坐标发成 (0,0) 是比"少发一条"严重得多的错。
        var la = live.coordinate ? live.coordinate.latitude : NaN
        var lo = live.coordinate ? live.coordinate.longitude : NaN
        if (!OpsCommon.isValidWaypoint(la, lo)) {
            QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                qsTr("拿不到无人机的有效位置，降落指令未下发（不能把落地坐标发成 0,0）。\n"
                     + "迫降记录已写入数据库；收到位置后点卡片上的【重新迫降】补发（不必再写库）。"))
            return
        }
        // param4 传 NaN、param7 传 0 沿用既有约定（PX4 忽略这三者，见函数头）。
        live.sendCommand(1, OpsCommon.MAV_CMD_NAV_LAND, true,
                         0, 0, 0, NaN, la, lo, 0)
        // ‼️ 紧接着把「迫降」通告给上位机（80009，见 `VTOLSafetyMessages.h`）：由机载计算机
        //    接管**降落监控与落地后的处置**。顺序固定 —— 先 NAV_LAND、后 80009；反过来会让
        //    机上先看到「要迫降」而飞控层还没收到降落指令。
        //    `altitude` 是**发送时刻飞机的 MSL 高度**，只作上下文（上位机据此比对），取不到就发 0。
        var alt = live.coordinate ? live.coordinate.altitude : NaN
        var notified = VTOLExtensions.sendEmergencyLandingCmd(
                    live, fresh.task_no ? fresh.task_no : "",
                    la, lo, isNaN(alt) ? 0 : alt,
                    VTOLExtensionsEnums.EmergencyReasonOperator)
        romView._poll()
        if (!notified) {
            // ⚠️ 80009 没有应答：`true` 只代表「已交给链路发出」，但 `false` 是明确的
            //    「没发出去」——这时必须让操作员知道，且不能报「已移交机载计算机」。
            QGroundControl.showMessageDialog(romView, qsTr("记录已写、降落通告未发出"),
                qsTr("迫降记录已写入数据库，就地降落指令已发出；但迫降通告（80009）没能发出去，"
                     + "机载计算机不会接管降落监控。\n"
                     + "请检查链路后点卡片上的【重新迫降】补发（不必再写库）。"))
            return
        }
        // 成功路径**不弹框**（用户 2026-11-08 裁定）：确认框已经点过一次，成功后再弹一次
        // 是第二次打断。操作员看到的反馈是：卡片上出现【重新迫降】，以及飞机高度开始下降。
        // ‼️ 静默 ≠ 上位机已收到 —— 80009 在协议里没有应答。失败分支仍有明确弹框；
        //    若始终不下降，操作员按既定流程点【重新迫降】。
    }

    /// 救济：【重新迫降】（用户 2026-11-08）。
    ///
    /// ‼️ **零读写库**：库里已经是 `disposition = EMERGENCY_LANDING`，本动作只补发一条
    ///    就地降落指令。定位与 F3「直接降落」完全相同 —— 它不是业务动作，是"指令没收到"
    ///    之后的补发通道，因此**不弹确认框**（再问一次"确不确定迫降"只会拖慢应急）。
    /// ⚠️ 前置只做**前提类**检查（任务仍在飞、载具可达、链路在、坐标可用），
    ///    业务状态机与 QGC 指令执行进度一概不看（同 F3 的「不判」辖区）。
    function _execEmergencyReland(task) {
        var fresh = romView._freshTask(task)
        if (!fresh || fresh.status !== "IN_FLIGHT") {
            QGroundControl.showMessageDialog(romView, qsTr("无法重新迫降"),
                qsTr("该任务已不在飞行中，本次未生效。\n数据库与飞机均未做任何改动。"))
            return
        }
        // 按钮的 `visible` 已经保证这一点；防御一次 —— 判据若漂移，这里能拦住
        // "库没有迫降记录却发出一条就地降落指令"。
        if (fresh.disposition !== "EMERGENCY_LANDING") {
            QGroundControl.showMessageDialog(romView, qsTr("无法重新迫降"),
                qsTr("数据库中没有本任务的迫降记录，请改用「应急情况处理 → 迫降」。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        // 复用写库成功之后的那一段：同样的前提检查、同样的落点取法、同样的失败提示。
        romView._sendEmergencyLandingCommand(fresh)
    }

    //=========================================================================
    // 空中停止（飞行终止，`MAV_CMD_DO_FLIGHTTERMINATION(185)`）：
    // 确认框 → 先写库 → 再发「飞行终止」（用户 2026-12-01）
    //=========================================================================
    // 菜单标签随飞机档案的降落伞配置变化：带伞「锁桨抛伞」/ 无伞「锁桨坠机」；两者下发的
    // 是同一条 185，差别只在带伞时飞控会随之自动抛伞（见 OpsCommon.js 该常量的注释）。
    //
    // 顺序与全项目同一条（RESUME / 迫降 / 回航 / 停泊）：
    // **写库失败 ⇒ 一条飞控指令都不发**；写库成功而指令没发出 ⇒ 明确报「记录已写、指令未发出」。
    // 本动作**不可撤销**：185 的语义是终止本次飞行、忽略遥控输入直到断电重启 ——
    // 确认框必须先把这一点说清楚（见文件末 `flightTerminationConfirmDialog`）。

    /// 待确认的任务（确认框打开期间非 null）。
    property var _terminationPendingTask: null

    /// 写库请求是否在途（防重复提交；超时后丢弃迟到的响应）。
    property bool _terminationRequestPending: false

    /// 写库请求代次。理由与 `_emergencyRequestSeq` 逐字相同：只判 pending 会让
    /// 「第 1 次超时后重试」把迟到的 200 当成第 2 次的成功 ⇒ 发两次飞行终止。
    property int _terminationRequestSeq: 0

    /// 写库超时兜底（QML 的 XHR 没有 timeout，见 `resumeRequestTimer` 的注释）。
    /// 超时**不自动重发**：写库可能已在服务端生效，且飞行终止不可撤销。
    Timer {
        id: terminationRequestTimer
        interval: 10000; repeat: false
        onTriggered: {
            if (!romView._terminationRequestPending) return
            romView._terminationRequestPending = false
            romView._terminationRequestSeq++   // 作废这一代的迟到响应
            QGroundControl.showMessageDialog(romView, qsTr("空中停止未确认"),
                qsTr("请求超时：未收到服务器回应，飞行终止指令未下发。\n"
                     + "数据库是否写入未能确认，请核对后再决定是否重试（重试会再写一条记录）。"))
        }
    }

    /// 打开「空中停止」确认框。本函数**不写库、不发指令**：只把后果摆给用户看。
    /// 前置只做**前提类**检查（任务仍在飞、载具可达、链路在）——**不预判**飞控结论；
    /// PX4 侧没有滞空/高度闸（2026-12-02 裁定），本端也**不拿 `flying` 当闸**
    /// （理由与 `_sendEmergencyLandingCommand` 里同款注释：旧载具未收到 EXTENDED_SYS_STATE
    /// 时 `flying === false`，拿它当闸会吞掉一条本该发出的应急指令）。
    function _beginFlightTerminationConfirm(task) {
        var fresh = romView._freshTask(task)
        if (!fresh) {
            QGroundControl.showMessageDialog(romView, qsTr("无法执行空中停止"),
                qsTr("该任务已不在当前任务列表中（可能已结束或被撤销），本次未生效。"))
            return
        }
        if (fresh.status !== "IN_FLIGHT") {
            // 界面不出现裸枚举：文案单点在 `OpsCommon.statusLabel`（与站点视图同款）。
            QGroundControl.showMessageDialog(romView, qsTr("无法执行空中停止"),
                qsTr("任务当前状态为 %1，只有飞行中的任务可以执行空中停止。\n"
                     + "数据库与飞机均未做任何改动。")
                    .arg(OpsCommon.statusLabel(fresh.status ? fresh.status : "")))
            return
        }
        var v = romView._vehicleForTask(fresh)
        if (!v) {
            QGroundControl.showMessageDialog(romView, qsTr("无法执行空中停止"),
                qsTr("未找到该任务（%1）对应无人机的连接，请检查现场链路。\n"
                     + "数据库与飞机均未做任何改动。")
                    .arg(fresh.uav_no ? fresh.uav_no : "—"))
            return
        }
        if (romView._vehicleLinkLost(v)) {
            QGroundControl.showMessageDialog(romView, qsTr("无法执行空中停止"),
                qsTr("该无人机链路中断，无法下发飞行终止指令。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        // 设备完好性闸（用户 2026-12-01）：只有 `100`（危机）放行。菜单项本就是灰的，
        // 但菜单可能已经开着而完好性在打开瞬间变化 ⇒ 这里重查一次，别让置灰规则被绕过。
        if (!romView._flightTerminationAvailable(fresh)) {
            var integrityText = v.deviceStatus ? v.deviceStatus.integrityText : qsTr("未知")
            QGroundControl.showMessageDialog(romView, qsTr("无法执行空中停止"),
                qsTr("当前设备完好性状态为「%1」，只有危机（100）状态才允许执行空中停止。\n"
                     + "数据库与飞机均未做任何改动。").arg(integrityText))
            return
        }
        romView._terminationPendingTask = fresh
        flightTerminationConfirmDialog.open()
    }

    /// 确认框里「确认锁桨抛伞 / 锁桨坠机」：**先写库、写成功后才发 185**。
    /// 失败语义沿用同族（`_execEmergencyLanding`）：4xx ⇒ 明确"未生效、未发"；
    /// 超时/5xx ⇒ "结果未知、未发"；库已写而指令没发 ⇒ "记录已写、指令未发出"。
    function _execFlightTermination() {
        var task = romView._terminationPendingTask
        romView._terminationPendingTask = null
        if (!task) return
        if (romView._terminationRequestPending) return

        // 确认框开着的时候条件可能已经变化（任务结束、飞机掉线）⇒ 全部重查。
        var fresh = romView._freshTask(task)
        if (!fresh || fresh.status !== "IN_FLIGHT") {
            QGroundControl.showMessageDialog(romView, qsTr("空中停止已取消"),
                qsTr("等待确认期间任务状态已变化，本次未生效。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        var v = romView._vehicleForTask(fresh)
        if (!v || romView._vehicleLinkLost(v)) {
            QGroundControl.showMessageDialog(romView, qsTr("空中停止已取消"),
                qsTr("等待确认期间无人机链路中断，本次未生效。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        // 设备完好性闸（用户 2026-12-01）：确认框开着时完好性可能已离开「危机」，
        // 此时按"条件已变化"取消 —— 与菜单置灰同一份判据（`_flightTerminationAvailable`）。
        if (!romView._flightTerminationAvailable(fresh)) {
            QGroundControl.showMessageDialog(romView, qsTr("空中停止已取消"),
                qsTr("等待确认期间设备完好性状态已变化（不再是危机 100），本次未生效。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }

        // 坐标必填：185 本身不用坐标，但后端要用它生成**紧急处理记录**（事件行 lat/lon 是
        // 善后定位落点的初值；缺失或 0,0 一律回 400，见 `/tasks/:id/terminate`）。
        // 取不到就**不写库、不发指令**——与服务端同一条口径，别让操作员点完才发现什么都没做。
        var lat = v.coordinate ? v.coordinate.latitude : NaN
        var lon = v.coordinate ? v.coordinate.longitude : NaN
        if (!OpsCommon.isValidWaypoint(lat, lon)) {
            QGroundControl.showMessageDialog(romView, qsTr("空中停止已取消"),
                qsTr("未取到飞机当前位置，无法生成紧急处理记录。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        var body = {
            reason: romView._parachuteEquipped(fresh)
                    ? qsTr("监控员在飞行监控界面确认空中停止（锁桨抛伞）")
                    : qsTr("监控员在飞行监控界面确认空中停止（锁桨坠机）"),
            source: "qgc",
            lat: lat,
            lon: lon
        }
        var seq = ++romView._terminationRequestSeq
        romView._terminationRequestPending = true
        terminationRequestTimer.restart()
        romView._post("/api/tasks/" + fresh.task_id + "/terminate", body, function(status, data) {
            // 超时兜底已经向用户报过"未确认、指令未下发" ⇒ 迟到的响应一律丢弃。
            if (seq !== romView._terminationRequestSeq) return
            romView._terminationRequestPending = false
            terminationRequestTimer.stop()
            if (status === 0) {
                QGroundControl.showMessageDialog(romView, qsTr("空中停止未确认"),
                    qsTr("与服务器的通信中断，无法确认写库结果，飞行终止指令未下发。\n"
                         + "请先确认飞机状态，再决定是否重试（重试会再写一条记录）。"))
                console.warn("RomView 空中停止无响应（status 0）")
                return
            }
            // 成功 = 200 **且**回执明确说这是 FLIGHT_TERMINATION（中间层 200 HTML 页同样不可信）。
            if (status !== 200 || !data || data.status !== "FLIGHT_TERMINATION") {
                if (status >= 400 && status < 500) {
                    QGroundControl.showMessageDialog(romView, qsTr("空中停止未生效"),
                        ((data && (data.error || data.reason)) || ("HTTP " + status))
                        + qsTr("\n本次未生效，飞行终止指令未发出。"))
                } else {
                    QGroundControl.showMessageDialog(romView, qsTr("空中停止未确认"),
                        qsTr("服务器未确认操作记录已写入（HTTP %1），飞行终止指令未下发。\n"
                             + "数据库是否写入未能确认，请核对后决定是否重试（重试会再写一条记录）。")
                            .arg(status))
                }
                console.warn("RomView 空中停止写库失败:", status, JSON.stringify(data))
                return
            }
            // ---- 库已写：从这里开始，失败一律报「记录已写、指令未发出」----
            romView._sendFlightTerminationCommand(fresh)
        })
    }

    /// 写库成功之后才走到这里：下发 `MAV_CMD_DO_FLIGHTTERMINATION(185)`。
    ///
    /// ‼️ `param1 = 1` **必须**：规范规定 > 0.5 才触发终止，传 0 飞控回 DENIED、什么都不做
    ///    （见 `OpsCommon.js` 该常量的注释）。其余参数为空，传 0。
    /// ‼️ `showError = true`：飞控的 ACK 错误（如未解锁 DENIED）会以应用消息告知操作员，
    ///    不能吞掉；但本端**不把它当成"没发出去"**：命令确实已交给链路。
    function _sendFlightTerminationCommand(fresh) {
        var live = romView._vehicleForTask(fresh)
        if (!live) {
            QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                qsTr("未找到该任务无人机（deviceID %1）的连接。\n"
                     + "紧急处理记录与操作日志已写入数据库；链路恢复后请重新执行本菜单。")
                    .arg(fresh && fresh.device_id ? fresh.device_id : "—"))
            return
        }
        if (romView._vehicleLinkLost(live)) {
            QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                qsTr("链路中断，飞行终止指令未下发。\n"
                     + "紧急处理记录与操作日志已写入数据库；链路恢复后请重新执行本菜单。"))
            return
        }
        live.sendCommand(1, OpsCommon.MAV_CMD_DO_FLIGHTTERMINATION, true,
                         1, 0, 0, 0, 0, 0, 0)
        romView._poll()
        // 成功路径**不弹框**（同迫降）：确认框已经点过一次；操作员看到的反馈是飞机行为。
        // ⚠️ 185 的 ACK 不回到**本函数的回调**（sendCommand 没有回调），但失败不是静默的：
        //    `showError=true` 会把 DENIED/FAILED 以应用消息告知操作员（`MavCommandQueue`
        //    的 `showCommandAckError`）；本端不重复弹框。
    }

    /// 打开 RESUME 确认框（§5.1「确认框」：先弹框、不直接发指令）。
    /// 菜单项置灰时本就点不到这里，但仍重查一次 `_resumeAvailable`：菜单可能已开着而
    /// 状态在打开瞬间变化（1s 刷新周期内）。
    function _beginResumeConfirm(task) {
        if (!romView._resumeAvailable(task)) {
            QGroundControl.showMessageDialog(romView, qsTr("无法继续任务"),
                qsTr("当前条件不满足（异常状态已消失、模式已变化或链路中断）。\n"
                     + "数据库与飞机均未做任何改动。"))
            return
        }
        romView._resumePendingTask = task
        resumeConfirmDialog.open()
    }

    /// 确认框里「继续任务」：**先写库、写成功后才发 `AUTO_MISSION`**（2026-11-07 定）。
    ///
    /// 失败语义（§5.1「回执与失败」，逐字实现）：
    ///   · 写库失败 ⇒ 不发指令、不进入抑制期，提示"本次未生效、指令未发出"；
    ///   · 指令未发出（库已写）⇒ 记录保留为一次尝试，提示"记录已写、指令未发出"；
    ///   · 发送成功后 ⇒ 进入 n 秒抑制期，菜单置灰；是否生效由模式回读 + 异常状态判定。
    function _execResume() {
        var task = romView._resumePendingTask
        romView._resumePendingTask = null
        if (!task) return
        // 确认框打开期间条件可能已经变化（飞机恢复、链路断开、模式被改）⇒ 重查。
        // 此刻若照原样发出去，就可能把一架已经恢复的飞机再切一次模式。
        if (!romView._resumeAvailable(task)) {
            QGroundControl.showMessageDialog(romView, qsTr("继续任务已取消"),
                qsTr("等待确认期间条件已变化（异常状态消失、模式改变或链路中断），本次指令未发出。\n"
                     + "数据库未做任何改动。"))
            return
        }
        // `_resumeAvailable` 刚刚用**当前行**判过（指令权/状态/处置方式），这里取同一份当前行
        // 传给后续步骤；不要退回上面那个渲染快照。
        var fresh = romView._freshTask(task)
        if (!fresh) return
        var v = romView._vehicleForTask(fresh)
        if (!v) return   // _resumeAvailable 已保证非空，这里只做防御
        // `mode_before`：QGC 把载具的模式名映射成后端白名单值（不用字面量比较，理由见 _isAnomalyMode）。
        var modeBefore = (v.flightMode === v.rtlFlightMode) ? "auto_rtl" : "auto_loiter"
        var st = romView._resumeStates[Number(fresh.device_id)]
        var body = {
            mode_before: modeBefore,
            // `missionManager` / `currentIndex` 由 2026-11-07 的 Q_PROPERTY 暴露（此前 QML 够不到）。
            // 读不到时送 -1：后端允许"QGC 尚不知道当前序号"，恢复本身不依赖它。
            mission_seq: (v.missionManager && typeof v.missionManager.currentIndex === "number")
                         ? v.missionManager.currentIndex : -1,
            note: qsTr("监控员确认异常原因已解除，继续原航线任务"),
            telemetry_at: new Date().toISOString()
        }
        if (st && st.anomalySince > 0) body.anomaly_since = new Date(st.anomalySince).toISOString()
        if (v.coordinate && isFinite(v.coordinate.latitude) && isFinite(v.coordinate.longitude)
                && v.coordinate.latitude !== 0) {
            body.lat = v.coordinate.latitude
            body.lon = v.coordinate.longitude
        }
        var seq = ++romView._resumeRequestSeq
        romView._resumeRequestPending = true
        resumeRequestTimer.restart()
        romView._post("/api/tasks/" + fresh.task_id + "/resume", body, function(status, data) {
            // 超时兜底已经向用户报过"未确认、指令未下发" ⇒ 迟到的响应一律丢弃。
            // （若此时再补发 AUTO_MISSION，用户刚被告知"没发"，天上却发了。）
            // ‼️ 判代次而不只判 pending：超时后用户立刻重试时，第 1 次的迟到 200 会在
            //    第 2 次在途期间到达，只判 pending 会把它当第 2 次的成功 ⇒ 发两次指令。
            if (seq !== romView._resumeRequestSeq) return
            romView._resumeRequestPending = false
            resumeRequestTimer.stop()
            if (status === 0) {
                // 请求根本没发出去，或响应在网络上丢了：两种情况下我们都**不知道**库写了没有，
                // 不能替服务端担保"未做改动"。
                QGroundControl.showMessageDialog(romView, qsTr("继续任务未确认"),
                    qsTr("与服务器的通信中断，无法确认写库结果，AUTO_MISSION 未下发。\n"
                         + "请先确认飞机仍处于返航/悬停，再决定是否重试（重试会再写一条记录）。"))
                console.warn("RomView 继续任务无响应（status 0）")
                return
            }
            // ‼️ 成功 = 2xx **且回执明确说记录已落**。中间层 200 HTML 错误页、被截断的
            //    JSON、`operation_logged:false` 都必须按"写库结果未确认"处理——否则就是
            //    在库没写的情况下发指令，事后审计断链且界面不报错。
            if (status !== 200 || !data || data.operation_logged !== true) {
                if (status >= 400 && status < 500) {
                    // 4xx = 服务端**明确拒绝**，此时"库未写、指令未发"才是确定的。
                    QGroundControl.showMessageDialog(romView, qsTr("继续任务未生效"),
                        ((data && (data.error || data.reason)) || ("HTTP " + status))
                        + qsTr("\n本次未生效，指令未发出。"))
                } else {
                    // 5xx / 2xx 但不合契约：提交结果**未知**（COMMIT 报文丢失时服务端也可能
                    // 已提交），不许替服务端担保"未做改动"，也不许发指令。
                    QGroundControl.showMessageDialog(romView, qsTr("继续任务未确认"),
                        qsTr("服务器未确认操作记录已写入（HTTP %1），AUTO_MISSION 未下发。\n"
                             + "数据库是否写入未能确认，请核对后决定是否重试（重试会再写一条记录）。")
                            .arg(status))
                }
                console.warn("RomView 继续任务失败:", status, JSON.stringify(data))
                return
            }
            // 写库成功后才发 AUTO_MISSION。载具可能在写库往返期间掉线 ⇒ 重新定位。
            var live = romView._vehicleForTask(fresh)
            if (!live) {
                QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                    qsTr("未找到该任务无人机（deviceID %1）的连接。\n"
                         + "操作记录已写入；是否重试由你决定（重试会再写一条记录）。")
                        .arg(fresh && fresh.device_id ? fresh.device_id : "—"))
                return
            }
            if (romView._vehicleLinkLost(live)) {
                QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                    qsTr("链路中断，AUTO_MISSION 未下发。\n"
                         + "操作记录已写入；是否重试由你决定（重试会再写一条记录）。"))
                return
            }
            // ‼️ 写库往返期间模式可能已经变化（异常自解、操作员/别人切了 Land/Offboard 等）。
            //    此刻仍照原样发 AUTO_MISSION 会**覆盖当前模式**——尤其是降落/迫降途中被切回
            //    航线任务，后果比"少发一条指令"严重得多。条件已变 ⇒ 记录保留、指令不发。
            if (!romView._isAnomalyMode(live)) {
                QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                    qsTr("写库期间飞机的模式已变化（不再是返航/悬停），AUTO_MISSION 未下发，以免覆盖当前模式。\n"
                         + "操作记录已写入；是否重新处置由你决定（重试会再写一条记录）。"))
                return
            }
            // ‼️ 用 `setFlightModeChecked()` 而不是给 `flightMode` 属性赋值：后者 (void) 有两处
            //    静默失败——模式名不在本固件模式表（非 PX4 的 `missionFlightMode` 是空串）、
            //    或真正发帧前 primary link 消失——都会"看着成功"，让抑制期和之后的失败提示
            //    建立在一个根本没发出去的指令上。返回 false ⇒ 一个字节都没发，按"记录已写、
            //    指令未发出"处理，**不进入抑制期**。
            if (!live.setFlightModeChecked(live.missionFlightMode)) {
                QGroundControl.showMessageDialog(romView, qsTr("记录已写、指令未发出"),
                    qsTr("无法发送模式指令（当前固件不支持该模式，或链路已在发送前断开），AUTO_MISSION 未下发。\n"
                         + "操作记录已写入；是否重新处置由你决定（重试会再写一条记录）。"))
                return
            }
            // 指令已发出；是否生效由模式回读 + 异常状态判定。
            // ⚠️ 抑制期**只在指令发出后**开始：写库失败或上面几条提前返回时不得抑制。
            romView._beginResumeSuppression(Number(live.deviceID()))
            romView._poll()   // 库已写：卡片/任务数据立即刷新
        })
    }

    /// 进入 n 秒抑制期：期内收到的 RTL/悬停报文不置位，菜单保持置灰。
    /// `_resumeRevision++` 让 `enabled` 绑定**立刻**重估（不等下一次 1s tick）。
    function _beginResumeSuppression(deviceID) {
        var states = romView._resumeStates
        var st = states[deviceID]
        if (!st) {
            st = { active: false, lastAnomalyAt: 0, anomalySince: 0,
                   suppressedUntil: 0, linkWasLost: false, failNotified: false,
                   linkNotified: false, sawNormalSinceCommand: false }
            states[deviceID] = st
        }
        st.suppressedUntil = Date.now() + romView.resumeAnomalyWindowMs
        st.active = false
        st.linkWasLost = false
        st.failNotified = false
        st.linkNotified = false
        st.sawNormalSinceCommand = false
        romView._resumeRevision++
    }

    //=========================================================================
    // 右栏内容（设计文档 §4.1）
    //=========================================================================
    // 中段（航班列表）= （异常航班 ∪ 待我签入）（置顶常驻）∪ 在航航班，按 task_id 去重。
    // ‼️ 第 2 节的口径随选中状态变（用户 2026-09-23 定）：**选中某航线 ⇒ 只列该航线的；
    //    一条都没选中 ⇒ 列全部在航**（"所有在航无人机"）。
    // ‼️ 判据住 `OpsCommon.middleSectionTasks`（纯函数，可测），本视图只传实参——
    //    写成这里的 inline function 的话，QML 测试基础设施**测不到**它（§2.3）。
    // ‼️ 第三个实参 `_handoverById` 是 2026-09-24 裁定 丙-2 加的：置顶判据问的是
    //    「该谁动手」⇒ 必须走**待办**口径（`/handovers/pending`，按角色过滤），
    //    不能用任务自带的 `handover`（那是**事实**口径）。见 `awaitingMyCheckin`。
    // ‼️ 这里**只取拍平后的单一数组**。2026-09-29 曾另有一个 `_panelSplit`（调
    //    `middleSectionSplit`）专供"两节分开渲染"的分段标题用，同日段头被用户裁定删除
    //    ⇒ `_panelSplit` 一并删掉：它**唯一**的消费点就是传 `sectionBreak`。
    //    ⚠️ 删 `_panelSplit` **不影响** `_panelTasks` 的取值：写反成 `second.concat(first)`
    //      会让异常航班沉底，而"异常常驻置顶"正是裁定 ⑥ 的核心 —— 这一条由
    //      `tst_OpsCommon.qml` 的
    //      `test_middleSectionSplit_flattensToSameOrderAsMiddleSectionTasks` 钉住。
    //    ⚠️ 分节**行为**也没有消失：`middleSectionTasks` 内部调的就是 `middleSectionSplit`，
    //      第 1 节照旧不受航线选中过滤。删掉的只是"把两节分开渲染"，不是分节本身。
    readonly property var _panelTasks: OpsCommon.middleSectionTasks(romView._routeTasks,
                                                                   romView._selectedRouteId,
                                                                   romView._handoverById)
    // 段头 1（「异常 / 待我签入（置顶常驻）」）、段头 2（「全部在航航班」/「选中航线 XX 的
    // 航班」）与它们依赖的 `_selectedRouteName` 全部已删：用户 2026-09-29 裁定「两行段头全删」。
    // ⚠️ 后果（用户明示接受）：置顶节为什么置顶、以及第 2 节当前是不是"选中航线的航班"，
    //    界面上都不再有文字解释。
    // 陈旧提示条上的时刻（③ 上次**成功**的时刻）
    readonly property string _routeUpdatedText: romView._routeUpdatedAt
                                               ? Qt.formatTime(romView._routeUpdatedAt, "hh:mm:ss") : "—"

    // 右栏三段的**固定比例**（用户 2026-09-29 终裁：航线 : 航班 : 告警 = 40 : 50 : 10）。
    // ‼️ 三者之和必须恰好是 1.0：`ColumnLayout` 先按 `preferredHeight` 分配、再按
    //    `fillHeight` 摊差额，和不等于 1 时实际比例就不再是这里写的数——症状是
    //    "改了系数界面没变"，**不报错**。
    readonly property real _ratioRoute: 0.4
    readonly property real _ratioTask:  0.5
    readonly property real _ratioAlert: 0.1
    // 三段轮廓线的颜色。取比卡片描边（`#2a3a55`）亮一档的蓝灰：轮廓是**区域**的边界，
    // 与区域内卡片的边界同色会让两层框糊在一起，反而看不出分了几块。
    readonly property color _sectionOutlineColor: "#3d5175"
    // 轮廓线内缘到卡片之间的左右留白（用户 2026-09-29：「轮廓线里左右边界留 2-3 个像素即可，
    // 航线卡片和航班卡片也是如此」）。
    // 实际水平留白 = 面板的 `anchors.margins`（= 2，见下三处）**加上**这两个数 ⇒ 这里取 0，
    // 让"离框几像素"只有一个决定者。两处各留一点会**相加**，且改一处看不出预期效果。
    // ‼️ 只在本视图覆盖，**不动骨架的 `_taskCardMargin` / `_taskCardRightGap`**：
    //    前者被站点视图的机位边距 `_slotMargin` 反过来绑着（用户 2026-09-18「机位间隔参照
    //    任务列表中两个卡片的间隔」）⇒ 改它会连锁改动站点视图的**机位图版式**，那与本次报障无关。
    //    RomView 本来就在逐处显式传这两个参数，覆写是它既有的接线方式。
    // ⚠️ 骨架那个 `_taskCardRightGap: 20` 的注释写着「来历不明的右侧留白，只保持原值」，
    //    并记着用户曾要求"不能挤到右侧的滚动条"。本次用户明确要求压缩它，故本视图不再保留那 20。
    //    该注释里已实测过「本模块没有任何 ScrollBar」，压到 0 不会挤到谁。
    readonly property real _panelCardMargin: 0
    readonly property real _panelCardRightGap: 0
    // 动作弹框与**本视图的**任务卡同宽同列（`OpsShell` 那两个 `dialog*Gap` 的声明处有判据）。
    // ‼️ 卡片离右栏边缘的距离**不是**零，也**不是**骨架那 10 / 20：上面两个 `_panelCard*`
    //    只决定「卡片在**段框内**的留白」，卡片离右栏边缘还有段框的两层：
    //      `Layout.left/rightMargin: 6`（段框在 `ColumnLayout` 里的左右空位）
    //    + `anchors.margins: 2`（段框内那层 `anchors.fill` 的留白）
    //    ⇒ 卡片左缘 = 右栏左缘 + **8**、右缘 = 右栏右缘 − **8**。骨架缺省吃的是站点视图的
    //    10 / 20，照抄会让弹框与卡片在两侧各错开几个像素。
    //    用户 2026-11-28 三轮裁定统一为「弹框与任务卡边缘对齐」。
    dialogLeftGap:  8
    dialogRightGap: 8

    // 槽 ①（commandBarExtras）本视图不填，见文件头注释。
    rightPanelContent: Component {
        ColumnLayout {
            id: romRight
            anchors.fill: parent
            // 段与段之间的分隔（用户 2026-09-29：「两个功能段的轮廓线之间应该有几个像素的分隔」）。
            // ‼️ 原值 0 ⇒ 相邻两框的 1px 边框**贴在一起**，看起来是一条 2px 的粗线，
            //    读起来不像"两段之间"、像"这一段的框画重了"。
            // ⚠️ `ColumnLayout.spacing` 的两处间隙（6×2 = 12）是**从总高里扣**的：
            //    三段 `preferredHeight` 之和是右栏高的 100%，扣掉 12 之后按比例缩到 98.5%。
            //    比例关系不变，只是每段各少约 5px——这正是要的"分隔"。
            spacing: 6

            //-----------------------------------------------------------------
            // 数据陈旧 / 加载失败 提示条（§2.4）。成功一次即自动消失。
            // ‼️ 失败**不清空**地图与列表（陈旧好过空白：地图上飞机消失会被误读成"飞机没了"），
            //    但必须让用户**看得见**它陈旧了——静默陈旧的界面与正常的界面长得一样。
            //-----------------------------------------------------------------
            Rectangle {
                Layout.fillWidth: true
                Layout.leftMargin: 10; Layout.rightMargin: 10; Layout.topMargin: 6
                implicitHeight: staleText.implicitHeight + 8
                radius: 3
                color: romView._routeTasksStale ? "#5a2020" : "#4a3a10"
                border.color: romView._routeTasksStale ? "#ff3b3b" : "#ffc107"
                border.width: 1
                visible: romView._routeTasksStale || romView._routeLoadError !== ""
                Text {
                    id: staleText
                    anchors { left: parent.left; right: parent.right; verticalCenter: parent.verticalCenter }
                    anchors.leftMargin: 6; anchors.rightMargin: 6
                    wrapMode: Text.Wrap
                    color: "#ffd9a0"; font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                    text: romView._routeLoadError !== ""
                          ? romView._routeLoadError
                          : qsTr("数据更新于 %1，当前不可达").arg(romView._routeUpdatedText)
                }
            }

            //-----------------------------------------------------------------
            // 三段各包一层 `Rectangle` 只做一件事：**画轮廓线**
            //（用户 2026-09-29：「可以把各部分的标题去掉……可以使用轮廓线把各部分分别勾勒出来」）。
            // ⚠️ 边框**不写进三个面板内部**：那三个面板是站点视图共用的（`OpsView.qml` 也在用），
            //    框是"右栏怎么排版"的决定，属于使用方。面板内部加框会让站点视图跟着多两条线。
            // ‼️ 高度全部是**固定比例**（见 `_ratioRoute` 等三个常量），不让内容撑：
            //    内容一变（告警来一条、航班少一条）三段就互相挤，整个右栏跟着跳。
            //    代价是内容少的段留白——这是用户在"固定比例 / 随内容"两选项里**明示选定**的取舍。
            // ‼️ 三个 `fillHeight` 都得是 true：`ColumnLayout` 先按 `preferredHeight` 分配，
            //    再把差额按 `fillHeight` 摊平；缺了它，三段之和凑不满右栏时底部会空一条。
            // ‼️ 旧代码里上段的 `Layout.maximumHeight: romRight.height * 0.5` 已删。它是
            //    "上段最多占一半"，而中段**只有** `fillHeight`、没有最小高度 ⇒ 航线一多就把
            //    航班列表挤到只剩一张卡（正是 2026-09-29 报障里中段只剩一张卡的成因之一）。
            //    份额写死之后这个挤法不再可能。
            //-----------------------------------------------------------------

            // 上段：航线列表（常驻）。
            // ‼️ 「常驻」= **不看该航线有没有航班**（裁定 ③）——数据源是 ① 的缓存，
            //    不是 ③ 的轮询结果。
            Rectangle {
                id: routeSectionBox
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: romRight.height * romView._ratioRoute
                Layout.leftMargin: 6
                Layout.rightMargin: 6
                color: "transparent"
                border.color: romView._sectionOutlineColor
                border.width: 1
                radius: 4

                RouteListPanel {
                    id: routeListPanel
                    anchors.fill: parent
                    anchors.margins: 2
                    routes: romView._routeRows
                    ready: romView._routeCacheReady
                    selectedRouteId: romView._selectedRouteId
                    // 选中航线（骨架里 toggle：再点一次取消）；地图的 L2 由骨架按同一状态点亮
                    onRouteSelected: function(routeId) { romView.selectRoute(routeId) }
                    // 与中段同一个面板参数，两段的卡片因此天然同宽同距
                    // （留白取本视图的 `_panelCardMargin` / `_panelCardRightGap` = 0，见其定义）
                    cardMargin: romView._panelCardMargin
                    cardRightGap: romView._panelCardRightGap
                    cardGap: romView._taskCardGap
                    // 航线卡边框＝浅蓝（用户 2026-10-06：「RomView 的右边栏中的航线列表和
                    // 任务列表也加一个浅蓝色的边框，如刚刚你在OpsView中做的那样」）。
                    // 选中蓝仍然优先（见 `RouteListPanel.border.color`）。
                    cardBorderColor: "#6f9fd8"
                }
            }

            // 中段：航班列表（异常 ∪ 待我签入 置顶常驻 ∪ 选中航线的航班）
            Rectangle {
                id: taskSectionBox
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: romRight.height * romView._ratioTask
                Layout.leftMargin: 6
                Layout.rightMargin: 6
                color: "transparent"
                border.color: romView._sectionOutlineColor
                border.width: 1
                radius: 4

                TaskListPanel {
                    id: taskListPanel
                    anchors.fill: parent
                    anchors.margins: 2
                    // 本视图此前没有给这个面板 id（不用它的内部状态）；交接弹框的锚点要按 `task_id`
                    // 回列表里找卡片，才需要它。见下面 `Component.onCompleted`。
                    // 交接弹框的位置锚点（`OpsShell._handoverAnchorFn`）。与站点视图那一份对称——同一个
                    // 弹框住骨架、两个视图各注入一次自己的求值闭包。`null` 与负数是两回事，见
                    // `TaskListPanel.cardBottomYForTask`。
                    Component.onCompleted: romView._handoverAnchorFn = function(taskId) {
                        var y = taskListPanel.cardBottomYForTask(taskId)
                        if (y === null) return -1
                        return taskListPanel.mapToItem(romView, 0, y).y
                    }
                    // ⚠️ 置顶**必须真的置顶**（判据见 `middleSectionSplit`），反过来第 1 节
                    //    **每一条都得自带徽标说明自己为什么在顶上**：异常航班走 `abnormalLabel`，
                    //    待签入走 `_awaitingMe` 那条警示条。
                    // ‼️ 表头 `headerText` 已删（用户 2026-09-29：「可以把各部分的标题去掉，
                    //    使用的都是专业培训的熟练人员」）。段头 1 逐字承担的那句置顶承诺也随之
                    //    只剩徽标本身——不再有文字解释，这是用户明示接受的代价。
                    // 分段标题（`sectionBreak` / `sectionTitleFirst` / `sectionTitleSecond`）
                    // 不再传：用户 2026-09-29 裁定「两行段头全删」。`_panelTasks` 本身仍是
                    // `middleSectionTasks` 的输出，两节的**拼接顺序**（异常 ∪ 待签入 在前）
                    // 一字未动——删的是渲染，不是分节。
                    // 「性质」= 本站相对航线的角色。监控员没有 `site_id` ⇒ 恒回「—」⇒ 隐藏。
                    showTaskNature: false
                    tasks: romView._panelTasks
                    handoverById: romView._handoverById
                    nowMs: romView._now
                    mySiteId: romView._mySiteId
                    selectedTaskId: romView._selectedTaskId
                    // 站点专属动作组（起飞/降落/停泊/指定机位）在监控员视图**不出现**；
                    // 监控员自己的动作是"移交降落指挥"，由 isRouteMonitor 开（见 TaskListPanel:247）
                    showSiteActions: false
                    isRouteMonitor: romView._isRouteMon
                    // 与站点视图同一个面板，但留白**不共用**：本站的框是 RomView 独有的，
                    // 卡片要贴着框走（`_panelCardMargin` / `_panelCardRightGap` = 0 + 面板
                    // `anchors.margins` 2 ⇒ 离框 2px）；站点视图没有框，仍用骨架的 10 / 20。
                    // ⚠️ 两个视图各自决定留白，改一处**不会**影响另一处——这正是本次要的
                    //   （骨架那份还牵着机位图边距，动不得）。
                    cardMargin: romView._panelCardMargin
                    cardRightGap: romView._panelCardRightGap
                    cardGap: romView._taskCardGap
                    // 任务卡边框＝浅蓝，与上面航线列表、以及 `OpsView` 同一色值（用户 2026-10-06）。
                    // ⚠️ 三处字面量各自独立，改色值要一起改。
                    cardBorderColor: "#6f9fd8"
                    // 点整项由骨架写 _selectedTaskId 并发 taskSelected（机位同步是站点视图的事）
                    onTaskSelected: function(task) { romView.selectTask(task) }
                    onHandoverProposed: function(taskId, phase) { romView._proposeHandover(taskId, phase) }
                    onHandoverCancelRequested: function(handoverId) { romView._cancelHandoverWithFeedback(handoverId) }
                    // 【签入】接管本航班（ROUTE 相位）。**不弹窗**（同族先例见 OpsView 那一处注释）；
                    // 失败反馈走 `_checkinFromCard`——它住在骨架里，本视图因此不必自备错误提示机制
                    // （本视图除了下面那条陈旧提示条之外没有任何弹窗设施）。
                    // ⚠️ `task` 要收：`_checkinFromCard` 用它回查待办名单，决定失败后还有没有可重试
                    //    的对象。上面那条 `handoverCancelRequested` 少收一个参数是合法的（QML 允许
                    //    处理器少声明实参），但那是因为它不需要；不要照抄成习惯。
                    onCheckinRequested: function(handoverId, task) { romView._checkinFromCard(handoverId, task) }
                    // 「继续完成航线任务」的置灰判据（异常派生状态 / 模式 / 链路 / disposition）。
                    // 注入函数而不是值：面板只消费，判据唯一实现在本视图（`_resumeAvailable`）。
                    resumeAvailable: romView._resumeAvailable
                    // 应急菜单「锁桨抛伞 / 锁桨坠机」的标签判据（用户 2026-12-01）：
                    // 同一条注入模式（函数、不是值），数据来自 ③ devices[].parachute_equipped。
                    parachuteEquipped: romView._parachuteEquipped
                    // 「锁桨抛伞 / 锁桨坠机」的置灰判据（用户 2026-12-01）：只有设备完好性
                    // `100`（危机）才可点。同样注入函数、判据唯一实现在本视图
                    // （`_flightTerminationAvailable`），面板只消费。
                    flightTerminationAvailable: romView._flightTerminationAvailable
                    // 「应急情况处理」菜单的五项（用户 2026-11-06；2026-12-01 增第五项）。截至
                    // 2026-12-01 **五项全部已接线**：`RESUME`（确认框 → 写库 → 切 AUTO_MISSION）、
                    // `RETURN` / `DIVERT`（选点流程 → 写库 → 构造并上传航线）、`EMERGENCY_LANDING`
                    // （红确认 → 写库 → 下发 NAV_LAND）、`FLIGHT_TERMINATION`（红确认 → 写库 →
                    // 下发 185）。分支说明见 `_onEmergencyAction` 的文档注释。
                    onEmergencyActionRequested: function(task, action) {
                        romView._onEmergencyAction(task, action)
                    }
                    // 迫降的后续按钮（用户 2026-11-08）：【重新迫降】= 救济，只补发飞控指令、
                    // 零读写库（同 F3 定位）。落地后的处置已移交机载计算机（80009），
                    // 本端不再提供任何"关机"入口。
                    onEmergencyRelandRequested: function(task, cardBottomY) {
                        romView._execEmergencyReland(task)
                    }
                }
            }

            // 下段：机载告警（§6）
            // ‼️ **不要**把 `devices` 当成"该显示哪些告警"的判据：飞机落地转 PARKED 后会从
            //    `devices[]` 里消失，但它此刻若还在发 `STATUSTEXT`，那一行恰恰最该被看见。
            //    `devices` 在这里**只用来把 `device_id` 翻译成 `uav_no` 与 `task_no`**（§6.2 步骤 4）。
            // ‼️ 高度份额由**这里**的 `_ratioAlert` 给（10%），面板内部那个写死的
            //    `_listHeight := ScreenTools.defaultFontPixelHeight * 15` 已删：
            //    两个地方各定一次高度，改一处看不出效果（面板内部那个会赢），改错了也不报错。
            // ⚠️ 10% 在 971px 高的窗口上约 77px，扣掉内边距与实际行高（约 15–18px/行）
            //    大致只装得下一行半 ⇒ **两条告警就要滚动**。这是用户选定固定比例时已知的代价。
            Rectangle {
                id: alertSectionBox
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredHeight: romRight.height * romView._ratioAlert
                Layout.leftMargin: 6
                Layout.rightMargin: 6
                Layout.bottomMargin: 6
                color: "transparent"
                border.color: romView._sectionOutlineColor
                border.width: 1
                radius: 4

                AlertListPanel {
                    anchors.fill: parent
                    anchors.margins: 2
                    devices: romView._routeDevices
                }
            }
        }
    }

    //-------------------------------------------------------------------------
    // 「继续完成航线任务」确认框（设计稿 §5.1「确认框」，用户 2026-11-07）
    //-------------------------------------------------------------------------
    // 只对 RESUME 生效（迫降另有确认框，见文件末 `emergencyLandingConfirmDialog`；
    // 回航的确认框在 `OpsReturnFlow` 里）。
    // 版式复用 `OpsDialog` 深色皮肤；按钮语义见 `OpsDialogButton.qml`（2026-11-07 裁定）：
    // 继续任务 = 正常业务动作 ⇒ 绿；取消 ⇒ 白。
    // ⚠️ 定位不贴任务卡片：菜单信号不带卡片坐标，本视图也没有 `_confirmAnchorY` 这套锚点；
    //    直接垂直居中（与 `landBlockDialog` 的"无锚点来源"同款）。
    OpsDialog {
        id: resumeConfirmDialog
        parent: romView
        // ‼️ 2026-11-22：宽度拴在右栏上（去掉 320 下限与字号因子）；2026-11-28 三轮定稿为
        //    **与任务卡同宽同列** —— 本视图任务卡两侧各内缩 8（见文件上方 `dialogLeftGap`），
        //    规则单点在 `OpsCommon.panelDialogWidth`。内容由正文折行、按钮 `Flow` 折行适配。
        width: OpsCommon.panelDialogWidth(romView.rightPanelWidth, romView.width, romView.dialogLeftGap, romView.dialogRightGap)
        x: OpsCommon.panelDialogX(romView.rightPanelWidth, romView.width, romView.dialogLeftGap)
        y: (romView.height - height) / 2
        modal: true
        title: qsTr("继续完成航线任务")

        ColumnLayout {
            width: parent.width
            spacing: 8
            Text {
                Layout.fillWidth: true
                color: "#e6edf7"; font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                // 三行条目，与 `actionConfirmDialog` / `slotDialog` 的条目名逐字一致。
                // ⚠️ 模式名从**载具当前属性**取，不写字面量（中文界面会翻译）。
                text: {
                    var t = romView._resumePendingTask
                    if (!t) return ""
                    var v = romView._vehicleForTask(t)
                    var modeLabel = "—"
                    if (v && v.flightMode === v.rtlFlightMode) modeLabel = qsTr("返航（RTL）")
                    else if (v && v.flightMode === v.pauseFlightMode) modeLabel = qsTr("悬停")
                    return qsTr("飞行任务：%1\n无人机：%2\n当前异常：%3")
                        .arg(t.task_no ? t.task_no : "—")
                        .arg(t.uav_no ? t.uav_no : "—")
                        .arg(modeLabel)
                }
            }
            Text {
                Layout.fillWidth: true
                // 亮琥珀 `#ffc107` —— 深绿底 `#0f2f2c` 上 8.80:1（`OpsDialog.qml` 文件头的实算表）。
                color: "#ffc107"; font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                // 必须写明后果（§5.1）：恢复是按机上 `current_seq` 继续，可能掉头飞回已过航点。
                text: qsTr("将切回原航线任务：飞机飞回离开时的下一个航点，可能掉头飞回已经过的航点。")
            }
            // ‼️ `Flow` 而不是 `RowLayout`（2026-11-22）：弹框宽度与右栏严格相等后，窄栏放不下
            //    两颗按钮，`RowLayout` 不折行会横向溢出。
            //    2026-12-11：两颗按钮改由 `OpsCommon.fitRowButtonWidths` 按比例压到行宽内，
            //    始终保持一行；`Flow` 只作极端窄栏的兜底。
            //    ‼️ `layoutDirection: Qt.RightToLeft` 保持贴右缘的观感 ⇒ **声明顺序反转**
            //    （取消在前 ⇒ 先排到最右），视觉顺序仍是【继续任务】【取消】。
            Flow {
                id: resumeButtonRow
                Layout.fillWidth: true
                layoutDirection: Qt.RightToLeft
                spacing: Math.round(16 * ScreenTools.uiTextScaleFactor)
                // 宽度单点在 `OpsCommon.fitRowButtonWidths`（参数见该函数注释）。
                readonly property var _buttonWidths: OpsCommon.fitRowButtonWidths(
                    width, spacing,
                    [resumeCancelBtn.implicitWidth, resumeExecBtn.implicitWidth])
                // 白 = 取消
                OpsDialogButton {
                    id: resumeCancelBtn
                    text: qsTr("取消")
                    kind: "cancel"
                    width: resumeButtonRow._buttonWidths[0]
                    onClicked: { romView._resumePendingTask = null; resumeConfirmDialog.close() }
                }
                // 绿 = 继续任务（正常业务流程，非应急/救济）
                OpsDialogButton {
                    id: resumeExecBtn
                    text: qsTr("继续任务")
                    kind: "primary"
                    width: resumeButtonRow._buttonWidths[1]
                    onClicked: { resumeConfirmDialog.close(); romView._execResume() }
                }
            }
        }
    }

    //-------------------------------------------------------------------------
    // 「迫降」确认框（用户 2026-11-08）
    //-------------------------------------------------------------------------
    // 用户原话：「点击迫降后，需要弹出对话框来确认（"确认"按钮要用红色），确认后…
    // 先写库，再发指令」。
    // 版式与 `resumeConfirmDialog` 同款（`OpsDialog` 深色皮肤 + 自绘按钮），
    // 差别只有两处：确认按钮是**红**（`OpsDialogButton` 的 `danger` 档 —— 应急处理按
    // 2026-11-07 的语义裁定就是红），以及正文必须**写明后果**：落地在当前位置、
    // 不再飞向接机机位、不可撤销。
    // ⚠️ 定位同样不贴卡片（菜单信号不带坐标）：垂直居中。
    OpsDialog {
        id: emergencyLandingConfirmDialog
        parent: romView
        // ‼️ 2026-11-22：宽度拴在右栏上（去掉 320 下限与字号因子）；2026-11-28 三轮定稿为
        //    **与任务卡同宽同列** —— 本视图任务卡两侧各内缩 8（见文件上方 `dialogLeftGap`），
        //    规则单点在 `OpsCommon.panelDialogWidth`。内容由正文折行、按钮 `Flow` 折行适配。
        width: OpsCommon.panelDialogWidth(romView.rightPanelWidth, romView.width, romView.dialogLeftGap, romView.dialogRightGap)
        x: OpsCommon.panelDialogX(romView.rightPanelWidth, romView.width, romView.dialogLeftGap)
        y: (romView.height - height) / 2
        modal: true
        title: qsTr("确认迫降")

        ColumnLayout {
            width: parent.width
            spacing: 8
            Text {
                Layout.fillWidth: true
                color: "#e6edf7"; font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                // 条目名与 `resumeConfirmDialog` / `actionConfirmDialog` 逐字一致；
                // 位置取**确认框打开这一刻**的实时值（与将要写库的坐标同源）。
                text: {
                    var t = romView._emergencyPendingTask
                    if (!t) return ""
                    var v = romView._vehicleForTask(t)
                    var pos = "—"
                    if (v && v.coordinate && OpsCommon.isValidWaypoint(v.coordinate.latitude,
                                                                      v.coordinate.longitude)) {
                        pos = v.coordinate.latitude.toFixed(6) + ", "
                              + v.coordinate.longitude.toFixed(6)
                    }
                    return qsTr("飞行任务：%1\n无人机：%2\n当前位置：%3")
                        .arg(t.task_no ? t.task_no : "—")
                        .arg(t.uav_no ? t.uav_no : "—")
                        .arg(pos)
                }
            }
            Text {
                Layout.fillWidth: true
                // 亮琥珀 `#ffc107` —— 深绿底 `#0f2f2c` 上 8.80:1（`OpsDialog.qml` 文件头的实算表）。
                color: "#ffc107"; font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                // 必须写明：① 先写库再发指令（顺序对用户可见）；② 落点是当前位置、不再飞向接机机位；
                // ③ 不可撤销。三条都是操作员做这个决定时必须知道的后果。
                text: qsTr("确认后先把本次迫降写入数据库，写库成功后才向飞机下发就地降落指令。\n"
                           + "飞机将在当前位置下降着陆，不再飞向接机机位，落点由飞机自行决定；"
                           + "本操作不可撤销。")
            }
            // ‼️ `Flow` 而不是 `RowLayout`（2026-11-22）：同上，窄栏折行不溢出。
            //    2026-12-11：按钮宽改由 `OpsCommon.fitRowButtonWidths` 按比例压到行宽内。
            //    ‼️ RTL ⇒ **声明顺序反转**（取消在前 ⇒ 先排到最右），
            //    视觉顺序仍是【确认迫降】【取消】。
            Flow {
                id: emergencyButtonRow
                Layout.fillWidth: true
                layoutDirection: Qt.RightToLeft
                spacing: Math.round(16 * ScreenTools.uiTextScaleFactor)
                // 宽度单点在 `OpsCommon.fitRowButtonWidths`（参数见该函数注释）。
                readonly property var _buttonWidths: OpsCommon.fitRowButtonWidths(
                    width, spacing,
                    [emergencyCancelBtn.implicitWidth, emergencyExecBtn.implicitWidth])
                // 白 = 取消（不改变任何状态）
                OpsDialogButton {
                    id: emergencyCancelBtn
                    text: qsTr("取消")
                    kind: "cancel"
                    width: emergencyButtonRow._buttonWidths[0]
                    onClicked: { romView._emergencyPendingTask = null; emergencyLandingConfirmDialog.close() }
                }
                // 红 = 迫降（应急处理；`OpsDialogButton` 三档语义里唯一的红档）
                OpsDialogButton {
                    id: emergencyExecBtn
                    text: qsTr("确认迫降")
                    kind: "danger"
                    width: emergencyButtonRow._buttonWidths[1]
                    onClicked: {
                        emergencyLandingConfirmDialog.close()
                        romView._execEmergencyLanding()
                    }
                }
            }
        }
    }

    //-------------------------------------------------------------------------
    // 「空中停止」确认框（飞行终止，用户 2026-12-01）
    //-------------------------------------------------------------------------
    // 菜单项叫「锁桨抛伞」/「锁桨坠机」；两者下发的都是 `MAV_CMD_DO_FLIGHTTERMINATION(185)`。
    // 版式与 `emergencyLandingConfirmDialog` 同款；确认按钮**红**（不可撤销的应急处理），
    // 正文必须写明后果——**且按带伞/无伞分开说**：无伞时是坠机，不能沿用"会抛伞"的措辞。
    // ⚠️ 定位同样不贴卡片（菜单信号不带坐标）：垂直居中。
    OpsDialog {
        id: flightTerminationConfirmDialog
        parent: romView
        width: OpsCommon.panelDialogWidth(romView.rightPanelWidth, romView.width, romView.dialogLeftGap, romView.dialogRightGap)
        x: OpsCommon.panelDialogX(romView.rightPanelWidth, romView.width, romView.dialogLeftGap)
        y: (romView.height - height) / 2
        modal: true
        property bool _parachute: romView._terminationPendingTask
                                 ? romView._parachuteEquipped(romView._terminationPendingTask) : false
        title: flightTerminationConfirmDialog._parachute ? qsTr("确认锁桨抛伞") : qsTr("确认锁桨坠机")

        ColumnLayout {
            width: parent.width
            spacing: 8
            Text {
                Layout.fillWidth: true
                color: "#e6edf7"; font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                text: {
                    var t = romView._terminationPendingTask
                    if (!t) return ""
                    return qsTr("飞行任务：%1\n无人机：%2")
                        .arg(t.task_no ? t.task_no : "—")
                        .arg(t.uav_no ? t.uav_no : "—")
                }
            }
            Text {
                Layout.fillWidth: true
                // 亮琥珀 `#ffc107` —— 深绿底 `#0f2f2c` 上 8.80:1（`OpsDialog.qml` 文件头的实算表）。
                color: "#ffc107"; font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                // 三条必须让操作员看到：① 先写库再发指令；② 带伞/无伞各自的物理后果；
                // ③ 不可撤销（飞控忽略遥控输入直到断电重启）。
                text: {
                    var head = qsTr("确认后将生成一条紧急处理记录并写入操作日志，写库成功后才向飞机下发「空中停止」（飞行终止）指令：")
                    var tail = qsTr("\n本操作不可撤销，飞控会忽略遥控等输入直到断电重启。")
                    if (flightTerminationConfirmDialog._parachute) {
                        return head + qsTr("立即停止电机，并自动抛出降落伞。飞机将失去全部动力。") + tail
                    }
                    return head + qsTr("立即停止电机。本机未配备降落伞，飞机将失去动力直接坠落（坠机）。") + tail
                }
            }
            // 宽度规则同 `resumeButtonRow`：按比例压到行宽内，始终一行。
            Flow {
                id: romTerminationButtonRow
                Layout.fillWidth: true
                layoutDirection: Qt.RightToLeft
                spacing: Math.round(16 * ScreenTools.uiTextScaleFactor)
                readonly property var _buttonWidths: OpsCommon.fitRowButtonWidths(
                    width, spacing,
                    [romTerminationCancelBtn.implicitWidth, romTerminationExecBtn.implicitWidth])
                // 白 = 取消（不改变任何状态）
                OpsDialogButton {
                    id: romTerminationCancelBtn
                    text: qsTr("取消")
                    kind: "cancel"
                    width: romTerminationButtonRow._buttonWidths[0]
                    onClicked: { romView._terminationPendingTask = null; flightTerminationConfirmDialog.close() }
                }
                // 红 = 执行空中停止（不可撤销的应急处理）
                OpsDialogButton {
                    id: romTerminationExecBtn
                    text: flightTerminationConfirmDialog._parachute ? qsTr("确认锁桨抛伞") : qsTr("确认锁桨坠机")
                    kind: "danger"
                    width: romTerminationButtonRow._buttonWidths[1]
                    onClicked: {
                        flightTerminationConfirmDialog.close()
                        romView._execFlightTermination()
                    }
                }
            }
        }
    }

}
