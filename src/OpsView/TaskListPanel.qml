import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

import "OpsCommon.js" as OpsCommon

//==========================================================================
// 任务列表面板（OpsView / RomView 共用）
//
// 只负责"画列表 + 收点击"：一切判据来自**输入属性**或 `OpsCommon` 纯函数，
// 一切动作以**信号**抛出，本文件不持有网络、弹窗、机位、地图。
//
// 三类输入的来路不同，别混：
//   ① 纯函数判据 → `OpsCommon`，实参显式传入 ⇒ 绑定依赖落在调用点的实参表达式上；
//   ② 依赖 QML 单例的判据（`multiVehicleManager` 在线、机位占用）→ **注入的函数属性**
//      `canTakeoffFn` / `takeoffBlockReasonFn`——`.pragma library` 里读不到单例；
//   ③ 视图状态（选中项、本站、时间）→ 普通属性。
//
// ‼️ 卡片宽度里为左空位**预留**，让位靠 `ListView.leftMargin` —— 纵向 ListView 会把
//    委托的 `x` 压回 **0**，写 `x:` 让位会**静默失效**（宽度是少了、位置却没动 ⇒ 空位
//    全长到右边，正好与要求相反）。见下方两个 ListView 上的 `leftMargin`。
//==========================================================================
ColumnLayout {
    id: panel
    spacing: 0

    // 卡片下缘相对**本组件**的 y，随八个"要弹确认框"的信号回传给视图侧。
    // ‼️ 必须走 `mapToItem`：纵向 `ListView` 会覆写 delegate 的 `x`/`y`，`card.y` 是列表内的
    //    逻辑位置（`card.x` 恒为 0），与屏幕上的位置无关 —— 直接读它会让确认框定位到别处。
    function cardBottomYOf(cardItem) {
        return cardItem.mapToItem(panel, 0, cardItem.height).y
    }

    // 按任务 id 求该卡片的下缘 y（同样相对本组件）；该任务当前**不在列表里则返回 `null`**。
    //
    // ‼️ 谁要它：交接弹框（`OpsShell.handoverDialog`）。那个框有**两个**打开点，其中"待办到达
    //    自动弹出"那一路（`_notifyNewPending`）手里**只有一条交接数据、没有触发卡片**，只能按
    //    `task_id` 回列表里找。用户 2026-09-28 裁定：这种情况也**贴该任务的卡片下缘**，
    //    不退回居中。（另一个打开点 `_checkinFromCard` 同样走这里，两个入口同一条口径。）
    //
    // ‼️ 为什么是"遍历委托"而不是"在 `tasks` 里找下标再乘行高"：卡片高度**随内容变**
    //    （按钮行/提示条的条数不同就不同），行高**不是常数** ⇒ 下标×行高会落到别的卡片上，
    //    而且错得不明显（看着只像"贴得不太准"）。
    //
    // ⚠️ 回传的是**几何、不是"有效位置"**：委托滚出列表可视区时 `mapToItem` 会给出负值或
    //    大于列表高的值。这里只如实回传，有效性由调用方（骨架，它才拿得到窗口高）判。
    // ‼️ "没有这张卡"用 `null`、**不能**用 -1：调用方要把这个 y 再过一次 `mapToItem` 换算到
    //    视图根上，而 `mapToItem(..., 0, -1)` 会得到一个**看着完全合法**的坐标（列表顶再往上
    //    一格），弹框就会被静默贴到列表顶上。两种"负数"必须区分：`null` = 没这张卡；
    //    负实数 = 卡在列表里、只是滚到可视区上方了。
    function cardBottomYForTask(taskId) {
        if (taskId === undefined || taskId === null) return null
        var kids = taskList.contentItem ? taskList.contentItem.children : null
        if (!kids) return null
        for (var i = 0; i < kids.length; i++) {
            var d = kids[i]
            // ‼️ 判据是委托**自己声明的** `task`，读到 `undefined` 就跳过 —— 这一条同时排掉了
            //    `contentItem.children` 里混着的非委托对象（实测 `model: [3 项]` 时
            //    `children.length` 可以是 **4**）。
            // ‼️‼️ **不能**在这里读 `d.modelData`：委托里的 `modelData` 是 `ListView` 经
            //    `QQmlContext` 注入的**上下文属性**，不是委托对象的属性 ⇒ 从外部读**恒为
            //    `undefined`**（2026-09-28 离屏探针实测：已知 `task_id=222` 的那张卡，
            //    读 `d.modelData` 全为 undefined ⇒ 本函数恒回 `null`）。而失败形状是**静默**
            //    的——弹框照常出现、只是永远不贴卡片。所以 delegate 上那行
            //    `property var task: modelData` 是**本函数的必要前提**，删掉它这里不会报错。
            if (d && d.task && d.task.task_id === taskId) return cardBottomYOf(d)
        }
        return null
    }

    //-------------------------------------------------------------------------
    // 输入
    //-------------------------------------------------------------------------
    property var    tasks: []
    property var    handoverById: ({})          // {task_id: handover}，仅 PENDING
    property real   nowMs: 0                    // 由视图的 1s Timer 驱动（倒计时/超时/遥测新鲜度）
    property int    mySiteId: -1
    property int    selectedTaskId: -1
    property bool   showSiteActions: false      // 站点视图 ∧ SITE_ATC（出站/进站按钮组）
    property bool   isRouteMonitor: false       // 监控员视图（移交降落指挥）
    // 「继续完成航线任务」当前是否可点（设计稿《应急情况处理》§5.1，2026-11-07）。
    // 由视图注入 `function(task) -> bool`：判据全在视图侧（异常派生状态、抑制窗口、载具模式、
    // 链路、disposition），本文件不碰载具也不碰时间。**未注入 ⇒ 恒置灰**（fail-closed）：
    // 站点视图没有这项动作，将来若忘了接线，表现是"灰着点不动"，不会误发指令。
    // ⚠️ 绑定依赖穿过函数调用：该函数内部读视图的 `_resumeRevision`（1s 自增）⇒
    //    抑制期结束/异常状态变化会触发这里重估，不需要另开 Timer。
    property var    resumeAvailable: null
    // 某架飞机是否配备降落伞（应急菜单「锁桨抛伞 / 锁桨坠机」的标签来源，用户 2026-12-01）。
    // 由视图注入 `function(task) -> bool`；面板**两视图共用**，数据源由注入方决定：
    //   · 监控员视图：③ `devices[].parachute_equipped`（`RomView._parachuteEquipped`）；
    //   · 站点视图：`GET /api/uavs`（`OpsView._parachuteEquipped`，不轮询 ③）。
    // **未注入或读不到 ⇒ 按 false（未配备）**：fail-closed —— 没有依据时不能承诺会抛伞。
    property var    parachuteEquipped: null
    // 「锁桨抛伞 / 锁桨坠机」当前是否可点（用户 2026-12-01：设备完好性 `111` 置灰、
    // 变成 `100` 才允许）。由视图注入 `function(task) -> bool`，判据在视图侧：
    //   · 监控员视图：`RomView._flightTerminationAvailable`（只收 IN_FLIGHT）；
    //   · 站点视图：`OpsView._flightTerminationAvailable`（TAKEOFF / IN_FLIGHT / LANDING；
    //     LANDING 是 2026-12-02 给降落机场签入后的卡片放开的）。
    // 两者最终都落到 `OpsCommon.flightTerminationAllowed`。
    // **未注入 ⇒ 恒置灰**（fail-closed）：没有完好性依据时，不能给操作员一个可点的
    // "停机抛伞"入口。`enabled:` 里的 `=== true` 不能省 —— 注入函数返回 undefined 时
    // QML 会把绑定当成"无值"、`enabled` 退回默认的 **true**（同 `resumeAvailable` 的坑）。
    property var    flightTerminationAvailable: null
    // 站点视图的两个勾选框（「出站」/「进站」）。卡片**配色**要用它们：
    // 调用方传进来的 `tasks` 已经是 `OpsCommon.siteTasks(...)` 过滤+排序过的结果，
    // 而"这张卡属于哪一段"这件事在**面板里**必须重算一遍（拿不到段号）⇒ 得把同一个
    // 开关一并传进来。**不传就会静默出错**：两个默认 `false` ⇒ `siteSection` 恒回 -1
    // ⇒ 每张卡都判成"非进站"⇒ 一律涂出站色，而列表顺序仍是对的（看起来只是"颜色没生效"）。
    // ⚠️ 监控员视图（`RomView`）不传：它走 `middleSectionTasks`，且叠在 `showSiteActions`
    //    上的那道闸已经把它的段号按 `-1` 处理（见 `_inboundCard`）。
    property bool   outbound: false
    property bool   inbound: false
    property real   cardMargin: 10              // 卡片左空位；站点视图传机位左空隙，与之对齐
    property real   cardRightGap: 20
    property real   cardGap: OpsCommon.taskCardGap
    // 普通卡片的边框色（用户 2026-10-06：「每个卡片加一个浅蓝色的边框」）。
    // 默认值 = 改动前的原色 `#2a3a55`，与 `cardMargin`/`cardRightGap` 同族——**由视图各自
    // 决定**：两个使用方现在**都**传浅蓝（`OpsView` 与 `RomView`，用户同日先后点名）。
    // 保留属性而不直接把下面 delegate 里的字面量改掉，是为了让"浅蓝"这个决定留在**调用方**：
    // 将来哪个视图想要原色，不传即可，不必回来动面板。
    // ‼️ 它**不覆盖**三种语义边框色：超时红 / 选中蓝 / 进站青绿在 `border.color` 里优先级
    //    更高（见那里的三元链）。把它们一起涂成浅蓝等于删掉「超时」与「已选中」两个信号。
    property color  cardBorderColor: "#2a3a55"
    // 进站卡的配色（用户 2026-10-02 裁定⑥：「出站任务，与入站任务使用不同颜色的边框和
    // 背景显示」）。**只此一处定义**：卡片的 `color` 与 `border.color` 都读它——
    // 两处各写一遍字面量的话，将来改配色漏掉一处就是"青绿底 + 蓝边框"，而它不会报错。
    // 出站色不进属性：那是既有色值，散在 `color`/`border.color` 的 else 分支里，本次不动。
    readonly property color inboundCardColor:       "#0f2f2c"
    readonly property color inboundCardBorderColor: "#26a69a"
    // ‼️ 中段的分段标题（`sectionBreak` / `sectionTitleFirst` / `sectionTitleSecond`，
    //    2026-09-29 加、同日**删**）——用户看过实际界面后的裁定：「两行段头全删」。
    //    它们原是为「点航线，航班列表不变」这个报障加的缓解手段（拍平渲染让用户看不出
    //    「这几条为什么留在列表里」）。删掉后那个观感问题**重新暴露**，这是用户明示接受的：
    //    置顶节目前只剩卡片自带的 `备降`/`回航` 徽标作解释。
    // 「性质」栏 = 本站相对这条航线的角色（出站/进站，`taskNature`）。
    // ‼️ 监控员**没有 `site_id`**（`table_user_role.site_id` 为 NULL，真库实测）⇒
    //    `taskNature` 恒回「—」⇒ 这一栏对监控员**永远是空话**，不是"数据没下发"。
    //    裁定（2026-09-29）：**按视图隐藏**这一栏，而不是给监控员补一个 site_id。
    property bool   showTaskNature: true
    // 报文源：QGC 的载具模型——逐帧、纯内存，**不是**数据库。`QmlObjectListModel`：
    // `.count` + `.get(i)`（`vehicles[i]` / `.length` 都是 undefined）。载具在心跳超时
    // 3.5s 后被 `VehicleLinkManager` 摘掉，故"查得到"⟺"在线"（详见 `OpsCommon.hasLiveTelemetry`）。
    readonly property var vehicles: QGroundControl.multiVehicleManager.vehicles

    // 注入的求值函数：依赖 multiVehicleManager / 机位，无法纯函数化。
    // 传 null 时按钮**置灰且提示为空**（fail-closed），不会误放行。
    property var    canTakeoffFn: null
    property var    takeoffBlockReasonFn: null

    //-------------------------------------------------------------------------
    // 内部状态（不是输入）
    //-------------------------------------------------------------------------
    // 「本进程内见过它在空中」的 deviceID 集合 —— 迫降落地判据的**前提**（见卡片
    // `_emergencyLanded`）。
    //
    // ‼️ 为什么必须有它：单看 `!flying && !armed` 在**遥测首帧到达之前**是"首拍即真"——两个
    //    属性的初值都是 `false`。那一拍上的任务若已是 `IN_FLIGHT + disposition=EMERGENCY_LANDING`
    //    （典型：QGC 重启后重新拉到列表、飞机其实还在空中），会立刻把【重新迫降】判成"已落地"
    //    藏掉，而那是**最需要它**的时刻。⇒ 必须先见过 `flying === true` 至少一拍。
    //    与 `OpsView._landFlowTick` 的 `_landSawAirborne` 同一条判据、同一理由。
    //
    // 键用 **deviceID 而不是 task_id**：地面事实跟着飞机走；而且卡片委托会随滚动重建，
    // 状态必须挂在面板上（挂在委托里的字段一滚就丢）。
    // ⚠️ 必须**整体换新对象**（不是就地改字段）——QML 的 `property var` 只在赋值时发 changed，
    //    就地写 `_everAirborne[id] = true` 不会让读它的绑定重估。
    property var _everAirborne: ({})
    function noteAirborne(deviceId) {
        var id = Number(deviceId)
        if (!(id > 0) || _everAirborne[id] === true) return
        var next = {}
        for (var k in _everAirborne) next[k] = _everAirborne[k]
        next[id] = true
        _everAirborne = next
    }

    //-------------------------------------------------------------------------
    // 输出
    //-------------------------------------------------------------------------
    signal taskSelected(var task)
    // ‼️ 下面**九个**信号（起飞/保持固定翼降落/切换多旋翼降落/直接降落/停泊/签出/回航/取消交接/
    //    **指定机位**）各多带一个 `cardBottomY`：它们弹出的框要
    //    贴在**触发它的那张卡片**下缘（用户 2026-09-28 要求）。视图侧算不出这个位置——纵向
    //    `ListView` 会覆写 delegate 的 `x`/`y`，直接读 `card.y` 拿到的是**列表内的逻辑位置**，
    //    与屏幕位置无关。所以在这里用 `mapToItem` 求卡片下缘（相对本组件），回传后由视图侧
    //    再换算成窗口坐标。取值一律走 `cardBottomYOf()`，别在各处重写这个表达式。
    //    ⚠️ `assignSlotRequested` 是 2026-10-08 用户第三轮**补进来的**：他要求机位选择框也守
    //    这条惯例——「位置，我们的惯例是显示在对应任务卡片的下方」。改前它不给锚点，弹框
    //    落在 (0,0)（屏幕左上角）。它是**唯一**一个不弹"红绿确认框"而弹别的东西却仍需定位的信号。
    //    ⚠️ 仍不给的：`taskSelected`（不弹框，只是选中）；`handoverProposed`/`checkinRequested`
    //    弹的是别的东西，给它们加会让"哪些信号要定位"失去单一口径。
    signal takeoffRequested(var task, real cardBottomY)
    signal landRequested(var task, real cardBottomY)
    /// F1「降落」：保持固定翼进近、正常降落（走闸 + 写库）。设计稿 §9.8.2 组合 ①。
    signal keepFwLandRequested(var task, real cardBottomY)
    /// F3「直接降落」（原名「MC方式降落」，用户 2026-10-08 改名）：先转多旋翼、**救济**路径
    /// （不走闸、不读写数据库）。设计稿 §9.8.2 组合 ③。
    signal mcRescueLandRequested(var task, real cardBottomY)
    signal parkRequested(var task, real cardBottomY)
    signal assignSlotRequested(var task, real cardBottomY)
    signal handoverProposed(int taskId, string phase)
    // `task` 是可选的第二个载荷（用户 2026-09-23 要求取消/撤回也弹窗确认，弹窗里要写出是哪一单）。
    // 消费端少收后面的参数是合法的，RomView 因此不必跟着改（它只收 `handoverId`）。
    signal handoverCancelRequested(int handoverId, var task, real cardBottomY)
    // 回航（用户 2026-09-23 流程规格；2026-11-07 改为选点）：中段飞行卡片上的【回航】。
    // 与上面两条一样**只抛信号**——选点弹窗、确认、写库、构造并上传倒序航线都在视图/后端，
    // 本文件不碰网络也不碰载具。
    signal returnRequested(var task, real cardBottomY)
    // 中段飞行的【签出】（用户规格：「飞机起飞进入 IN_FLIGHT，site_atc 中段的飞行任务卡片变为：
    // 签出、回航」；三个动作都要弹窗确认）。**刻意不复用 `handoverProposed`**：那个信号同时供
    // TAKEOFF 阶段的「申请切出」和监控员视图的「移交降落指挥」使用，而这次只有 IN_FLIGHT 这一格
    // 要加二次确认；挤进同一个信号就得靠"status 是不是 IN_FLIGHT"来分辨该不该弹窗，
    // 两处判据一旦漂移，要么该弹的不弹、要么不该弹的弹。
    signal checkoutRequested(var task, real cardBottomY)
    // 接收方**签入**（接管）本航班：站点侧签入 LANDING、监控员侧签入 ROUTE。
    // ‼️ 一条信号服务两个相位、**不带相位参数**——相位由 `handoverId` 唯一确定，提交端点
    //    也只有一个（`POST /handovers/:id/accept`，后端自己按 `phase_to` 分支）。加一个
    //    `phase` 参数只会多出一个**可以填错**的自由度，而填错了没有任何东西会报错：
    //    照样 POST 到同一个端点，后端按库里那条记录的**真实**相位处理 ⇒ 参数自带误导性。
    // ‼️ 与 `handoverProposed` 的分工：那个是**提出**交接（带 `phase`，因为提出时库里还没有
    //    这条记录、相位正是要参数化的东西）；这条是**接受一条已存在的**交接，相位已经写在
    //    那行数据上了。
    // `task` 是可选的第二个载荷，理由同 `handoverCancelRequested`（视图侧要写"是哪一单"）。
    signal checkinRequested(int handoverId, var task)
    // 监控员卡片上的「应急情况处理」菜单（用户 2026-11-06）。与同族信号一样**只抛动作名**，
    // 本文件不碰网络、不碰载具。
    // ⚠️ 动作名是**占位约定**，不是后端字段：`RESUME`（继续完成航线任务）/ `RETURN`（回航）/
    //    `DIVERT`（备降）/ `EMERGENCY_LANDING`（迫降）/ `FLIGHT_TERMINATION`（空中停止，
    //    菜单标签按带伞/无伞显示「锁桨抛伞」或「锁桨坠机」）。接线时由视图侧决定每个动作走哪条链路。
    // 2026-11-07：`RESUME` 已接线（`POST /tasks/:id/resume` → 切 `AUTO_MISSION`，见
    // `RomView._onEmergencyAction`）；2026-11-08：`EMERGENCY_LANDING` 已接线（确认框 →
    // `POST /tasks/:id/disposition` → 写库成功后下发就地降落）；2026-11-09：`DIVERT` 已接线
    // （`RomView._onEmergencyAction` → `OpsDivertFlow`：查候选 → 选点 → 确认 → `POST /divert`
    // → 上传备降航线）。五项动作现在都有出口，本文件仍只负责抛出动作名。
    // 置灰判据由视图经 `resumeAvailable` 注入——本文件不知道"异常状态"是什么。
    signal emergencyActionRequested(var task, string action)

    // 迫降的后续按钮（用户 2026-11-08）。与同族一样只抛信号，不碰网络/载具。
    //
    // 【重新迫降】= 救济入口，定位与 F3「直接降落」相同：库里已经宣告过迫降
    //   （`disposition === "EMERGENCY_LANDING"`），本动作**只补发飞控指令、零读写库**。
    //   用户原话：「先写库，再发指令，如果指令没收到，需要有救济途径（类似降落阶段中的
    //   "直接降落"）」。为什么需要它：写库成功而指令没发出（链路断 / 载具掉线 / 坐标丢失）
    //   时，重走菜单要"打开菜单 → 迫降 → 确认框 → 再写一次库"，应急时太慢，而且那句
    //   "不可撤销"的确认文案会让人以为不能重发。
    //
    // 落地后的处置（含关机）已移交机载计算机：下发时就地降落指令后会紧跟一条 80009
    // `EMERGENCY_LANDING_CMD`，上位机据此接管降落监控与落地后的收尾。本端**不再**提供
    // 任何关机按钮 —— 空中误按就是坠机，风险不可控（用户 2026-11-08 明确要求去掉）。
    signal emergencyRelandRequested(var task, real cardBottomY)

    // 站点视图卡片上的「锁桨抛伞 / 锁桨坠机」（用户 2026-12-01：「把'停桨抛伞'的控制逻辑
    // 复制到起飞控制界面」，并明确「沿用 qgc1 相同的逻辑和流程」）。
    // 出现于四档卡：
    //   · TAKEOFF 出站卡（【申请切出】）；
    //   · IN_FLIGHT 出站卡（【签出】/【回航】；签出在途时是【取消】，按钮仍在场）；
    //   · IN_FLIGHT 进站卡（【降落】/【切换多旋翼降落】，2026-12-02 追加）；
    //   · LANDING 进站卡（在线且未落地，2026-12-02 追加）。
    // 由本行的占位项推到卡片右缘。
    // ‼️ 与同族信号一样**只抛信号**：确认框、写库（`POST /tasks/:id/terminate`）、下发
    //    `MAV_CMD_DO_FLIGHTTERMINATION(185)` 全部在 `OpsView`，本文件不碰网络也不碰载具。
    // 置灰判据（设备完好性只有 `100` 可点）与标签（带伞/无伞）同监控员视图：由视图经
    // `flightTerminationAvailable` / `parachuteEquipped` 注入函数，本文件只消费。
    signal flightTerminationRequested(var task, real cardBottomY)

    // 标题行（`headerText`）已删：用户 2026-09-29「可以把各部分的标题去掉，使用的都是
    // 专业培训的熟练人员」。
    // ‼️ 用 `QGCListView` 而不是裸 `ListView`（2026-11-06，用户报「Android 上任务列表空间
    //    不足时没有滚动条」）：裸 ListView 不会自己画滚动条，Basic 风格也不会自动附加，
    //    而本模块从未声明过 ScrollBar（见 `OpsShell.qml` 的 `_taskCardRightGap` 注释）。
    //    `QGCListView` 在内容溢出时挂一条竖向指示条（`QGCFlickableScrollIndicator`），
    //    宽 ≈ `defaultFontPixelWidth/2`，正好落在卡片右侧 `cardRightGap = 20` 的留白里；
    //    拖动时重新出现、停止 2s 后淡出（不是常驻条 —— 仓内其他列表同款）。
    //    PC 与 Android 同一份代码 ⇒ 两端都因此有了可见的滚动提示。
    QGCListView {
        id: taskList
        Layout.fillWidth: true
        Layout.fillHeight: true
        // 横向留白一律交给委托（cardMargin / cardRightGap）单点决定：这里原本另有
        // Layout.leftMargin/rightMargin = 8，与委托的 x 叠加后同一张卡在两个视图里会得到
        // 两种左空位（8+10 vs 10）——两个"决定者"。
        // （原先还有一行 `Layout.topMargin: headerText !== "" ? 4 : 0`，标题删掉后无对象。）
        clip: true
        model: panel.tasks
        // 左空位（委托宽度里已为它预留，见 delegate）
        leftMargin: panel.cardMargin
        // 卡片间距：不留缝时相邻两张卡各自 1px 的描边直接贴合，看上去是连成一片的
        // 一张卡（选中态那道亮蓝描边尤其明显）。
        spacing: panel.cardGap

        // 分段标题（`sectionBreak` / `sectionTitleFirst` / `sectionTitleSecond`）与那条补空段头的
        // `footer` **全部已删**：用户 2026-09-29「两行段头全删」。
        // ⚠️ 后果（用户明示接受）：第 1 节那几条为什么在顶上不再有文字解释，只剩卡片自带的
        //    `备降`/`回航` 徽标；选中航线的名字也不再出现在列表里。
        // ‼️ `middleSectionSplit` **仍然生效**（置顶是行为，不是文字）：`panel.tasks` 依旧由
        //    `middleSectionTasks` 拍平后给出，第 1 节照旧不受航线选中过滤（裁定 ⑥）。
        //    删掉的只是"把两节分开渲染"这件事，不是分节本身。

        delegate: Item {
            id: cardSlot
            // 本委托对应的数据项，**供外部按键查找委托用**（`cardBottomYForTask`）。
            // ‼️ 为什么不能省：`modelData` 是 `ListView` 注入的**上下文属性**，只在委托**内部**
            //    可读；外部（`contentItem.children[i].modelData`）读到的是 `undefined`，且不报错。
            //    交接弹框要按 `task_id` 找卡片，靠的就是这一行。
            // ‼️‼️ 这一行**必须留在最外层**：`cardBottomYForTask` 遍历的是
            //    `taskList.contentItem.children`，拿到的是**外层**对象。挪进内层的 `card` 里，
            //    那个函数会恒回 `null`——而它的失败形状是**静默**的（弹框照常出现、
            //    只是永远不贴卡片）。
            // ⚠️ 外层 `Item` 包装是 2026-09-29 分段标题引入的；段头删掉后它本可以还原成
            //    `Rectangle`，但**留着**：`cardBottomYForTask` 取的是外层 `height`，
            //    下面一行 `height: card.height` 已保证「外层底沿 = 卡片底沿」这个前提，
            //    还原反而要动整个委托的属性归属，属于无收益的改动。
            property var task: modelData

            // 参数优先后右栏可能极窄（合法最小 1%×0.5 可低于 30dp）⇒ 夹到 0，避免负宽。
            width: Math.max(0, taskList.width - panel.cardRightGap - panel.cardMargin)
            height: card.height

            Rectangle {
                id: card
                // 段头已删 ⇒ 卡片从外层顶端开始（原先这里是 `y: cardSlot._headerHeight`）。
                y: 0
                // 本卡的 PENDING 交接（无则 undefined）。原文在同一个 delegate 里调了 6 次
                // `_handoverFor(modelData)`，此处抽成一条绑定——纯函数、依赖不变，行为等价。
                readonly property var  _handover: OpsCommon.handoverFor(modelData, panel.handoverById)
                readonly property bool _timedOut: OpsCommon.isTimeout(_handover, panel.nowMs)
                // 这条交接与**本视图**有没有关系（单点：`OpsCommon.handoverNoticeVisible`）。
                // 倒计时徽标与其「超时红边框」都挂在它上面：`_handover` 是**事实**口径、不按角色
                // 过滤 ⇒ 不加这一条，起飞机场签出的倒计时会出现在降落站点（2026-11-24 用户实测）。
                readonly property bool _handoverRelevant:
                    OpsCommon.handoverNoticeVisible(modelData, panel.mySiteId, panel.handoverById,
                                                    _handover, panel.isRouteMonitor)
                // ── 报文侧实时量（2026-09-27 起，源＝加密心跳 EXT 重建的合成遥测）──
                // 本任务对应的**真实 Vehicle**（按 deviceID 在载具模型里认领；不在线即 null）。
                // ‼️ 下面三个属性存在的唯一理由：`OpsCommon.*` 是 `.pragma library` 的**纯函数**，
                //    函数体内读属性**不注册绑定依赖** ⇒ 必须在这里（QML 表达式）把值读出来再当
                //    实参传进去。若图省事写成 `OpsCommon.isCruising(_uav)` 让函数体自己去读
                //    `vtolInFwdFlight`，按钮会永远停在第一帧且**不报任何错**。
                // ‼️ `vs.count` 那一读是**依赖注册**、不是短路优化：`vehicles` 是 `CONSTANT` 属性，
                //    而 `.pragma library` 的函数体内读 `count` **不算进本绑定的依赖** ⇒ 不写这一读，
                //    载具上线/掉线都不会让本卡重估，按钮永远停在第一帧（同 `OpsShell.qml` 两处 marker）。
                readonly property var  _uav: {
                    var vs = panel.vehicles
                    if (!vs || vs.count === 0) return null
                    return OpsCommon.matchDeviceToVehicle(modelData, vs)
                }
                readonly property bool _vtolFwd:  OpsCommon.isCruising(_uav ? _uav.vtolInFwdFlight : undefined)
                readonly property bool _onGround: OpsCommon.isLandedOnGround(_uav ? _uav.flying : undefined)
                // LANDING 卡的两颗收尾按钮一次算好：停泊/终止必须同源，避免两处各传一份
                // 参数（实参顺序写反时只有一处会错，另一颗照旧 ⇒ 两颗同时出现/同时消失）。
                readonly property var _landingButtons: OpsCommon.landingCardButtonVisibility(
                    modelData, panel.mySiteId, panel.handoverById,
                    _onGround, OpsCommon.hasLiveTelemetry(_uav))
                // ── 加密上行灯点（规范 §3.1.1 节末「界面灯」，2026-11-24）──
                // 本卡那架飞机的上行档；**只有一个灯点、没有文字**。多机**列表**里这是唯一
                // 能一眼看到"每架各自什么档"的地方（状态栏那盏带字的灯只照选中任务；
                // 地图上另有机号标签里的灯点。三处同读 `OpsCommon.uplinkLightKey/Color/DotStyle/DotColor`）。
                // ‼️ `panel.nowMs` 那一读是**依赖注册**、不是短路：`uplinkLight()` 是
                //    `Q_INVOKABLE` 纯调用，QML 不会为它建依赖，而档位**只随时间衰减**
                //    （下行一停，2 s / 5 s / 10 s 三档自己往下掉）⇒ 少了这一读，灯点会
                //    永远停在第一次算出的颜色上，且不报任何错（同 `_uav` 上 `vs.count` 的坑）。
                readonly property int _uplinkDeviceID: _uav ? _uav.deviceID() : 0
                readonly property var _uplinkLight: {
                    var tick = panel.nowMs
                    if (_uplinkDeviceID <= 0 || typeof cryptoController === "undefined") return null
                    return cryptoController.uplinkLight(_uplinkDeviceID)
                }
                readonly property string _uplinkKey: OpsCommon.uplinkLightKey(_uplinkLight)
                // 本卡是否处在**已宣告迫降**的状态（结构性判断，**不含**"飞机此刻在哪"）：
                //   ① 【移交降落指挥】/【应急情况处理】**隐藏**的判据（`_monitorHandoverVisible`
                //      里取反）—— 迫降是不可撤销的终态，移交与其它应急处置都已是回头路
                //      （后端本就 409/403，界面不该继续给入口；2026-11-08 用户裁定）；
                //   ② 【重新迫降】**出现**的前提（再叠 `_emergencyLanded` 才决定显不显示）。
                // ‼️ ① 与 ② **必须分成两个属性**：若把"已落地"直接并进本属性，落地瞬间它翻假
                //    ⇒ ① 的 `!_emergencyDeclared` 跟着翻真 ⇒【移交】/【应急】重新冒出来，
                //    而用户 2026-11-08 明确要求迫降后这两颗不许再出现。
                // ‼️ 只给监控员视图：站点视图没有「应急情况处理」菜单，也就没有宣告迫降的入口；
                //    在那儿显示「重新迫降」等于给一个没有前因的按钮。
                // ⚠️ `modelData.disposition` 由后端 `RouteTasks` 以 `COALESCE(...,'NONE')` 下发，
                //    缺字段时是 `undefined` ⇒ 与 `"EMERGENCY_LANDING"` 不等 ⇒ 按钮不出现（fail-closed）。
                readonly property bool _emergencyDeclared:
                    !panel.showSiteActions && panel.isRouteMonitor
                    && modelData.status === "IN_FLIGHT"
                    && modelData.disposition === "EMERGENCY_LANDING"
                // 迫降已落地 = 宣告过 ∧ 本进程见过它空中 ∧ 现在 `!flying` ∧ 已上锁。
                //
                // ‼️ **两个合取项都不能删**（与 `OpsView._landFlowTick` 那条判据同源）：
                //    只看 `armed` —— 飞行中 armed 短暂为假会被误判成落地；
                //    只看 `flying` —— PX4 按 `COM_DISARM_LAND`（默认 2 秒）才自动上锁，
                //                    那两秒里 `flying` 已是 false ⇒ 提前判成功。
                //    `flying === false` 在 PX4 路径上等价于 `landed_state == ON_GROUND`：
                //    加密心跳 EXT 的 `landed` bit0 被合成为 `EXTENDED_SYS_STATE`
                //    （`CryptoHeartbeatExt::buildHeartbeatExtTelemetry`）⇒ `Vehicle::_setFlying(false)`。
                // ‼️ 前置 `panel._everAirborne` 的理由见该属性注释（遥测首帧之前两值都是初值 false）。
                // ⚠️ 用户 2026-11-08 裁定：落地后被现场拉起**不存在** ⇒ 不做"重新出现"的反向判据。
                readonly property bool _emergencyLanded:
                    _emergencyDeclared
                    && _uav !== null
                    && panel._everAirborne[modelData.device_id] === true
                    && !_uav.flying && !_uav.armed
                // 【重新迫降】的显示判据：宣告过、且**还没落地**（用户 2026-11-08：迫降成功后
                // 再补发一条 LAND 是回头路）。
                // ⚠️ 卡片本身仍**留在列表里**：后端 `routeScopeFromWhere` 的 (b) 支按「该任务还有
                //    未闭环事件」保留它，直到善后人工关单把事件置 `RESOLVED`。本文件不参与那个判据。
                readonly property bool _emergencyRelandVisible:
                    _emergencyDeclared && !_emergencyLanded
                // 把"见过它空中"记进面板（委托重建不丢）。三个钩子缺一不可：
                //   `flyingChanged` —— 飞行过程中变真；
                //   `_uavChanged`   —— 载具上线时可能**已经**在空中（首帧就是 true）；
                //   `Component.onCompleted` —— 列表重建后新建的卡片。
                // 按 deviceID 记、重复调用无害。
                Connections {
                    target: card._uav
                    function onFlyingChanged() {
                        if (card._uav && card._uav.flying) panel.noteAirborne(card._uav.deviceID())
                    }
                }
                on_UavChanged: {
                    if (_uav && _uav.flying) panel.noteAirborne(_uav.deviceID())
                }
                Component.onCompleted: {
                    if (_uav && _uav.flying) panel.noteAirborne(_uav.deviceID())
                }
                // 中段飞行卡片：本站责任尚未交出去的**在飞**航班。判据复用 `isOutbound`（出站/进站的
                // 同一份），再叠 `IN_FLIGHT`——起飞前那些状态用的是另一组按钮（起飞 / 申请切出）。
                // ‼️ 写成独立属性而不是在三处按钮里各写一遍：按钮组与提示条必须**同源**，
                //    否则会出现"提示条说签出被驳回、按钮却还是起飞那一套"这种自相矛盾的卡片。
                readonly property bool _inFlightOutbound:
                    panel.showSiteActions && modelData.status === "IN_FLIGHT"
                    && OpsCommon.isOutbound(modelData, panel.mySiteId, panel.handoverById)
                // ── 站点视图：本卡属于哪一段（配色用）──
                // ‼️ 段号由 `OpsCommon.siteSection` 单点定义，与列表**排序**同源：列表用同一个
                //    函数落桶 ⇒ "卡片排在进站那一段、却涂着出站的颜色"在结构上不可能出现。
                //    这里另写一份判据的话（比如直接判 `isInbound`），同站起降的卡片就会
                //    落在出站段却涂成青绿——**不报任何错**，只是看起来像列表错位。
                // ⚠️ 叠 `panel.showSiteActions`：分段是站点视图的概念，监控员视图
                //    （`RomView`，走 `middleSectionTasks`）没有段号 ⇒ 一律按 -1 处理。
                readonly property int _section:
                    panel.showSiteActions
                    ? OpsCommon.siteSection(modelData, panel.outbound, panel.inbound,
                                            panel.mySiteId, panel.handoverById)
                    : -1
                // 本卡用**进站配色**（青绿底 / 青绿边框，用户 2026-10-02 裁定⑥：
                // 「出站任务，与入站任务使用不同颜色的边框和背景显示」）。
                readonly property bool _inboundCard:
                    OpsCommon.sectionIsInbound(_section, modelData, panel.mySiteId, panel.handoverById)
                // ── 站点视图：进站卡片的**动作闸**（上限）──
                // ‼️ 用户 2026-10-02 裁定③「到站任务卡片……除了选中外，不能对其做任何操作」，
                //    以及第二轮裁定「需要『航线监控员』执行签出后，隐藏的按钮才被点亮」。
                //    ⚠️ "点亮"**分两格**（2026-10-02 晚用户就"点亮时刻"裁定完毕，见 `inboundActionable` 头注）：
                //       ① 监控员发起 LANDING 移交（PENDING）⇒ 亮的是【签入】（判据 `_awaitingMe`，**不**走本属性）；
                //       ② 本站【签入】完成（`landing_accepted` 置真）⇒ 亮的是本属性门控的那两个动作按钮。
                //       ② 不能再提前：后端 `AssignSlot`/`Land` 都硬要求 ACCEPTED 的 LANDING 交接。
                // ⚠️ 为假 **不表示**卡片上一定没有按钮——按钮各自还叠了 `status`/`_awaitingMe` 等。
                //    本属性是**上限**：为假时进站动作一个都不该亮。它是这么用的：
                //    两个进站动作按钮的 `visible` 都带 `&& card._inboundActionable`。
                readonly property bool _inboundActionable:
                    panel.showSiteActions
                    && OpsCommon.inboundActionable(modelData, panel.mySiteId, panel.handoverById)

                // 签出提示条文案（驳回理由 / 超时说明；其余状态空串 ⇒ 不占位）。单点在 `checkoutNotice`。
                readonly property string _checkoutNotice: OpsCommon.checkoutNotice(modelData)
                // 这条 PENDING 交接是不是**等我动手**（我是签入方）⇒ 警示条加底色/描边。
                // 判据单点在 `OpsCommon.awaitingMyCheckin`（**待办**口径：`handoverById`，
                // 按角色过滤、提出方不在名单里），与置顶用的是**同一条**——两处若各判各的，
                // 就会出现"卡片长着警示条却没被置顶"这种自相矛盾的画面。
                // ⚠️ 不用 `card._handover`（那是**事实**口径，见 `handoverFor` 上方注释）：
                //    它不按角色过滤，站点视图里**同站点的另一个账号**会被误标成"待我确认"。
                readonly property bool _awaitingMe:
                    OpsCommon.awaitingMyCheckin(modelData, panel.handoverById)
                // 待我签入的**那一条**交接（**待办**口径，与 `_awaitingMe` 同源）。
                // ‼️ 签入按钮提交的对象必须与它的 `visible` 判据同源，**不能**用 `card._handover`：
                //    后者走**事实**口径（优先任务自带的 `task.handover`），两者正常情况下是同一条
                //    记录，但一旦不是（事实口径还留着上一条已终结的交接），POST 出去的就是**另一个
                //    id**——而 accept 的并发互斥是 `WHERE id=? AND status='PENDING'`，命中 0 行回
                //    404，`_acceptHandover` 又把 404 当成"已被他端处理"**静默吞掉**（那是幂等收口
                //    的正常代价）⇒ 界面表现为"点了签入，什么都没发生、也没报错"。
                readonly property var _myCheckin:
                    panel.handoverById ? panel.handoverById[modelData.task_id] : undefined
                // LANDING 交接作废告知（超时）。`isReceiver` 由**视图**决定：LANDING 的接收方恒为
                // 降落机场，而站点视图就是给 SITE_ATC 的 ⇒ `showSiteActions` 即"我是接收方"。
                readonly property string _landingNotice:
                    OpsCommon.landingNotice(modelData, panel.showSiteActions)
                // 监控员侧的「尚未接管」提示条（`signedIn` / `checkinNotice` 一族，2026-09-24）。
                // ‼️ 这是**缺口③的前端半边**：改前「移交降落指挥」只判 `status === "IN_FLIGHT"`，
                //    于是飞机还没交到监控员手上时按钮就已可点，而站点侧此刻看到的仍是"责任在
                //    监控员手上"——责任链中间断了一格。补上 `signedIn` 门控之后，未签入的卡片上
                //    **一个可点按钮都没有**（「撤回交接」也不可见：那条交接是起飞机场提的，不是我），
                //    所以必须同时有这条提示，否则就是"警示条喊着待办、却无处下手"的反面——
                //    "什么都没有、也不说为什么"。两个缺口是同一件事的两半，要一起补。
                // ‼️ 第一个参数传 `panel.isRouteMonitor`，**不是** `!panel.showSiteActions`。
                //    两个属性在**当前接线**下取值恰好相反（`OpsView` 里硬编码
                //    `isRouteMonitor: false`、`RomView` 里硬编码 `showSiteActions: false`），
                //    但语义不同：`showSiteActions` 还叠了 `_isSiteATC`（`OpsView` 的那个属性）
                //    ——"不是站点按钮组"并不等于"我是监控员"。用语义正确的那个，将来站点视图
                //    真接上双身份时才不会把"我是谁"和"这张卡给我哪套按钮"混成一个判据。
                readonly property string _checkinNotice:
                    OpsCommon.checkinNotice(modelData, panel.isRouteMonitor, panel.handoverById)

                // 「移交降落指挥」与「应急情况处理」的**共用出现条件**（用户 2026-11-06 裁定：
                //   「应急情况处理」与「移交降落指挥」完全相同）。
                // ‼️ 单点定义：两颗按钮都只引用本属性。各写一份合取式的后果不是报错，而是两张
                //    判据慢慢漂移——卡片上会出现"移交按钮没了、应急按钮还在"（或反之）的错位。
                // 判据的**语义与由来**原样保留在下面「移交降落指挥」按钮旁的注释里，逐字未改，
                // 只是判据本身搬到了这里。
                // ‼️ 已宣告迫降（`_emergencyDeclared`）时两颗都隐藏：迫降不可撤销，之后既没有
                //    「移交降落指挥」可言，其余应急处置（继续任务/回航/备降）也都已是回头路
                //    —— 后端对它们本就 409/403，界面继续给按钮只会让操作员点出一个错误弹框
                //    （2026-11-08 用户裁定：「执行迫降就没有回头路了」）。
                readonly property bool _monitorHandoverVisible:
                    !panel.showSiteActions && panel.isRouteMonitor
                    && modelData.status === "IN_FLIGHT"
                    && OpsCommon.signedIn(modelData)
                    && !OpsCommon.pendingPhase(modelData, "LANDING", panel.handoverById)
                    && OpsCommon.landingState(modelData) !== "ACCEPTED"
                    && !_emergencyDeclared

                // 宽度由外层 `cardSlot` 单点决定（`taskList.width - cardRightGap - cardMargin`），
                // 这里跟着走——两处各算一遍的话，分段与非分段视图会得到两种右空位。
                width: parent.width
                height: taskBody.height + 12
                radius: 4
                // ‼️ 进站卡青绿底/青绿边框、出站保持原色（用户 2026-10-02 裁定⑥）。判据单点在
                //    `card._inboundCard`——它取的是与**列表排序同源**的那个段号 ⇒ 颜色与位置
                //    不可能各说各话。色值本身也只定义一次：`panel.inboundCard*Color`。
                color: _inboundCard ? panel.inboundCardColor : "#16233c"
                border.width: 1
                // 边框优先级：**超时红 > 选中蓝 > 段色**。选中色两段共用——"选中"是跨段同一种
                // 状态，给它两套色会让用户以为选中了两种不同的东西。
                // 「段色」= 进站青绿，否则 `panel.cardBorderColor`（两个视图都传浅蓝，见该属性）。
                // ⚠️ 浅蓝落在**最后一档**，是有意的：它是"没有别的状态可报"时的底色，一旦提到
                //    前面两档之前，超时卡和选中卡就再也显示不出自己的状态了。
                // ‼️ 超时红只给**当事人**（`_handoverRelevant`）：否则降落站点会看到一张
                //    因为"别人那条 ROUTE 交接超时"而变红的卡片，却没有任何可做的事。
                border.color: (_timedOut && _handoverRelevant) ? "#ff3b3b"
                              : (panel.selectedTaskId === modelData.task_id ? "#2f6bd8"
                                 : (_inboundCard ? panel.inboundCardBorderColor : panel.cardBorderColor))

                // 点整项选中任务（视图侧收到 taskSelected 后自行决定是否同步点亮机位）
                MouseArea {
                    anchors.fill: parent
                    // ‼️ 命中区上下各外扩 `cardGap/2`，把 `ListView.spacing` 的缝**盖满**：
                    //    相邻两张卡各分一半（上半→上面那张，下半→下面那张），**无缝、不重叠**。
                    //    动机：`Flickable` 在内容溢出时会抢走按下，落在缝上的点击**谁都收不到**；
                    //    而溢出时视口已被卡片铺满，那几 px 的缝是右栏**唯一**的落点（2026-09-23 实测）。
                    // ✅ 修法已探针验证（`qmltestrunner` + offscreen，含阴性对照）：
                    //    · 未扩时缝中点命中 **0** 次（死区），扩后恰好命中 **1** 张卡；
                    //    · 缝上半→上一张、下半→下一张，归属正确；
                    //    · **拖动零退化**——四格位移（卡片中心/缝 × 未扩/扩后）全等，
                    //      因为 `Flickable` 是在 **move** 阶段偷走事件，与 MouseArea 无关。
                    // ⚠️ 视觉零变化：MouseArea 不渲染，改动只落在事件几何上。
                    anchors.topMargin:    -panel.cardGap / 2
                    anchors.bottomMargin: -panel.cardGap / 2
                    onClicked: panel.taskSelected(modelData)
                }

                Column {
                    id: taskBody
                    anchors { left: parent.left; right: parent.right; top: parent.top }
                    anchors.margins: 8
                    spacing: 5
                    Row {
                        width: parent.width
                        spacing: 6
                        // 异常航班 ⇒ 置顶徽标。中段表头写着「航班列表 · 异常/待签入置顶」，**被置顶的
                        // 那一行必须自己说明它为什么在顶上**——否则表头在承诺一件界面没做的事。
                        // ‼️ 判据与置顶判据**同源**：`OpsCommon.middleSectionTasks` 用 `isAbnormal`
                        //    挑出第 1 节的异常那些，这里用同一族的 `abnormalKind` 决定写什么 ⇒ 不可能漂移。
                        // ⚠️ 第 1 节的**另一类**（待我签入，2026-09-24 裁定 丙-2 加入）不走这里，
                        //    它自带那条带底色/描边的警示条（`_awaitingMe`）⇒ 顶上的每一行都有交代。
                        // ‼️ 文案与底色都走 §5.3 的**单点定义**（`abnormalLabel` / `abnormalColor`）
                        //    ——这样同一条航班在中段列表里的徽标与地图上它那架飞机的 marker
                        //    恒等色（`markerColor` 的第一步用的就是同一对函数）。
                        // ⚠️ `visible` 判的是 **label 非空**，不是 `isAbnormal`：kind 未知时
                        //    （`abnormalKind` 对未知 type 返回空串）画出来会是一个**没有字的空方框**。
                        //    按 `abnormalColor` 头部的硬约束，未知值**不得兜底成红**（红是迫降语义，
                        //    兜红会让普通告警看着像坠机）；此处连底色一起不画，最干净。
                        // ⚠️ `anchors.verticalCenter` 要写：`Row` **不设子项 y**，不写就顶端对齐
                        //    （见 `qml-row-does-not-set-child-y`）。同 Row 的状态点也是居中的，
                        //    徽标跟着它对齐才不显得掉下去；两侧那几个 `Text` 没写是既有状态，别顺手统一。
                        Rectangle {
                            visible: OpsCommon.abnormalLabel(OpsCommon.abnormalKind(modelData)) !== ""
                            anchors.verticalCenter: parent.verticalCenter
                            width: badgeText.implicitWidth + 6
                            height: badgeText.implicitHeight + 2
                            radius: 2
                            color: OpsCommon.abnormalColor(OpsCommon.abnormalKind(modelData))
                            Text {
                                id: badgeText
                                anchors.centerIn: parent
                                // 底色是三色**实心**，字取卡片底色（深）才够对比：
                                // 回航黄 #ffd54f 上写白字会明显发灰，写深色才清楚。
                                color: "#16233c"
                                font.pixelSize: Math.round(10 * ScreenTools.uiTextScaleFactor); font.bold: true
                                text: OpsCommon.abnormalLabel(OpsCommon.abnormalKind(modelData))
                            }
                        }
                        Rectangle {
                            width: 8; height: 8; radius: 4
                            anchors.verticalCenter: parent.verticalCenter
                            color: OpsCommon.statusColor(modelData, panel.nowMs, panel.handoverById, card._onGround)
                        }
                        Text {
                            color: OpsCommon.statusColor(modelData, panel.nowMs, panel.handoverById, card._onGround)
                            font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor); font.bold: true
                            text: OpsCommon.displayStatus(modelData, panel.handoverById, card._vtolFwd, card._onGround)
                        }
                        Text {
                            // 「性质」= 本站相对这条航线的角色（出站/进站）。监控员没有 `site_id`
                            // ⇒ `taskNature` 恒回「—」⇒ 这一栏对监控员永远是空话（见
                            // `showTaskNature` 上方注释）。裁定：**按视图隐藏**。
                            // ⚠️ 用 `visible` 而不是把宽度置 0：`Row` 里隐藏的子项**整个不参与
                            //    布局**（不留空档），宽度置 0 仍会占着 `spacing` 那几像素。
                            visible: panel.showTaskNature
                            color: "#8fa1bd"; font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                            text: qsTr("性质：") + OpsCommon.taskNature(modelData, panel.mySiteId)
                        }
                        // 加密**上行灯点**（规范 §3.1.1 节末「界面灯」）：只有灯，**没有文字**
                        // （带文字的那盏在底部状态栏，且只照选中任务）。
                        // 画法规则单点在 `OpsCommon.uplinkDotStyle/DotColor`（三处同读）：
                        //   · **颜色跟呈现档走**（四档链路色 + 握手蓝），本端有无发送权不影响颜色；
                        //     唯一绕回 `light.tier` 的是 `noPermission`（该档没有自己的色）；
                        //   · **实心 / 空心环 = 有无该机指令权**，空心 = 只能看、发不出去；
                        //   · `off`（未加密/无该机）与本端**有**权限时的 `gray`（从未建链）不画
                        //     ——那两档没有「链路健康」可言，规范 §3.1.1 明确它们不是故障。
                        //     （无权限时 `gray` 会画成灰空心环，那是另一回事：无权限仍要可见。）
                        // ‼️ 2026-11-24 改：原先 `noPermission` 一律不画，理由是"监控员视图每张卡
                        //    都会是灰点"。那个理由只在"颜色也取 `uplinkLightKey`"时成立（兜底灰），
                        //    而监控员**签入前**本就是常态无权限 ⇒ 整张列表一个点都没有，用户报为缺陷。
                        //    现在颜色改取 `tier`，无权限也可以正常显示链路档，于是不再隐藏。
                        // ⚠️ 与状态栏那盏灯、地图标签点**同档同色**，只是这里不写字；悬停有完整说明。
                        Rectangle {
                            readonly property string _dotStyle: OpsCommon.uplinkDotStyle(card._uplinkKey)
                            visible: _dotStyle !== "none"
                            width: 8; height: 8; radius: 4
                            anchors.verticalCenter: parent.verticalCenter
                            color: _dotStyle === "hollow" ? "transparent"
                                                          : OpsCommon.uplinkDotColor(card._uplinkLight)
                            // 深色描边：本行另有任务状态点（同为 8×8 圆点），不描边会被读成
                            // 「同一颗点画了两遍」。空心档下描边就是环本身（2px，环色=链路档）。
                            border.width: _dotStyle === "hollow" ? 2 : 1
                            border.color: _dotStyle === "hollow" ? OpsCommon.uplinkDotColor(card._uplinkLight)
                                                                 : "#16233c"

                            HoverHandler { id: uplinkHover }
                            ToolTip.visible: uplinkHover.hovered
                            ToolTip.delay: 300
                            ToolTip.text: OpsCommon.uplinkDotHint(card._uplinkLight)
                        }
                    }
                    Text {
                        width: parent.width
                        color: "#e6edf7"; font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                        elide: Text.ElideMiddle
                        text: modelData.route_name ? qsTr("航线：") + modelData.route_name : qsTr("航线：—")
                    }
                    // ‼️ `Flow` 而不是 `Row`：参数优先后右栏可能窄到 120dp，这一行的三段信息
                    //    在 `Row` 里既不换行也不省略，会横向溢出、被 ListView 在面板右缘硬切掉。
                    //    换成 `Flow` 折行，单个 `Text` 再夹到行宽并省略（否则一段长文字仍会溢出）。
                    Flow {
                        width: parent.width
                        spacing: 8
                        // 未指派无人机的任务**整行不可见**（2026-09-17 用户裁定），过滤落在服务端：
                        // `handlers/ops.go` Overview 的**共享 WHERE** 里有 `COALESCE(t.uav_id,0) <> 0`，
                        // 所以本视图正常**只会拿到已派机的任务**，下面 `uav_id` 为假的那一支走不到。
                        // 保留另一支是**断路器**，不是"这类任务会显示"：万一后端过滤被改回去/绕过，
                        // 界面会明说「未指派无人机」，而不是回落显示 task_no 把任务号伪装成航班号
                        //——那正是本视图改前的老行为，也正是用户报障时看到的那一条。
                        // ‼️ 判据用 uav_id（后端 `COALESCE(t.uav_id,0)`，0=未指派），**不用 uav_no 空串**
                        //——与起飞门控、机位反查同解，全视图对「有没有派机」只有一份判据。
                        Text {
                            width: Math.min(implicitWidth, parent.width)
                            elide: Text.ElideRight
                            color: modelData.uav_id ? "#9fb3d4" : "#ffc107"
                            font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                            text: modelData.uav_id
                                  ? qsTr("航班：") + (modelData.uav_no ? modelData.uav_no : "—")
                                  : qsTr("航班：未指派无人机（%1）").arg(modelData.task_no ? modelData.task_no : "—")
                        }
                        Text {
                            width: Math.min(implicitWidth, parent.width)
                            elide: Text.ElideRight
                            color: "#9fb3d4"; font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                            text: qsTr("起飞：") + OpsCommon.formatPlanTakeoff(modelData)
                        }
                        Text {
                            width: Math.min(implicitWidth, parent.width)
                            elide: Text.ElideRight
                            color: "#9fb3d4"; font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                            text: qsTr("航线性质：") + OpsCommon.routeNature(modelData)
                        }
                    }
                    // 交接状态徽标：`待〈目标相位〉确认：〈剩余秒数〉s`（例「待降落指挥确认：300s」）。
                    // ‼️ 2026-10-08 用户裁定：**删掉中间那段「谁提出的」**。改前是
                    //    `待〈相位〉确认 · 〈我提出｜对方姓名〉 · 〈N〉s`；现在航线侧与站点侧**同文**
                    //    （本行是两侧共用的同一处表达式，中间段一删，两边就都只剩相位与秒数）。
                    //    被删掉的原文留档（别以为是手滑）：
                    //      `OpsCommon.isMine(card._handover, AuthController.userId) ? qsTr("我提出")
                    //       : (card._handover.proposed_by_name ? card._handover.proposed_by_name : "")`
                    //    它自己的来历也一并留档：原代码读的是 `modelData.proposed_by_name`，而
                    //    **任务项上压根没有这个字段**（`opsOverviewItem`/`opsRouteTaskItem` 都没有，
                    //    它只在交接对象里）⇒ 恒为 `undefined`，非本人提出时那段渲染成空串
                    //    （「待接管确认 ·  · 28s」，**两个角色都一样**，且不报错）；后改为读
                    //    交接对象上的字段才对，本次连同这段文案一起删除。
                    //    ⚠️ `OpsCommon.isMine` 本身**没有作废**，仍在用：本文件 `:797` 的【撤回】
                    //    可见性、`OpsShell.qml` 交接弹框的「撤回 / 确认接管」。
                    // ‼️ 2026-09-24（裁定 丙）：**等我动手**那一侧加底色与描边。改前两个角色看到的是
                    //    同一行 11px 无底色小字，而「待我确认」是需要立刻行动的状态、混在航班列表里
                    //    极易漏掉（超时扫描器 10 秒一轮，人还没看见就已经作废了）；提出方那侧只是在
                    //    等，保持原样式——给两边都加底色反而把"该动手的那个人"淹掉。
                    // ⚠️ 只加底色/描边/内边距，**不动字号**：任务卡宽度是按最宽的一行定过尺的
                    //    （见 `qgc-task-card-row-metrics`），字号一变那一行就会溢出。
                    // ⚠️ 高度链必须是 `宽度(外部给定) → Text.contentHeight → Rectangle.height`：
                    //    若反过来让 Text 去 anchor 父矩形（fill/verticalCenter），宽依赖高、高依赖宽，
                    //    QML 会报 "Binding loop detected" 并让这一块渲染成 0 高。
                    Rectangle {
                        width: parent.width
                        height: noticeText.contentHeight + (card._awaitingMe ? 8 : 0)
                        // ‼️ 可见性走 `_handoverRelevant`，不是 `card._handover`：后者是事实口径，
                        //    会在降落站点上也画出「待航线监控确认：Ns」——那条交接与它无关。
                        visible: card._handoverRelevant
                        color: card._awaitingMe
                               ? (card._timedOut ? "#4a1414" : "#463a0e")
                               : "transparent"
                        border.width: card._awaitingMe ? 1 : 0
                        border.color: card._timedOut ? "#ff3b3b" : "#ffc107"
                        radius: 3
                        Text {
                            id: noticeText
                            x: card._awaitingMe ? 6 : 0
                            y: card._awaitingMe ? 4 : 0
                            width: parent.width - (card._awaitingMe ? 12 : 0)
                            color: card._timedOut ? "#ff3b3b" : "#ffc107"
                            font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                            wrapMode: Text.Wrap
                            // ‼️ 全角冒号「：」，不是 ` · `；秒数由 `OpsCommon.remainingSec` 带 `s` 后缀
                            //    （超时后它回「超时」，整行读作「待降落指挥确认：超时」）。
                            text: card._handover ? (qsTr("待") + OpsCommon.phaseToLabel(card._handover.phase_to) +
                                  qsTr("确认：") + OpsCommon.remainingSec(card._handover, panel.nowMs)) : ""
                        }
                    }
                    // 签出提示条（驳回理由 / 超时说明）
                    // ‼️ 用户 2026-09-21：「如果航线监控员拒绝签入，那么在站点操作员一侧**必须有明确的
                    //    提示功能**，且可以再次签出」——只把按钮变回【签出】是不够的：那与"从未签出过"
                    //    长得一模一样，操作员无从知道刚才那次被驳回了、更不能知道为什么。
                    // ⚠️ 文案整条由 `OpsCommon.checkoutNotice` 产出（含 `visible` 所依据的空串约定），
                    //    本处**不写任何枚举**——界面不得出现裸枚举，状态→中文只有一个映射点。
                    Text {
                        width: parent.width
                        visible: card._checkoutNotice !== ""
                        color: "#ff3b3b"
                        font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                        wrapMode: Text.Wrap
                        text: card._checkoutNotice
                    }
                    // 降落指挥交接**作废**提示条（超时）。
                    // ‼️ 用户 2026-09-24 裁定「双方都告知」：监控员与降落机场 ATC 各有一句，
                    //    差别只在"谁该动手"——监控员是提出方（收到的是「请重新发起」），
                    //    降落机场是接收方（收到的是「待其重新发起」）。哪一句由 `landingNotice`
                    //    的第二个参数决定，本处传 `panel.showSiteActions`。
                    // ⚠️ 为什么必须有这条：这条交接一旦被 `scanTimeout` 置 TIMEOUT 就**立刻从接口
                    //    里消失**（改前两个下发接口都只出 PENDING），于是"刚超时作废"与"从未发起"
                    //    在界面上**完全不可区分**——监控员手上只剩一个【移交降落指挥】按钮，
                    //    无从知道刚才那次已经作废。后端为此专门下发了 `landing_state` /
                    //    `landing_changed_at`（见 `ops.go` 的 `lastLandingHandover`）。
                    // ⚠️ 同样不写任何枚举：状态→中文的唯一映射点在 `OpsCommon.landingNotice`。
                    Text {
                        width: parent.width
                        visible: card._landingNotice !== ""
                        color: "#ff3b3b"
                        font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                        wrapMode: Text.Wrap
                        text: card._landingNotice
                    }
                    // 监控员：「起飞机场尚未签出」提示条（未签入 ⇒ 本卡片无可执行动作）。
                    // ‼️ 颜色取黄（与「待我确认」警示条同族），**不是红**：飞机在航、责任还在起飞机场
                    //    是**正常中间态**，不是异常；红在本视图是迫降/超时那一族的语义，用红了会让
                    //    每一架刚起飞的航班看起来都像出了事。
                    // ⚠️ 四条判据（含"已有 PENDING 等我签入时让位"这条最容易漏的）全部在
                    //    `OpsCommon.checkinNotice` 里，本处只按空串约定决定显隐，不写任何判据——
                    //    理由同下面两条提示条：判据写成 inline 的话 QML 测试基础设施**测不到**它。
                    Text {
                        width: parent.width
                        visible: card._checkinNotice !== ""
                        color: "#ffc107"
                        font.pixelSize: Math.round(11 * ScreenTools.uiTextScaleFactor)
                        wrapMode: Text.Wrap
                        text: card._checkinNotice
                    }
                    // 操作按钮行
                    // ‼️ **`Flow` 而不是 `Row`**（2026-10-08 用户报「按钮超出了卡片的宽度」）：
                    //    `Row` **既不换行也不裁剪** —— 子项总宽超过 `width` 时直接**溢出到卡片右缘
                    //    之外**，第 4 颗起就被画在卡片外（用户截图里"MC方式降落"后面那颗）。
                    //    当时最坏情况是到站卡同时亮 **4 颗**：降落 / 切换多旋翼降落 /
                    //    直接降落 / 指定机位。
                    //    ⇒ 2026-10-08 第三轮之后**同一场景只剩 2 颗**（降落 / 切换多旋翼降落）：
                    //    【指定机位】的 `visible` 收窄到不含 `IN_FLIGHT` ⇒ 在本场景**不可见**
                    //    （‼️ 是**收窄**不是删除 —— 见下面 `LANDING` 那一态它照旧在场），
                    //    而【直接降落】的判据是 `LANDING`、与这两颗的 `IN_FLIGHT` 不同场。
                    //    ⚠️ **仍不要把 `Flow` 改回 `Row`**：按钮数变少不等于溢出问题消失 ——
                    //    `LANDING` 那一态（直接降落 / 指定机位 / 停泊）与出站各态同样是多颗并存。
                    //    `Flow` 放不下就折行；卡片高度是 `taskBody.height + 12`（自适应）⇒ 折行后
                    //    卡片**自动长高**，不裁不溢。
                    //    ‼️ 2026-11-05 起右栏**严格按 Layout 参数取宽**，手机上可能远窄于 340dp
                    //    ⇒ 每颗按钮的 `width` 都夹到本行可用宽（`actionFlow.maxButtonWidth`），
                    //    宽栏时保持原宽度，窄栏时折行而不横向溢出。下文所有「一排 / 340」
                    //    数字是 2026-10-10 第九轮的**历史口径**（当时第三颗取 Basic 隐式 100），
                    //    2026-11-05 第四轮改了宽度公式，见下面 `implicitWidth`。
                    //    ‼️ 现行宽度：非 88 的按钮 = (内容宽 + round(24×因子)) × 1.5，
                    //    88 的两颗 = 88×因子。`LANDING` 三颗（【直接降落】88 + 【指定机位】88 +
                    //    【停泊（待落地）】约 162，加 2×6 间距 = 350）在右栏默认 20%
                    //    （1920 宽屏 ⇒ Flow 可用宽 338）下带余量放不下。
                    //    ⇒ 2026-11-05 用户裁定：**按行自适应** —— 先按本行所有可见按钮的
                    //    带余量总宽试，放得下才用 ×1.5，放不下整行退回内容宽（350 → 296，
                    //    一排仍放得下；再窄才由 Flow 折行）。88 的两颗不参与这个余量。
                    //    ⚠️ 具体宽度取决于文字与缩放因子，**不要按固定像素推算**。
                    //    总宽超过行宽时 `Flow` 自动折行、卡片高度自适应，不会横向溢出 ——
                    //    这就是仍然用 `Flow` 而不是 `Row` 的理由：任何"按最坏情况预留宽度"
                    //    的算法都会在别的状态下留出一段空白。
                    Flow {
                        id: actionFlow
                        // 右栏严格按参数取宽后，小屏上面板可能远窄于 340dp。按钮宽度一律夹到
                        // 本行可用宽：宽栏时仍取原值（88×因子 / 内容宽），窄栏时由 Flow 折行，
                        // 不横向溢出（卡片高度自适应）。
                        // ‼️ 尺寸**不能沿用 Basic style 的默认区域**：它的 background 把
                        //    `implicitWidth/implicitHeight` 钉在 **100×40**（Button 的 implicit*
                        //    取 background 与内容项的较大者）。那是一个带大内距的桌面按钮框，
                        //    套在 12px 小字上就是「框大字小」—— 2026-11-05 之前把高度写成
                        //    `max(24, implicitHeight)` 实际得到的仍是 40（24 被 40 盖住）。
                        //    现改为**内容 + 小内距**：高 = 内容高 + round(8×因子)；
                        //    宽 = (内容宽 + round(24×因子)) × 1.5 —— 最后这个 1.5 是
                        //    用户 2026-11-05 定的宽度余量（高度不改；行宽不够时整行退回
                        //    无余量宽，见下面 `useExtraWidth`）。100% 时 2 字按钮
                        //    72×25（退回时 48×25；高度回到旧的显式 24 档），四周不再有大片留白；
                        //    字号放缩时只随文字增长/收缩，不再按 100×40 整块缩放。
                        //    两颗 88 宽按钮的 width 也乘因子（再夹行宽），高度走同一公式。
                        readonly property real maxButtonWidth: Math.max(0, width)
                        // ‼️ +50% 余量**按行自适应**（用户 2026-11-05：多按钮时宽度不够就去掉）：
                        //    先按本行所有可见按钮的带余量总宽试，放不下就整行退回内容宽。
                        //    `preferredWidth` 只依赖文字与缩放因子、不依赖 `width` ⇒ 不成绑定环。
                        readonly property real preferredRowWidth: {
                            let total = 0
                            let count = 0
                            for (let i = 0; i < children.length; ++i) {
                                const item = children[i]
                                if (item.visible && item.preferredWidth !== undefined) {
                                    total += item.preferredWidth
                                    count++
                                }
                            }
                            return total + Math.max(0, count - 1) * spacing
                        }
                        readonly property bool useExtraWidth: preferredRowWidth <= width
                        width: parent.width
                        spacing: 6
                        // ── 站点视图：出站 ──
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            visible: panel.showSiteActions
                                     && OpsCommon.isOutbound(modelData, panel.mySiteId, panel.handoverById)
                                     && (modelData.status === "SCHEDULED" || modelData.status === "READY")
                            enabled: panel.canTakeoffFn ? panel.canTakeoffFn(modelData) : false
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("起飞")
                            // UI 测试（`TaskListPanelUITest`）用它辨认「起飞前卡片」这一态。
                            objectName: "takeoffButton"
                            // 置灰时说明**差哪一条**：否则用户只看到灰按钮，不知道是要去停放页
                            // 推「航前检查通过」，还是飞机压根还没连上本地面站——两种处置完全不同。
                            ToolTip.visible: hovered && !enabled
                            ToolTip.delay: 300
                            ToolTip.text: panel.takeoffBlockReasonFn ? panel.takeoffBlockReasonFn(modelData) : ""
                            // 2026-11-07 用户裁定：任务卡里的**正常业务主操作** ⇒ 绿（起飞 / 申请切出 /
                            // 签出），**改航向、责任交接类**的【回航】⇒ 红。取消保持平台白。
                            // ‼️ 色值一律取 `OpsCommon.js` 的 `BUTTON_*_COLOR`（与 `OpsDialogButton.qml`
                            //    同一份）：别在这里再写 `#1a7f46` / `#d63031`。
                            // 卡片按钮的尺寸自带一套（内容高 +8、宽随文字），不复用对话框按钮组件。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_PRIMARY_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_PRIMARY_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: parent.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            // 自绘 background 不会像平台默认按钮那样跟着 `enabled` 变灰
                            // （起飞有 `canTakeoffFn` 的前置闸）⇒ 必须自己压暗。
                            opacity: enabled ? 1.0 : 0.45
                            onClicked: panel.takeoffRequested(modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // ⚠️ **机型依赖是隐含的**（2026-09-29 审查 C1）：`_vtolFwd` 读
                            //    `vtolInFwdFlight`，而该属性在非 VTOL 机体上恒为 `false`
                            //    （`Vehicle.cc` 的 `if (vtol())` 把它连同 `vtolState` 一起关在机型闸内）
                            //    ⇒ 这个按钮在非 VTOL 机型上**永远置灰**。当前属预期（本模块只服务 VTOL），
                            //    但它不是显式判据，故在此标注。
                            // 6.0-A 申请切出（签出）：起飞经航迹确认后发起 ROUTE 交接；仅巡航(FW)且有实时遥测可切出，
                            // 无遥测置灰（6.0-C 失联不签发；DB 在 Propose ROUTE 时落 IN_FLIGHT=责任里程碑）。
                            // ‼️ 三条判据（出站卡 / TAKEOFF / 无在途 ROUTE 交接）由
                            //    `OpsCommon.canRequestCheckout` 单点定义并配单测——2026-11-24
                            //    用户实测缺陷：原来这里只判 `status === "TAKEOFF"`，降落站点
                            //    也长出这颗按钮（`isInbound` 第④支把同一任务也列进了降落站点），
                            //    点它必得 403「仅起飞机场操作员可申请切出」（后端 `ops.Propose`
                            //    按**任务起飞机场**比对 `roleSiteIDs`）。
                            visible: panel.showSiteActions
                                     && OpsCommon.canRequestCheckout(modelData, panel.mySiteId, panel.handoverById)
                            enabled: card._vtolFwd && OpsCommon.hasLiveTelemetry(card._uav)
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("申请切出")
                            // UI 测试（`TaskListPanelUITest`）用它辨认「起飞段卡片」这一态。
                            objectName: "requestCheckoutButton"
                            // 绿 = 正常业务主操作（同【起飞】/【签出】）。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_PRIMARY_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_PRIMARY_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: parent.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            // 有前置闸（仅巡航 FW + 有实时遥测）⇒ 置灰时自己压暗。
                            opacity: enabled ? 1.0 : 0.45
                            onClicked: panel.handoverProposed(modelData.task_id, "ROUTE")
                        }
                        // ── 站点视图：中段飞行（IN_FLIGHT 且本站仍是责任方）──
                        // 用户 2026-09-23 流程规格：「飞机起飞进入 IN_FLIGHT，site_atc 中段的飞行任务卡片
                        // 变为：签出、回航；选择签出，则签出按钮变为"取消"、"回航"保留；取消/拒绝/超时，
                        // 按钮变为"签出"、"回航"」。⇒ 前两格是**同一个槽位**的两种形态（按 `checkout_state`
                        // 互斥可见），【回航】两种形态下都在。三个动作各自弹窗确认（在视图侧接）。
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 签出：与上面「申请切出」是**同一个动作的两个飞行阶段**——TAKEOFF 时后端还要
                            // 连带把状态落成 IN_FLIGHT（起飞那一刻 QGC 未必已收到 VTOL 转换完成），
                            // IN_FLIGHT 时只建交接。所以后端对两态都收，界面按飞行阶段分开显示。
                            visible: card._inFlightOutbound && !OpsCommon.checkoutPending(modelData)
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("签出")
                            // UI 测试（`TaskListPanelUITest`）用它辨认「中段飞行卡片」这一态。
                            objectName: "checkoutButton"
                            // 绿 = 正常业务主操作（用户 2026-11-07：「起飞后…『签出』设为绿色」）。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_PRIMARY_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_PRIMARY_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: parent.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            onClicked: panel.checkoutRequested(modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 取消：占据签出那一格（同位置换文案/换动作），撤回自己提的那条 PENDING 交接。
                            // `enabled` 取 `handoverId` 而非 `card._handover`：交接有两个来源、字段名不同，
                            // 判"拿得到 id 吗"才是真正的前置条件（见 `OpsCommon.handoverId` 上方注释）。
                            visible: card._inFlightOutbound && OpsCommon.checkoutPending(modelData)
                            enabled: OpsCommon.handoverId(card._handover) !== undefined
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("取消")
                            onClicked: panel.handoverCancelRequested(OpsCommon.handoverId(card._handover), modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 回航：任何状态下都在（用户规格：「选择签出，则……"回航"保留」）。
                            // 本按钮的可见条件 `_inFlightOutbound` 恰好等价于「本站仍持有控制权」
                            // ⇒ 点击后走**回本场**（2026-11-24）：不选点、不选机位，落点＝原机位。
                            // 后端 A 支保留原机位、预派它、补一条 ACCEPTED LANDING（所以随后
                            // 卡片上会长出【降落】）；QGC 构造倒序航线并上传。先写库、再下指令。
                            visible: card._inFlightOutbound
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("回航")
                            // 红 = 有风险的处理（用户 2026-11-07：「起飞后…『回航』应该设为红色；
                            // 选完签出后，卡片中的『回航』也设为红色」）。
                            // ‼️ 本按钮 `visible` 只看 `card._inFlightOutbound`、**两种形态下都在场**
                            //    （签出 / 取消是同一槽位的两形态，见上方注释）⇒ 一处改红即同时覆盖
                            //    「起飞后」与「选完签出后」，不需要按 `checkoutPending` 分色。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_DANGER_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_DANGER_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: parent.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            onClicked: panel.returnRequested(modelData, panel.cardBottomYOf(card))
                        }
                        // ── 站点视图：进站（accept 交接走 handoverDialog，此处无行内确认按钮）──
                        Button {
                            id: keepFwLandBtn
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // F1「降落」= 保持固定翼进近 + 正常降落。
                            // ‼️ `visible` / `enabled` 与下面 F2 那颗**逐字相同**（设计稿 §9.8.2 的裁定）
                            //    —— 两条路的**入口条件**没有区别，区别在「进近方式」这个执行维
                            //    （设计稿 §9.8.2 的两个正交维度），不由入口条件区分。
                            //    将来若有人想给这两颗不同的可见性，先回答：凭什么同一架飞机、
                            //    同一个状态下，一条路能点、另一条不能点？
                            visible: card._inboundActionable
                                     && modelData.status === "IN_FLIGHT"
                            // ‼️ 恒可点（2026-10-08 用户第三轮）：点下去**第一步就是选机位**
                            //    （`OpsView._beginLandFlow` → 机位选择框）⇒"库里有没有已指派机位"
                            //    不再是这条路的前置条件——选中的机位会**覆盖**旧值，没有旧值一样走得通。
                            //    改前这里判 `assign_slot_id`，那道前置**单独**只是把按钮误灰；会在整条
                            //    链上合成**死锁**的是它与【指定机位】入口**同时**收紧 —— 从未指派过机位
                            //    的任务，两颗降落按钮灰着、而指派它的入口也不可点。
                            //    ‼️ 但那只是**条件**，2026-10-08 那一轮**没有**发生：同轮只把那颗按钮的
                            //    `visible` 从 `_inboundActionable`（**含 IN_FLIGHT**）**收窄**为
                            //    `card._inboundActionable && modelData.status !== "IN_FLIGHT"`、**并未删除**
                            //    ⇒ IN_FLIGHT 段照旧可点，死锁当时不成立。判据变迁的完整留档在下面 F2 那颗的
                            //    同名位置。
                            enabled: true
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("降落")
                            // 2026-11-08 用户裁定：降落站点**接受监控员签出、完成签入后**，任务卡上
                            // 【降落】= 绿、【切换多旋翼降落】= 黄（首选 / 次选两档）。
                            // ‼️ 这里**不加**"已签入"判据：本按钮 `visible` 已是
                            //    `_inboundActionable && status === "IN_FLIGHT"`，而 `OpsCommon.inboundActionable`
                            //    对 IN_FLIGHT 要求 `landing_accepted` ⇒ 按钮出现的那一刻必然已签入，
                            //    "未签入却涂了色"在结构上不可达。另写一条只会是一份会漂移的重复判据。
                            // 色值取 `BUTTON_PRIMARY_COLOR`（与【起飞】/【签出】同一份）。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_PRIMARY_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_PRIMARY_COLOR
                                radius: 3
                            }
                            // ‼️ 用 `id` 取字，**不是** `parent.text`：`contentItem` 的 `parent`
                            //    在 qmllint 眼里是 `QQuickItem`（无 `text`/`font`），照抄别处那句会
                            //    新增两条 `missing-property` 告警（同「直接降落」那颗的留档）。
                            contentItem: Text {
                                text: keepFwLandBtn.text
                                font: keepFwLandBtn.font
                                color: OpsCommon.BUTTON_ON_COLOR
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            onClicked: panel.keepFwLandRequested(modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            id: vtolLandBtn
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // ⚠️ **机型闸没有**（2026-09-29 审查 C1）：`visible` 与 `enabled` 都不看该载具是不是
                            //    VTOL。非 VTOL 机体上点它，`_vtolState` 恒为 0 ⇒ `vtolTransitionDone(0)`
                            //    恒为 false ⇒ 会先发一条转换命令、然后走满 30 秒转换超时，弹
                            //    「切换多旋翼未完成」。见 `OpsView.qml` 里降落统一链那段的头注。
                            //    ‼️ 旧注释在这里写的是「飞机已被 Hold 拽出航线悬停，而 RTL 从未发出」——
                            //    那是**已退役**的「切 Hold → 转 MC → RTL」链路的后果。统一链的 ②③④
                            //    只发「转 MC / 上传两航点 / 切 AUTO_MISSION」三条，**不切 Hold、不发 RTL**
                            //    （设计稿 §9.8.5）⇒ QGC 侧已不存在「把飞机拽出航线」这一步。
                            //    ⚠️ 非 VTOL 机体收到那条转换命令后 PX4 如何处置，**未实测**。
                            //    用户 2026-09-29 裁定**暂只处理 VTOL** ⇒ 只标注、不加闸。
                            //    将来加闸的取值点：`card._uav ? card._uav.vtol : false`（`card` 已持有该载具）。
                            // 6.0-E 切换多旋翼降落：仅已签入(LANDING)（landing_accepted）且 DB 仍 IN_FLIGHT 时出现；
                            // 点按→红绿确认→机位校验→POST /tasks/:id/land（LANDING 唯一写路径）→转多旋翼、
                            // 上传两航点 [WAYPOINT@进近点, VTOL_LAND@机位]、切 AUTO_MISSION，之后由 PX4 自主飞回降落。
                            // 见 `OpsView._startLandFlow`。
                            // ‼️ 判据收敛到 `_inboundActionable`（＝本站已接管降落指挥）**叠加** `IN_FLIGHT`：
                            //    与原判据 `isInbound && IN_FLIGHT && landingAccepted` 逐值等价
                            //    （`_inboundActionable` 是 `LANDING || (IN_FLIGHT && landingAccepted)`，
                            //     叠 `IN_FLIGHT` 后 `LANDING` 那半自动排除），但"已接引才可操作"
                            //     这个不变式只剩**一个**定义点。
                            //    ⚠️ 2026-10-02 外层闸放宽后，这个 `IN_FLIGHT` 合取项**两处都留着**：
                            //    原先它只由 `isInbound` 的外层白名单保证，那道保证已经没了——若只在
                            //    `OpsCommon.inboundActionable` 里去掉它，一条**还没起飞**却带着
                            //    `landing_accepted` 的任务会冒出这个按钮。详见那边函数的头注。
                            visible: card._inboundActionable
                                     && modelData.status === "IN_FLIGHT"
                            // ‼️ 可点判据 2026-10-08（用户第三轮）**改为恒可点**，历史留档如下：
                            //    改前 = `assign_slot_id ? true : false`（**实际指派的降落机位**，
                            //    与后端 Land/CheckLandingSlot 同一子查询口径）。
                            //    改的理由：点下去第一步就是选机位（`_beginLandFlow`），选中的机位会
                            //    **覆盖**旧值 ⇒"有没有旧值"不再是前置条件。而**留着这条判据**会与
                            //    【指定机位】入口**同时**收紧时合成**死锁** —— 从未指派过机位的任务，
                            //    按钮灰着，而指派它的入口也不可点。
                            //    ‼️ 但那只是**条件**：2026-10-08 同轮只把【指定机位】的 `visible` 从
                            //    `_inboundActionable`（**含 IN_FLIGHT**）**收窄**为
                            //    `card._inboundActionable && modelData.status !== "IN_FLIGHT"`、**并未删除**
                            //    ⇒ IN_FLIGHT 段照旧可点，死锁当时不成立。
                            //    ⚠️ 这条判据的由来仍须记住：**不能用 `landing_slot_id`** —— 那是**落地后
                            //    的快照**（只有 `Park` 写，写时状态已 COMPLETED），飞行/回航阶段**恒为 NULL**
                            //    ⇒ 按钮**永远点不了**。（2026-09-28 修。属"判据字段在真实数据里恒为默认值"
                            //    那类缺陷，编译/qmllint/离屏全发现不了。）
                            // 机位是否空闲、机场是否已核准**不在列表里预判**——那是会过期的快照，
                            // 由点击后的 `/landing-slot-check` 判定，否则会弹出错误的阻止理由。
                            enabled: true
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("切换多旋翼降落")
                            // 黄 = 正常流程内的**次选**路径（2026-11-08 用户裁定，与【降落】的绿成对）。
                            // ‼️ 黄底**不能配白字**（`#ffca28` 上白字仅 1.53:1）⇒ 字色取
                            //    `BUTTON_WARNING_TEXT_COLOR`（深绿 `#0f2f2c`，9.38:1），色值与实算
                            //    单点在 `OpsCommon.js` 的 `BUTTON_WARNING_*`。
                            // ‼️ "签入后才出现"由上面的 `visible` 蕴含（`_inboundActionable` 对
                            //    IN_FLIGHT 要求 `landing_accepted`），不在这里重复判。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_WARNING_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_WARNING_COLOR
                                radius: 3
                            }
                            // 同 F1：用 `id` 取字，避免 `parent.text` 的 missing-property 告警。
                            contentItem: Text {
                                text: vtolLandBtn.text
                                font: vtolLandBtn.font
                                color: OpsCommon.BUTTON_WARNING_TEXT_COLOR
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            onClicked: panel.landRequested(modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            id: rescueLandBtn
                            // F3「直接降落」= 先转多旋翼 + **救济**入口。
                            //
                            // ‼️ 文案与出现条件由用户 2026-10-08 裁定**逐字**改为（原为
                            //    「MC方式降落」+ 卡片级无条件常驻）：
                            //    「"把MC方式降落"，改为"直接降落"，文字颜色改为红色。它的出现一定是
                            //     已经执行过降落（无论是在正常降落，还是转化为mc方式降落）后的界面
                            //     上，可以在确认降落成功前，以及执行过降落后的各个界面中」
                            //    以及紧接的澄清：「"发出过降落指令"，可以理解为真正向无人机发出了
                            //     指令，而不是界面上的按钮，另外，已经确认正常降落，也不再需要显示
                            //     该按钮」。
                            //    ⇒ 判据 ＝ **已发出降落指令** ∧ **尚未确认落地**。
                            //
                            // ‼️ 为什么取 `status === "LANDING"` 这一档，而不取更严的"指令确实离机"：
                            //    `LANDING` 是 `POST /tasks/:id/land` 的**唯一写点**（见
                            //    `task-landing-status-single-writer`）⇒ 它就是"指令已发出"在库里的
                            //    **唯一表达**，且**不依赖飞机应答**。取更严的判据（等 PX4 回帧确认）会
                            //    让「通信断了」这一**最常见**的救济场景恰好把按钮藏掉 —— 正撞用户
                            //    2026-10-06 第 7 条「当需要救济的时候，飞机的参数都是不可预测的」。
                            //
                            // ⚠️ `!card._onGround` 是"已确认正常降落"那一半（用户同一条裁定后半句）。
                            //    它读 `Vehicle::flying`，**无遥测时恒 false** ⇒ fail-open（偏向**显示**
                            //    这颗按钮）：通信断了正是要救济的时刻，宁可多给一颗按钮。
                            // ⚠️ `panel.showSiteActions` 这一格**保留**（2026-10-08 终局审查 F4，
                            //    与用户本轮裁定不冲突）。它不是状态闸，是**视图级**的「这个面板有没有
                            //    站点操作权」：`RomView.qml` 硬编码 `showSiteActions: false`，且**没有**
                            //    接 `onMcRescueLandRequested` ⇒ 不挂的话监控员视图会有一颗可点、
                            //    点了**什么都不发生**（无弹窗、无请求、无报错）的救济按钮。
                            //
                            // ⚠️ **动作本身的口径一个字都没变**：救济 ＝ 不读库、不写库、不占用接机
                            //    机位、直接向 PX4 发（用户 2026-10-08 C1 裁定）。本轮收窄的只是
                            //    **按钮什么时候出现在界面上**。
                            visible: panel.showSiteActions
                                     && modelData.status === "LANDING"
                                     && !card._onGround
                            enabled: true
                            // ── 宽度 88（用户 2026-10-10 第九轮）──────────────────────────
                            // 用户原话：「选择降落后，"任务列表标题显示降落中"，有三个按钮，现在三个
                            // 按钮拍成2排，把直接降落和指派机位的按钮尺寸缩小，使得三个按钮拍成一排」。
                            // ‼️ 当时三颗**实测等宽 100px**（离屏量过）—— 根因是 QQC2 Basic style 的
                            //    `background.implicitWidth: 100` 是**下限**，4 字的「直接降落」与 2 字的
                            //    「停泊」都够不着它 ⇒ 改字号/文案**完全无用**，必须显式给 width。
                            //    （本仓无 `Button.qml` 覆盖、`src/` 里也没有全局 setFont，故 100 成立。）
                            // 88 的算式（**一排所需的档位**，不再是面板下限）：
                            //    Flow 可用宽 = 面板宽 − cardRightGap(20) − cardMargin(10) − taskBody margins 8×2
                            //    ⚠️ 下面的数字是第九轮的历史口径：第三颗当时为 100 ⇒ 288 + 46 = 334dp。
                            //    2026-11-05 加宽 1.5 倍后第三颗约 162 ⇒ 带余量一排需要
                            //    350 + 46 = **396dp**，右栏默认 20%（1920 屏 = 338）放不下；
                            //    ⇒ 整行自动退回内容宽（第三颗 108，合计 296 + 46 = 342dp），
                            //    1920 屏下仍是一排。面板更窄时各按钮 `width` 夹到 Flow 可用宽。
                            // ⚠️ **只缩这两颗是用户裁定**：三选一里他选了"只缩我点名的两颗"，明知
                            //    第三颗更宽。所以 88/88/内容宽 **故意不齐**，不是漏改 —— 别顺手"修正"成等宽。
                            readonly property real baseWidth: Math.round(88 * ScreenTools.uiTextScaleFactor)
                            readonly property real preferredWidth: baseWidth   // 88 是用户裁定的固定档位，不加余量
                            implicitWidth: baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(baseWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("直接降落")
                            // 红（用户 2026-11-08 裁定：「把降落过程那个按钮『直接降落』改成红色」）。
                            // 改前是**灰底红字**（2026-10-08 用户原话「文字颜色改为红色」，字色 `#ff3b3b`）；
                            // 本轮改为**红底白字**，与【回航】同一档（`BUTTON_DANGER_COLOR`，白字 4.85:1）。
                            // ‼️ 用 `id` 取字，**不是** `parent.text` ——`contentItem` 的 `parent` 在
                            //    qmllint 眼里是 `QQuickItem`（无 `text`/`font`），照抄别处那句会新增
                            //    两条 `missing-property` 告警；而 `id` 指向的 Button 是确定的
                            //    （`Text.font` 绑定到按钮 font 也是 QQC2 里 `contentItem` 的官方写法）。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_DANGER_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_DANGER_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: rescueLandBtn.text
                                font: rescueLandBtn.font
                                color: OpsCommon.BUTTON_ON_COLOR
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                            onClicked: panel.mcRescueLandRequested(modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 指定机位：飞行中**指派**落点（**非占用**；后端 AssignSlot 门控 IN_FLIGHT+ACCEPTED LANDING
                            // 或 LANDING。⚠️ **界面**显示面 2026-10-08 用户第三轮已收窄为只剩 `LANDING` 态，见下）
                            // ‼️ `_inboundActionable` 的判据**逐字**取自本按钮原来那句的中段
                            //    （`LANDING || (IN_FLIGHT && landingAccepted)`）⇒ 收敛不改变行为。
                            //    ⚠️ 那个 `IN_FLIGHT` 原先"由 `isInbound` 的外层保证"，2026-10-02
                            //    外层放宽后不再有保证 ⇒ 已提升为**显式**合取项（与 `_inboundActionable`
                            //     逐字相同，正是收敛要的效果）。
                            // ‼️ 2026-10-08 用户第三轮裁定：**签入后不再显示这一格**。
                            //    原话「在降落站点，签入后，任务卡片上显示两个降落按钮，还有一个选择
                            //    机位按钮，因为降落后面就是选择机位，所以在这个界面上，选择机位按钮
                            //    可以删除」⇒ 判据从 `_inboundActionable` 收窄为「**两颗降落按钮不在场**
                            //    的那些态」。
                            //    两颗降落按钮的到场条件是 `_inboundActionable && status === "IN_FLIGHT"`
                            //    ⇒ 取反后本按钮只剩 `LANDING` 态（**已发出降落指令、尚未落地**）。
                            //    ⚠️ `LANDING` 这一格**不能一并删掉**：那时在场的是【直接降落】，它走的是
                            //    "原任务已指定的机位"、**不弹选机位框**（救济的定义之一）⇒ 想改落点就仍
                            //    需要一个独立入口。
                            //    ⚠️ 写成 `status !== "IN_FLIGHT"` 而不是"两颗按钮可见性表达式的镜像取反"：
                            //    镜像写法会让两处判据只能靠肉眼保持互补。`_inboundActionable` 为真时
                            //    `status` 只有 IN_FLIGHT / LANDING 两种（见 `OpsCommon.inboundActionable`
                            //    的 `LANDING || (IN_FLIGHT && landingAccepted)`），故两者恰好互补、不重不漏。
                            //    ⚠️ 机位选择框的锚点（`cardBottomY`）必须在这里传：用户第三轮明确
                            //    「位置，我们的惯例是显示在对应任务卡片的下方」。
                            // ‼️ 2026-11-08 用户裁定（覆盖 2026-10-08 那条留档里"LANDING 段仍需保留
                            //    独立入口"的后半段）：「飞机都落地了，选机位还有什么意义？难道它会
                            //    飞起来飞到另一个机位。没意义，已经降落，下边就是停泊了（只是状态
                            //    的修改）」⇒ 落地后（`_onGround`，来自 PX4 落地检测位）**隐藏**本按钮。
                            //    理由：本按钮只改「停泊落点 / 登记」，**不会让飞机移动**；落地后唯一
                            //    剩下的动作就是【停泊】（纯 DB 状态收尾）。
                            //    ⚠️ 代价（刻意接受）：若此刻停泊机位不可用，【停泊】会被后端硬拒
                            //    （409「停泊机位不可用：…」），恢复路径改到 WebUI 停放页
                            //    （移出占位飞机 / 改机位状态），QGC 上不再有改派入口。
                            //    ⚠️ fail-open 的判据**不是**「无遥测时 `flying` 为 undefined」——
                            //    `flying` 是 C++ bool 属性，永远有值（初值 false）；只有 `_uav`
                            //    为 null 时我们才给 `_onGround` 喂 undefined。⇒ 直接用 `flying`
                            //    判会在「载具已建链、还没收到合成 EXTENDED_SYS_STATE」的那段窗口里
                            //    误判落地、把入口藏掉（`OpsCommon.isLandedOnGround` 的注释写明
                            //    `flying` 初值就是 false）。改与同卡的【停泊】按钮（下方 `enabled`）
                            //    同一形状：**载具本身不可达时**才 fail-open，宁可多给一个入口，
                            //    不因失联把机位卡死。
                            visible: card._inboundActionable
                                     && modelData.status !== "IN_FLIGHT"
                                     && (!card._onGround || !OpsCommon.hasLiveTelemetry(card._uav))
                            // ── 宽度 88（用户 2026-10-10 第九轮）──────────────────────────
                            // 用户点名的两颗之一（另一颗是【直接降落】；用户原话写的是"指派机位"，
                            // 就是本颗）。88 的算式、以及"三颗实测等宽 100px"这个根因，都写在上面
                            // 【直接降落】那颗的注释里，此处不重复。
                            // ‼️ 但改宽度时必须**两颗一起改** —— 它们是同一个约束的两半。
                            //    （第九轮的历史算式：88+100+100+12 = 300 > 当时 Flow 可用 294；
                            //    现行宽度、余量自适应与一排所需宽度见【直接降落】那颗的注释。）
                            readonly property real baseWidth: Math.round(88 * ScreenTools.uiTextScaleFactor)
                            readonly property real preferredWidth: baseWidth   // 88 是用户裁定的固定档位，不加余量
                            implicitWidth: baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(baseWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("指定机位")
                            onClicked: panel.assignSlotRequested(modelData, panel.cardBottomYOf(card))
                        }
                        Button {
                            id: parkBtn
                            objectName: "siteParkButton"
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // LANDING 卡【停泊】门控（2026-12-02 收紧）：
                            //   · 已确认落地（`_onGround`）→ 【停泊】；
                            //   · 无遥测/载具不在 → 【停泊（无遥测）】人工收尾；
                            //   · 在线且未落地 → **不显示**（用户 2026-12-02：「『停泊（待落地）』
                            //     存在没有任何价值，只有确定飞机落地后，parked 才有意义」）。
                            //     进站卡此刻由【锁桨抛伞 / 锁桨坠机】接管；出站卡此刻两颗都不显示。
                            // "已落地"＝`Vehicle::flying === false`，由加密心跳 EXT 的
                            // `landed_state == ON_GROUND` 驱动（原判据读库里的 `latest.landed` bit0）。
                            // ‼️ 这一格**故意不**叠 `card._inboundActionable`：`LANDING` 是**两类卡片**
                            //    共用的状态；叠上进站闸会把出站 LANDING 卡的【停泊】一并收掉。
                            //    需求③约束的是"到站卡片"，不是"所有 LANDING 卡片"。
                            // ‼️ 停泊与终止的可见性由 `card._landingButtons` **一次算好**（同一个
                            //    纯函数结果）：两处各传一份参数时，实参顺序写反只会错一处 ⇒
                            //    "两颗都在/两颗都不在"。
                            visible: panel.showSiteActions && card._landingButtons.park
                            enabled: card._onGround || !OpsCommon.hasLiveTelemetry(card._uav)
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            // 「待落地」这一档已删除（用户 2026-12-02：没有价值；只有确认
                            // 落地后 parked 才有意义）。在线且未落地时本按钮不显示。
                            text: card._onGround ? qsTr("停泊") : qsTr("停泊（无遥测）")
                            // 绿 = 正常业务主操作（2026-11-08 用户裁定：把【停泊】设为绿色）。
                            // 色值取 `OpsCommon.BUTTON_PRIMARY_COLOR`（与【起飞】/【签出】同一份）。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_PRIMARY_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_PRIMARY_COLOR
                                radius: 3
                            }
                            // ‼️ 用 `id` 取字，**不是** `parent.text`（`contentItem` 的 `parent` 在
                            //    qmllint 眼里是 `QQuickItem`，会新增 `missing-property` 告警）。
                            contentItem: Text {
                                text: parkBtn.text
                                font: parkBtn.font
                                color: OpsCommon.BUTTON_ON_COLOR
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            // 自绘 background 不会跟着 `enabled` 变灰（「停泊（待落地）」那档正是
                            // 靠 disabled 表达）⇒ 必须自己压暗，与【起飞】同款。
                            opacity: enabled ? 1.0 : 0.45
                            onClicked: panel.parkRequested(modelData, panel.cardBottomYOf(card))
                        }
                        // ── 迫降的后续按钮（监控员视图，用户 2026-11-08）──
                        // 【重新迫降】= 救济：库已宣告、但飞机没收到/没执行 ⇒ 补发一条就地降落。
                        // 落地后的处置（含关机）由机载计算机按 80009 通告接管，本端不再给入口。
                        // ‼️ 门控用的是 `card._emergencyLanded`（`!flying && !armed` 外加"本进程见过它
                        //    在空中"的前置），**不是**裸 `_onGround`：后者在"还没收到过合成
                        //    EXTENDED_SYS_STATE"时恒为 false，会把救济按钮在**最需要它**的时候藏掉
                        //    —— 2026-11-07 那个判断依然成立，解它的是 `panel._everAirborne` 这个前置
                        //    latch（必须先看到 `flying === true` 至少一拍，才认"已经落地"）。
                        //    ⚠️ 已知边界（刻意保守）：QGC 重启后若飞机**已经落地**，本进程没见过它在
                        //    空中 ⇒ 本颗继续显示（点下去 PX4 拒收、界面报错）。宁可多显示一颗，
                        //    不可在飞着时藏掉。
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            id: emergencyRelandBtn
                            // 宣告过 ∧ **还没落地**（落地后这颗消失，卡片留下等善后关单）
                            visible: card._emergencyRelandVisible
                            readonly property real baseWidth: Math.round(88 * ScreenTools.uiTextScaleFactor)
                            // ‼️ 必须暴露 `preferredWidth` 才参与 `actionFlow.preferredRowWidth`
                            //    的行宽试算（同一个契约，见该属性）。固定 88 档不加余量，
                            //    与其它 88 宽按钮一致。漏掉它 ⇒ 本行试算少算这颗 ⇒ 误判
                            //    "放得下"⇒ 整行保持带余量宽而实际溢出/折行。
                            //    （迫降后它与【移交降落指挥】/【应急情况处理】互斥，见
                            //     `_monitorHandoverVisible` 的 `!_emergencyDeclared`。）
                            readonly property real preferredWidth: baseWidth
                            implicitWidth: baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(baseWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("重新迫降")
                            // 红 = 应急动作（`OpsDialogButton` 三档语义；2026-11-07 用户裁定）。
                            background: Rectangle {
                                color: parent.hovered ? Qt.darker(OpsCommon.BUTTON_DANGER_COLOR, 1.12)
                                                      : OpsCommon.BUTTON_DANGER_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: emergencyRelandBtn.text
                                font: emergencyRelandBtn.font
                                color: OpsCommon.BUTTON_ON_COLOR
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                            }
                            onClicked: panel.emergencyRelandRequested(modelData, panel.cardBottomYOf(card))
                        }
                        // ── 接收方：签入（两个视图共用一格）──
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 【签入】= 接管本航班。**站点侧签 LANDING、监控员侧签 ROUTE**，判据同一条
                            // （`_awaitingMe` 走 `/handovers/pending` 的**待办**口径，而那个接口对
                            // SITE_ATC 只发本站 LANDING、对 ROUTE_MONITOR 只发其航线 ROUTE、且提出方
                            // 不在名单里）⇒ 同一格在两个视图里各自指向正确的相位，不需要在这里再判一次
                            // 相位，也就不存在"两份判据漂移"。
                            // ‼️ 这个按钮同时是**缺口②的修法**：待办到达时 `OpsShell._notifyNewPending`
                            //    会自动弹 `handoverDialog`，但那个弹框关掉之后**没有第二次入口**
                            //    （`_seenHandovers` 去重，重新打开不会弹；`Dialog` 默认还允许点框外关闭）
                            //    ⇒ 误关一次就再也签不进来，只能干等交接超时。卡片上这一格是常驻入口。
                            // ⚠️ 与弹框「确认接管」是同一个提交（`/handovers/:id/accept`）、同一条信号
                            //    处理，两个入口**不是**两套逻辑。
                            visible: card._awaitingMe
                            // 取 id 走 `_myCheckin`（待办口径，与 `visible` 同源），不是 `card._handover`
                            //——理由见 `_myCheckin` 上方注释（拿错 id ⇒ 404 被静默吞掉）。
                            enabled: OpsCommon.handoverId(card._myCheckin) !== undefined
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("签入")
                            onClicked: panel.checkinRequested(OpsCommon.handoverId(card._myCheckin), modelData)
                        }
                        // ── 监控员视图 ──
                        Button {
                            id: handoverControlBtn
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 仅**本相位没有生效中的交接**时可发起（防重复 409；已有交接可走"撤回交接"）。
                            // 生效中 = PENDING ∪ ACCEPTED，两半各一条判据，缺一即漏：
                            //   · PENDING   → `pendingPhase`（正等降落机场签入）
                            //   · ACCEPTED  → 2026-10-06 补。改前只判 PENDING，于是降落机场**已经签入**
                            //     之后这个按钮还在，点下去后端 201、库里多出一条 PENDING ⇒ 降落机场
                            //     会再收到一次它已经签过的签入请求。后端同日加的闸就挡这件事
                            //     （`Propose` 里 `status IN ('PENDING','ACCEPTED')`）。
                            // ‼️ `signedIn` 是 2026-09-24 补的闸（缺口③）：改前只判 `IN_FLIGHT`，
                            //    于是**飞机还没交给监控员时**他就能把降落指挥交给降落机场——责任链
                            //    中间断了一格，而此刻起飞机场侧看到的仍是"责任在监控员手上"。
                            //    本闸与【签入】按钮是**同一个槽位的两种形态**，互斥由判据天然保证：
                            //    `_awaitingMe`（有 ROUTE PENDING 等我签入）⇒ `signedIn` 必为假。
                            //    ⚠️ 不要再补一条 `!card._awaitingMe`：那会造出第二个判据点，
                            //       两处一旦漂移就是"两个按钮同时出现"或"一个都不出现"。
                            // ⚠️ 后端 `Propose` 的 LANDING 分支有同一道闸（防绕过界面直接 POST），
                            //    两处必须同时存在：前端管"看得见/点得动"，后端管"做不做得到"。
                            //
                            // ‼️ ACCEPTED 这一半为什么用 `landingState`（**非**单调）而不是
                            //    `landingAccepted`（单调）：问的不是同一件事。`OpsCommon` 那两处
                            //    门控（`monitorHoldsControl` / `siteHoldsControl`）问的是"**是否曾经**
                            //    签入过"——那必须单调，否则 `landing_state` 被打回 PENDING 时两侧
                            //    同时持有上行权（nonce 重复，规范 §2.5）。这里问的是"**此刻**这一
                            //    相位还有没有活着的交接单"——`landing_state`（最近一条的状态）正是
                            //    这个语义。后端闸补上之后它事实上也不会再被打回 PENDING。
                            //    ⚠️ 另：本组件被两个视图各实例化一次，`modelData` 形状不同
                            //    （RomView 吃 `opsRouteTaskItem`，站点视图吃 `opsOverviewItem`）。
                            //    **本条只在监控员视图成立，别读成"两个形状通用"**——
                            //    整个合取里 `signedIn` 与 `landingState` **同时**存在**只在
                            //    `opsRouteTaskItem` 上**：`signed_in` 不下发在 `opsOverviewItem`
                            //    上（所以站点视图判起飞档读的是 `checkout_state`，见 `OpsCommon`
                            //    的 `siteHoldsControl` 头注），而 `landing_accepted` 又只下发在
                            //    站点那个形状上。两个字段错开，交集恰好只剩监控员这一个形状。
                            //    站点视图那一侧由上面第一个合取项 `panel.isRouteMonitor` 挡住；
                            //    即便那道闸没了，`signedIn` 在**缺字段**时返回 `false`（不是
                            //    undefined）⇒ 合取恒假、按钮仍不出现。**两重门都得在，别省成一处。**
                            //    ⚠️ 但 `landingState` 在缺字段时返回 `""`，而 `"" !== "ACCEPTED"`
                            //    为 **true** ⇒ 这一项单独看是 **fail-open** 的，**不能**当门用。
                            //    ⚠️ 引注一律用**函数名**不用行号：`OpsCommon.js` 行号会被增删行顶偏
                            //    （本条原引 `OpsCommon:503-504` 就已经指到了相反的内容）。
                            // 判据已上提为 `card._monitorHandoverVisible`（见上方同名属性，语义逐字
                            // 搬移）：这里是唯一引用点之一，另一处是「应急情况处理」按钮——两颗
                            // 按钮共用同一条绑定，因此不可能出现一颗在、另一颗不在的错位。
                            visible: card._monitorHandoverVisible
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("移交降落指挥")
                            // 2026-11-07 用户裁定：这是**正常业务主操作** ⇒ 绿。
                            // 色值取 `OpsCommon.BUTTON_PRIMARY_COLOR`（与 `OpsDialogButton.qml` 同一份），白字 5.04:1。
                            // 卡片按钮的尺寸自成一套（内容高 +8、宽随文字），不复用对话框按钮组件。
                            background: Rectangle {
                                color: handoverControlBtn.hovered
                                       ? Qt.darker(OpsCommon.BUTTON_PRIMARY_COLOR, 1.12)
                                       : OpsCommon.BUTTON_PRIMARY_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: handoverControlBtn.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            onClicked: panel.handoverProposed(modelData.task_id, "LANDING")
                        }
                        // 「应急情况处理」靠右：夹在两颗按钮之间的**极薄占位**（用户 2026-11-06：
                        //   「与『移交降落指挥』一行，但靠右放置」）。
                        // ‼️ 不用 `Row`/`RowLayout` 把两颗按钮包起来：它们必须继续留在同一个
                        //    `actionFlow`（`Flow`）里，才能保住"窄栏折行、不横向溢出"这条底线
                        //    （见 `actionFlow` 头注的 2026-10-08 事故）。
                        // 宽度 = 本行剩余空间（两端各一条 `spacing`）。算出来 ≤ 0（窄栏放不下两颗）
                        // ⇒ **整个隐藏**：隐藏项不参与 Flow 布局、也不产生 spacing，于是两颗按钮
                        // 退回"紧挨着排"，放不下时照旧由 Flow 折行。
                        Item {
                            id: emergencyRightSpacer
                            // ‼️ 必须参与 `actionFlow.useExtraWidth` 的行宽试算（同一个
                            //    `preferredWidth` 契约，见 `actionFlow.preferredRowWidth`）。
                            //    不算它时，行宽恰好等于「两颗带余量按钮 + 一条 spacing」也会
                            //    判成"放得下"⇒ 本占位 `desiredWidth = -spacing` ⇒ 隐藏 ⇒
                            //    两颗按钮贴在一起（2026-11-07 用户报"误触"，要求应急按钮右对齐）。
                            //    把它算进去，窄栏时会整行退回内容宽，占位重新变正、距离拉开。
                            readonly property real preferredWidth: Math.round(24 * ScreenTools.uiTextScaleFactor)
                            // ⚠️【重新迫降】与本占位**互斥**：`_monitorHandoverVisible` 已含
                            //    `!_emergencyDeclared`，而本占位要求两颗按钮可见 ⇒ 迫降后它必隐藏。
                            //    故 `desiredWidth` 不必再扣【重新迫降】；它自己的宽度由
                            //    `emergencyRelandBtn.preferredWidth` 参与 `preferredRowWidth` 试算。
                            readonly property real desiredWidth:
                                Math.floor(actionFlow.width
                                           - handoverControlBtn.width
                                           - emergencyBtn.width
                                           - 2 * actionFlow.spacing)
                            // ⚠️ `visible` **不能**依赖 `desiredWidth`：那会成绑定环
                            //    （useExtraWidth → 按钮宽 → desiredWidth → visible →
                            //    preferredRowWidth → useExtraWidth）。只跟两颗按钮的可见性走。
                            //    宽 ≤ 0 时靠 Flow 的两条 `spacing` 仍留出 ≥ 12px 间隔；
                            //    连两条都放不下时 Flow 会把应急按钮折到下一行（同样不会误触）。
                            visible: handoverControlBtn.visible && emergencyBtn.visible
                            width: Math.max(0, desiredWidth)
                            // ‼️ **不能是 0**：`Flow` 会整项跳过高度为 0 的子项（2026-11-07 离屏实测：
                            //    三子项 100/100(高0)/100，第三颗 x=106 而不是 212；改成高 1 后 x=212）。
                            //    这正是用户 2026-11-07 报「两颗按钮紧挨着」的根因——原实现写的是
                            //    `height: 0`，占位从未参与布局。1px 不改变行高（行高取子项最大值，
                            //    两颗按钮都比它高），但能让 Flow 把它算进本行。
                            height: 1
                        }
                        Button {
                            id: emergencyBtn
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 应急情况处理（用户 2026-11-06）：出现条件与「移交降落指挥」**完全相同**
                            // （同一条 `card._monitorHandoverVisible`），位置由上面的 spacer 推到本行右缘。
                            // ‼️ 本文件只发 `emergencyActionRequested`，不发任何数据库请求、不下发任何
                            //    MAVLink 指令。`RESUME` 的"写库 → 切 AUTO_MISSION"、`RETURN` 的
                            //    选点流程、`DIVERT` 的"选点 → 写库 → 上传备降航线"、
                            //    `EMERGENCY_LANDING` 的"写库 → 就地降落"、`FLIGHT_TERMINATION` 的
                            //    "写库 → 飞行终止(185)"都在 `RomView` / `OpsReturnFlow` / `OpsDivertFlow` 里。
                            //    五项动作均已接线；
                            //    视图侧的出口缺失会让按钮点了没反应，在应急处置里会被误读成
                            //    "指令已下发"——所以任何新增动作都必须同时给出视图侧出口。
                            visible: card._monitorHandoverVisible
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("应急情况处理")
                            // UI 测试（`TaskListPanelUITest`）按 objectName 找按钮。
                            objectName: "emergencyButton"
                            // 2026-11-07 用户裁定：应急处理入口 ⇒ **红**。
                            // 色值取 `OpsCommon.BUTTON_DANGER_COLOR`（与 `OpsDialogButton.qml` 同一份），白字 4.85:1。
                            // ⚠️ 红的是**入口按钮**；菜单里的各项仍各自按处置性质着色
                            //    （继续=中性蓝 / 回航黄 / 备降橙 / 迫降红 / 空中停止红），两者不冲突。
                            background: Rectangle {
                                color: emergencyBtn.hovered
                                       ? Qt.darker(OpsCommon.BUTTON_DANGER_COLOR, 1.12)
                                       : OpsCommon.BUTTON_DANGER_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: emergencyBtn.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            onClicked: emergencyMenu.popup(emergencyBtn, 0, emergencyBtn.height)

                            // 深色底 + 浅蓝描边（与任务卡同一套配色）。默认 Basic 样式是白底，
                            // 落在深色右栏里像一块补丁（2026-11-06 用户报「菜单太单调」）。
                            // ⚠️ 四个菜单项各自带一条**分类色条**，色值与 `OpsCommon.abnormalColor`
                            //    是同一套语义（回航黄 / 备降橙 / 迫降红）⇒ 菜单里的颜色和置顶徽标、
                            //    地图 marker 说的是同一件事。「继续完成航线任务」是**非异常**档，
                            //    用中性蓝，不占用那三色（否则会把"继续"看成第四种异常）。
                            // ⚠️ 行高/字号一律随 `ScreenTools.uiTextScaleFactor`，与右侧按钮同口径。
                            QGCMenu {
                                id: emergencyMenu
                                // UI 测试按 objectName 取菜单/菜单项（菜单未弹出时也在 QObject 树上）。
                                objectName: "emergencyMenu"
                                padding: Math.round(4 * ScreenTools.uiTextScaleFactor)
                                // ‼️ `implicitWidth` 不能省：Basic 样式的 `Menu` 用
                                //    `max(背景 implicitWidth, 内容 implicitWidth)` 定宽，而它的
                                //    contentItem 是个 **ListView**（`implicitWidth` 恒 0、委托宽度
                                //    跟随列表宽）⇒ 背景不给宽就没完没了：菜单宽 = 0+padding，
                                //    列表宽 0、每个菜单项宽 0，只剩一条细边框（2026-11-06 离屏实测）。
                                //    默认样式的背景自带 200 宽，正是用来打破这个环的。
                                background: Rectangle {
                                    implicitWidth: Math.round(160 * ScreenTools.uiTextScaleFactor)
                                    color: "#16233c"
                                    border.color: "#6f9fd8"
                                    border.width: 1
                                    radius: 4
                                }
                                QGCMenuItem {
                                    id: resumeItem
                                    text: qsTr("继续完成航线任务")
                                    implicitHeight: Math.round(30 * ScreenTools.uiTextScaleFactor)
                                    padding: 0
                                    // 置灰判据（§5.1）：异常状态不存在（含 n 秒无异常后的自动清除）、
                                    // 抑制期内、当前模式不是 RTL/悬停、链路中断、disposition ≠ NONE
                                    // ⇒ 不可点、不弹确认框。判据实现全部在视图侧，这里只消费。
                                    // ⚠️ `=== true` 不是啰嗦：注入函数返回 undefined（判据字段缺失）时，
                                    //    `enabled:` 会拿到 undefined —— QML 把它当"绑定无值"、`enabled`
                                    //    退回 Item 默认值 **true**，菜单反而更可点。这是本仓踩过的坑
                                    //    （`_monitorHandoverVisible` 的 `&&` 短路注释同款）。
                                    enabled: panel.resumeAvailable ? (panel.resumeAvailable(modelData) === true) : false
                                    background: Rectangle {
                                        color: resumeItem.highlighted && resumeItem.enabled ? "#283d5c" : "transparent"
                                        radius: 3
                                        Rectangle {
                                            width: Math.round(3 * ScreenTools.uiTextScaleFactor)
                                            height: parent.height - Math.round(10 * ScreenTools.uiTextScaleFactor)
                                            radius: width / 2
                                            anchors { left: parent.left; leftMargin: 5; verticalCenter: parent.verticalCenter }
                                            // 禁用时色条压暗，与文字同档——只灰字不灰条会让人以为还能点。
                                            color: resumeItem.enabled ? "#6f9fd8" : "#3d5175"
                                        }
                                    }
                                    contentItem: Text {
                                        text: resumeItem.text
                                        leftPadding: Math.round(16 * ScreenTools.uiTextScaleFactor)
                                        rightPadding: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        // 禁用态：`#5a6b83`（深底上 3.1:1，非文字级但**可辨识**；
                                        // 菜单禁用项本就不承载可读信息，重点是它明显不同于可用态）。
                                        color: !resumeItem.enabled ? "#5a6b83"
                                                                   : (resumeItem.highlighted ? "#ffffff" : "#e6edf7")
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                    }
                                    onTriggered: panel.emergencyActionRequested(modelData, "RESUME")
                                }
                                QGCMenuSeparator {
                                    contentItem: Rectangle {
                                        implicitHeight: Math.max(1, Math.round(1 * ScreenTools.uiTextScaleFactor))
                                        color: "#2f4463"
                                    }
                                }
                                QGCMenuItem {
                                    id: returnItem
                                    text: qsTr("回航")
                                    implicitHeight: Math.round(30 * ScreenTools.uiTextScaleFactor)
                                    padding: 0
                                    background: Rectangle {
                                        color: returnItem.highlighted ? "#283d5c" : "transparent"
                                        radius: 3
                                        Rectangle {
                                            width: Math.round(3 * ScreenTools.uiTextScaleFactor)
                                            height: parent.height - Math.round(10 * ScreenTools.uiTextScaleFactor)
                                            radius: width / 2
                                            anchors { left: parent.left; leftMargin: 5; verticalCenter: parent.verticalCenter }
                                            color: "#ffd54f"
                                        }
                                    }
                                    contentItem: Text {
                                        text: returnItem.text
                                        leftPadding: Math.round(16 * ScreenTools.uiTextScaleFactor)
                                        rightPadding: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        color: returnItem.highlighted ? "#ffffff" : "#ffd54f"
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                    }
                                    onTriggered: panel.emergencyActionRequested(modelData, "RETURN")
                                }
                                QGCMenuItem {
                                    id: divertItem
                                    text: qsTr("备降")
                                    implicitHeight: Math.round(30 * ScreenTools.uiTextScaleFactor)
                                    padding: 0
                                    background: Rectangle {
                                        color: divertItem.highlighted ? "#283d5c" : "transparent"
                                        radius: 3
                                        Rectangle {
                                            width: Math.round(3 * ScreenTools.uiTextScaleFactor)
                                            height: parent.height - Math.round(10 * ScreenTools.uiTextScaleFactor)
                                            radius: width / 2
                                            anchors { left: parent.left; leftMargin: 5; verticalCenter: parent.verticalCenter }
                                            color: "#ff9800"
                                        }
                                    }
                                    contentItem: Text {
                                        text: divertItem.text
                                        leftPadding: Math.round(16 * ScreenTools.uiTextScaleFactor)
                                        rightPadding: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        color: divertItem.highlighted ? "#ffffff" : "#ff9800"
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                    }
                                    onTriggered: panel.emergencyActionRequested(modelData, "DIVERT")
                                }
                                QGCMenuItem {
                                    id: forcedLandingItem
                                    text: qsTr("迫降")
                                    implicitHeight: Math.round(30 * ScreenTools.uiTextScaleFactor)
                                    padding: 0
                                    background: Rectangle {
                                        color: forcedLandingItem.highlighted ? "#4a2028" : "transparent"
                                        radius: 3
                                        Rectangle {
                                            width: Math.round(3 * ScreenTools.uiTextScaleFactor)
                                            height: parent.height - Math.round(10 * ScreenTools.uiTextScaleFactor)
                                            radius: width / 2
                                            anchors { left: parent.left; leftMargin: 5; verticalCenter: parent.verticalCenter }
                                            color: "#ff3b3b"
                                        }
                                    }
                                    contentItem: Text {
                                        text: forcedLandingItem.text
                                        leftPadding: Math.round(16 * ScreenTools.uiTextScaleFactor)
                                        rightPadding: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        color: forcedLandingItem.highlighted ? "#ffffff" : "#ff3b3b"
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        font.bold: true
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                    }
                                    onTriggered: panel.emergencyActionRequested(modelData, "EMERGENCY_LANDING")
                                }
                                // ‼️ 与「迫降」之间有**一条分隔线**（用户 2026-12-01 明确要求）：
                                //    它虽在同一菜单里，但语义是"放弃降落、就地终止飞行"，与
                                //    迫降（仍有控制的降落）不是同一档，不能贴着排。
                                QGCMenuSeparator {
                                    contentItem: Rectangle {
                                        implicitHeight: Math.max(1, Math.round(1 * ScreenTools.uiTextScaleFactor))
                                        color: "#2f4463"
                                    }
                                }
                                // 空中停止（飞行终止，用户 2026-12-01）。
                                // 标签随**该机档案**的降落伞配置变化：带伞「锁桨抛伞」/ 无伞
                                // 「锁桨坠机」。两者下发的都是同一条 `MAV_CMD_DO_FLIGHTTERMINATION(185)`，
                                // 差别只在带伞时飞控会随之自动抛伞（见 OpsCommon.js 该常量注释）。
                                // ⚠️ 本文件只抛动作名，不碰网络/载具；确认框、写库与发指令都在 `RomView`。
                                QGCMenuItem {
                                    id: flightTerminationItem
                                    objectName: "emergencyFlightTerminationItem"
                                    // `=== true` 不能省：注入函数返回 undefined（判据字段缺失）时，
                                    // 裸 `? :` 会落到"坠机"，而这是**两个都真实存在**的文案——
                                    // 判错的方向是"带伞的飞机显示坠机"（保守，但不是它该显示的字）。
                                    text: (panel.parachuteEquipped
                                           && panel.parachuteEquipped(modelData) === true)
                                          ? qsTr("锁桨抛伞") : qsTr("锁桨坠机")
                                    // 置灰判据（用户 2026-12-01）：设备完好性 `111`（完好）⇒ 不可点，
                                    // 变成 `100`（危机）才放行。判据实现在视图侧，这里只消费。
                                    // ‼️ 与 `resumeItem` 同一条 `=== true` 纪律：注入函数返回
                                    //    undefined 时，`enabled:` 会把绑定当"无值"退回 **true**。
                                    // ⚠️ `onTriggered` 不另加闸：Qt Quick Controls 的 MenuItem 在
                                    //    `enabled: false` 时不会触发 clicked/triggered；且视图侧
                                    //    `_beginFlightTerminationConfirm` / `_execFlightTermination`
                                    //    都会重查同一条判据（菜单开着时状态可能变化）。
                                    enabled: panel.flightTerminationAvailable
                                             ? (panel.flightTerminationAvailable(modelData) === true)
                                             : false
                                    implicitHeight: Math.round(30 * ScreenTools.uiTextScaleFactor)
                                    padding: 0
                                    background: Rectangle {
                                        // 禁用时不给 hover 底色：只剩"能点"这一种高亮，
                                        // 灰字不会被一次鼠标划过"点亮"。
                                        color: (flightTerminationItem.highlighted
                                                && flightTerminationItem.enabled) ? "#4a2028" : "transparent"
                                        radius: 3
                                        Rectangle {
                                            width: Math.round(3 * ScreenTools.uiTextScaleFactor)
                                            height: parent.height - Math.round(10 * ScreenTools.uiTextScaleFactor)
                                            radius: width / 2
                                            anchors { left: parent.left; leftMargin: 5; verticalCenter: parent.verticalCenter }
                                            // 禁用时色条压暗（与 `resumeItem` 同口径）：只灰字不灰条
                                            // 会让人以为还能点。
                                            color: flightTerminationItem.enabled ? "#ff3b3b" : "#7a2f35"
                                        }
                                    }
                                    contentItem: Text {
                                        text: flightTerminationItem.text
                                        leftPadding: Math.round(16 * ScreenTools.uiTextScaleFactor)
                                        rightPadding: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        // 禁用态用与 `resumeItem` 同一个灰 `#5a6b83`：
                                        // 菜单里"不可点"只有这一种颜色，两种灰会像两种状态。
                                        color: !flightTerminationItem.enabled ? "#5a6b83"
                                                                             : (flightTerminationItem.highlighted ? "#ffffff" : "#ff3b3b")
                                        font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                                        font.bold: true
                                        verticalAlignment: Text.AlignVCenter
                                        elide: Text.ElideRight
                                    }
                                    onTriggered: panel.emergencyActionRequested(modelData, "FLIGHT_TERMINATION")
                                }
                            }
                        }
                        // 撤回/拒绝（提出方或接收方在交接弹框内处理；此处提供撤回）
                        Button {
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // ‼️ 必须是三元式而不是 `card._handover && OpsCommon.isMine(...)`：
                            // 无交接时 `handoverFor` 返回 undefined，`&&` 直接在**左操作数**上短路，
                            // 整个表达式求值为 undefined（不是 false）；QML 视其为「绑定无值」，
                            // visible 遂退回 Item 默认值 **true** ⇒ 每一张卡片都显示「撤回交接」。
                            // 判据仍与徽标同源，只有「求值成真 bool」这一条不同。
                            // ‼️ 中段飞行卡片上这一格由【取消】占用（同一动作、同一提交对象、同一个
                            //    `/handovers/:id/cancel`），两者都显示就是同一张卡上两个按钮做同一件事。
                            //    ⚠️ 排除写在 `visible` 里、**不是** `height: 0`：隐藏要整个不参与布局，
                            //    高度置 0 的按钮在 `Row` 里仍然占着宽度，会留一段莫名其妙的空档。
                            visible: (card._handover ? OpsCommon.isMine(card._handover, AuthController.userId) : false)
                                     && !card._inFlightOutbound
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            text: qsTr("撤回交接")
                            // ‼️ 走 `handoverId()` 而不是写死 `.handover_id`：交接现在有两个来源，
                            // 字段名按各自接口的文档约定不同（任务上的用 `id`、pending 项用 `handover_id`），
                            // 写死一个名字就会在换源时静默变 `undefined`。
                            onClicked: panel.handoverCancelRequested(OpsCommon.handoverId(card._handover), modelData, panel.cardBottomYOf(card))
                        }
                        // 「锁桨抛伞 / 锁桨坠机」靠右（用户 2026-12-01：「按钮在任务卡片中靠右放置」）。
                        // 做法与上面「应急情况处理」那颗的占位**同一套**（2026-11-06 的「靠右」方案）：
                        // 夹在【撤回交接】与终止按钮之间的极薄占位，宽度吃掉本行剩余空间。
                        // ‼️ 仍留在 `actionFlow` 这个 `Flow` 里（不另包 Row）：窄栏折行、不横向溢出
                        //    这条底线是所有卡片按钮共用的（见 `actionFlow` 头注的 2026-10-08 事故）。
                        Item {
                            id: siteTermRightSpacer
                            // ‼️ 必须参与 `actionFlow.useExtraWidth` 的行宽试算（同一个
                            //    `preferredWidth` 契约，见 `actionFlow.preferredRowWidth`）——
                            //    与 `emergencyRightSpacer` 同理由：不算它时，行宽恰好够放
                            //    「前面的按钮 + 本按钮」也会判成"放得下" ⇒ 占位宽度算成负值 ⇒
                            //    两颗按钮贴在一起。算进去后窄栏整行退回内容宽，占位重新变正。
                            readonly property real preferredWidth: Math.round(24 * ScreenTools.uiTextScaleFactor)
                            // 宽度 = 本行剩余空间：扣掉**所有排在它前面的可见兄弟项**、终止按钮自身、
                            // 以及 (n+1) 条 `spacing`（n 项 ↔ 占位 ↔ 终止按钮；`Flow` 无尾部间距）。
                            // `let`/`const` 与 `preferredRowWidth` 的写法同款。
                            readonly property real desiredWidth: {
                                let used = 0
                                let count = 0
                                const kids = actionFlow.children
                                for (let i = 0; i < kids.length; ++i) {
                                    const item = kids[i]
                                    if (!item || item === siteTermRightSpacer || item === siteTermBtn) continue
                                    if (!item.visible) continue
                                    used += item.width
                                    count++
                                }
                                return Math.floor(actionFlow.width - used - siteTermBtn.width
                                                  - (count + 1) * actionFlow.spacing)
                            }
                            // ⚠️ `visible` **不能**依赖 `desiredWidth`：那会成绑定环
                            //    （useExtraWidth → 按钮宽 → desiredWidth → visible →
                            //    preferredRowWidth → useExtraWidth）。只跟终止按钮的可见性走。
                            //    宽 ≤ 0 时靠 Flow 的两条 `spacing` 仍留出 ≥ 12px 间隔；
                            //    连两条都放不下时 Flow 会把终止按钮折到下一行（不会误触）。
                            visible: siteTermBtn.visible
                            width: Math.max(0, desiredWidth)
                            // ‼️ **不能是 0**：`Flow` 会整项跳过高度为 0 的子项（`emergencyRightSpacer`
                            //    2026-11-07 离屏实测的同一个坑）。1px 不改变行高，但能让 Flow 算进本行。
                            height: 1
                        }
                        // 空中停止（飞行终止，用户 2026-12-01 起在本视图提供）。
                        // 标签随**该机档案**的降落伞配置变化：带伞「锁桨抛伞」/ 无伞「锁桨坠机」，
                        // 两者下发同一条 `MAV_CMD_DO_FLIGHTTERMINATION(185)`（见 OpsCommon.js 该常量注释）。
                        // ⚠️ 本文件只抛 `flightTerminationRequested`，不写库、不下发指令；确认框与
                        //    写库/发指令在 `OpsView._beginFlightTerminationConfirm` / `_execFlightTermination`。
                        Button {
                            id: siteTermBtn
                            objectName: "siteFlightTerminationButton"
                            font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                            // 出现条件（用户 2026-12-01 指定的两档 + 2026-12-02 追加的两档）：
                            //   · TAKEOFF 出站卡 —— 即**卡片上出现【申请切出】**的那一态；
                            //   · IN_FLIGHT 出站卡 —— 即**卡片上是【签出】/【回航】**的那一态；
                            //   · IN_FLIGHT 进站卡 —— 降落机场**签入后**、卡片上是【降落】/
                            //     【切换多旋翼降落】的那一态（判据与那两颗按钮同源：`_inboundActionable`）；
                            //   · LANDING 进站卡 —— 已确认【降落】、尚未落地且载具在线的那一态；
                            //     它与【停泊】**逐条互补**（同一个 `card._landingButtons` 结果，
                            //     用户 2026-12-02：「删掉停泊（待落地），换为停桨抛伞」）。
                            // ‼️ 前两档复用现有单点（`canRequestCheckout` / `card._inFlightOutbound`），
                            //    第三档复用 `card._inboundActionable`；第四档复用
                            //    `OpsCommon.landingCardButtonVisibility`（内部再调 `inboundActionable`）。
                            //    入口可见性与卡片形态必须永远同源。
                            visible: panel.showSiteActions
                                     && (OpsCommon.canRequestCheckout(modelData, panel.mySiteId, panel.handoverById)
                                         || card._inFlightOutbound
                                         || (card._inboundActionable
                                             && modelData.status === "IN_FLIGHT")
                                         || card._landingButtons.termination)
                            // `=== true` 不能省：注入函数返回 undefined（判据字段缺失）时，裸 `? :`
                            // 会落到"坠机"，而这是**两个都真实存在**的文案（同菜单项的注释）。
                            text: (panel.parachuteEquipped
                                   && panel.parachuteEquipped(modelData) === true)
                                  ? qsTr("锁桨抛伞") : qsTr("锁桨坠机")
                            // 置灰判据（用户 2026-12-01，沿用监控员视图）：设备完好性 `111`（完好）
                            // ⇒ 不可点，变成 `100`（危机）才放行。判据实现在视图侧
                            // （`OpsView._flightTerminationAvailable`），这里只消费。
                            // ‼️ 与菜单项同一条 `=== true` 纪律：注入函数返回 undefined 时，
                            //    `enabled:` 会把绑定当"无值"退回 **true**。
                            enabled: panel.flightTerminationAvailable
                                     ? (panel.flightTerminationAvailable(modelData) === true)
                                     : false
                            readonly property real baseWidth: Math.round(contentItem.implicitWidth + Math.round(24 * ScreenTools.uiTextScaleFactor))
                            readonly property real preferredWidth: Math.round(baseWidth * 1.5)
                            implicitWidth: actionFlow.useExtraWidth ? preferredWidth : baseWidth
                            implicitHeight: contentItem.implicitHeight + Math.round(8 * ScreenTools.uiTextScaleFactor)
                            width: Math.min(implicitWidth, actionFlow.maxButtonWidth); height: implicitHeight; padding: 0
                            // 红 = 应急/不可撤销（与【回航】同一档，`OpsCommon.BUTTON_DANGER_COLOR`）。
                            background: Rectangle {
                                color: siteTermBtn.hovered
                                       ? Qt.darker(OpsCommon.BUTTON_DANGER_COLOR, 1.12)
                                       : OpsCommon.BUTTON_DANGER_COLOR
                                radius: 3
                            }
                            contentItem: Text {
                                text: siteTermBtn.text
                                color: OpsCommon.BUTTON_ON_COLOR
                                font.pointSize: Qt.application.font.pointSize * ScreenTools.uiTextScaleFactor
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                elide: Text.ElideRight
                                maximumLineCount: 1
                            }
                            // 自绘 background 不会跟着 `enabled` 变灰 ⇒ 必须自己压暗
                            // （与【起飞】/【申请切出】同一条做法）。
                            opacity: enabled ? 1.0 : 0.45
                            onClicked: panel.flightTerminationRequested(modelData, panel.cardBottomYOf(card))
                        }
                    }
                }
            }
        }
    }
}
