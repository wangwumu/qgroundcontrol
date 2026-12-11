import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
// L3 航班 marker 的箭头是 `Shape` + `PathSvg` 自绘的（见该段注释）。
// ⚠️ `Shape` 属于 `QtQuick.Shapes`，**不属于** `QtQuick`——少了这一行，
//    构建、单测、qmllint **三者都不会报错**，只有真的加载这个组件时才炸：
//        OpsShell.qml:1205:29: Shape is not a type   ← 报错**原文**，1205 是当时的行号
//    然后 `OpsView unavailable` → `MainWindow` 起不来（窗口是 null）。
//    同目录 `SlotLayout.qml:2` 是既有先例，用的是同一个 import。
import QtQuick.Shapes
import QtQuick.Window
import QtLocation
import QtPositioning

import QGroundControl
import QGroundControl.Controls
import QGroundControl.FlightMap
import QGroundControl.Toolbar

import "OpsCommon.js" as OpsCommon

/// @brief 飞行监控主界面**骨架与数据源**（站点操作员 OpsView / 航线监控员 RomView 共用）
/// 设计见 docs/qgc/飞行监控主界面设计.md。
/// 网络层用 QML XMLHttpRequest + AuthController 会话 token（Bearer），
/// 替代文档 §9 建议的 C++ OpsViewController（功能等价、减少 C++ 层改动）。
///
/// 本文件=两个视图**完全相同**的那部分：地图、右栏容器、命令条、底部状态栏、姿态仪/罗盘、
/// 轮询与全部 HTTP、交接确认弹框。差异（机位平面图、出站/进站、飞控动作）通过**两个对称的
/// 注入槽**交给各视图：
///   · `commandBarExtras`  → 命令条中段、操作员名/时间之后
///   · `rightPanelContent` → 右栏中段（姿态仪之上）整块
///
/// ‼️ 本文件**不认识任何角色**：`AuthController.roles` 只在各视图里判。这里只收
///    `overviewView` 这一个**数据源参数**（喂 `GET /api/snapshot/ops/overview?view=`）。
///    角色判据若进了骨架，两个视图就会各自长出一份副本——副本漂移的后果是静默放行。
///
/// ‼️ 为什么注入槽用 `Component` + `Loader` 而不是 `default property alias`：默认属性别名
///    会被**本文件自己的子项**吃掉（本文件有大量内部 UI，它们正是通过默认属性挂进来的），
///    而 reparent 会重置 anchors。`Component` + `Loader` 是 QML 的标准做法，无 hack。
Item {
    id: opsShell

    //-------------------------------------------------------------------------
    // 注入槽（由视图填充；两个视图对称，谁都能挂自己的专属控件）
    //-------------------------------------------------------------------------
    // 命令条中段扩展区。展开后的根项会被塞进命令条那行 `Row` 里，故根项自带 spacing。
    property Component commandBarExtras:  null
    // 右栏中段（顶部 = 右栏顶，底部 = 姿态仪之上，左右 = 右栏两侧）。
    property Component rightPanelContent: null

    //-------------------------------------------------------------------------
    // 输入（由视图传入）
    //-------------------------------------------------------------------------
    // 数据源参数，**不是**显示开关：吃进 `GET /api/snapshot/ops/overview?view=`。
    //   "site"  = 本站视图（后端按站点过滤）
    //   "route" = 监控员视图（后端按负责航线过滤 IN_FLIGHT）
    property string overviewView: "site"
    // 右栏宽度。机位平面图在场时由站点视图按所需宽在下限与上限之间伸缩；其余视图恒取下限。
    // 下限/上限均按窗口宽比例折算（Layout 设置组），**没有内容派生的下限**；内容适配见
    // `_instrBlockW` 与 `TaskListPanel` 的按钮夹紧/折行。
    property real   rightPanelWidth: _rightPanelMinW
    // 是否启用**航线图层**（① my-routes 缓存 + ③ route-tasks）。
    // ‼️ 与 `overviewView` 一样是**数据源参数，不是显示开关**：监控员视图（RomView）置 true，
    //    站点视图（OpsView）保持 false——站点操作员没有被指派"负责航线"，拉它没有意义，
    //    更不该让站点视图的地图长出第二个会与 `_tasks` 竞争的数据源。
    //    置 true 后：地图的 L1 航线/ L3 飞机 marker 改吃航线缓存与 ③ 的 `devices`，
    //    骨架才会去跑 §7.2 的首拉序列与 ③ 的轮询。
    property bool   routeLayersEnabled: false

    //-------------------------------------------------------------------------
    // 输出
    //-------------------------------------------------------------------------
    // 每次轮询后发。**视图专属**的请求挂在它上面（OpsView 连机位、RomView 连接引清单）——
    // 让骨架的 `_poll()` 保持"只拉两视图共用的两份数据"，不必认识机位。
    signal polled()
    // 选中任务（地图 marker 或列表点击都走它）。视图侧据此同步自己的机位高亮等。
    signal taskSelected(var task)
    // 选中航线（§4.3）。`null` = 取消选中。视图侧据此点亮地图上的 L2。
    signal routeSelected(var routeId)
    // ③ **每次成功**后发。监控员视图据此把 `devices` 的 device_id 清单推给 C++（§3.5.3）。
    // ‼️ **不能挂在 `polled()` 上**：`_poll()` 发出信号时 ③ 的异步响应还没回来，
    //    那时读到的是**上一轮**的 `_routeDevices`——清单会差一拍，而且首拉时是空的。
    signal routeTasksUpdated()

    //-------------------------------------------------------------------------
    // 会话与身份
    //-------------------------------------------------------------------------
    // 读 roles 属性（NOTIFY rolesChanged）而非 hasRole() 方法：方法调用不注册 QML 绑定依赖，
    // 登录后才填充的 roles 不会触发重估 → 视图永不显示。indexOf 读属性值，登录后绑定自动更新。
    readonly property string _apiBase:       AuthController.serverUrl()

    // 供复用组件（FlyViewToolBar 内部 guidedActionMessageDisplay）解析的上下文值，
    // 与 FlyView 定义保持一致；缺省则其内部 _margins 绑定运行时 ReferenceError。
    readonly property real  _margins:       ScreenTools.defaultFontPixelWidth / 2

    //-------------------------------------------------------------------------
    // 数据（轮询刷新；JS 数组整体重建以触发 Repeater 更新）
    //-------------------------------------------------------------------------
    property var  _tasks:          []      // /api/snapshot/ops/overview 任务数组（已按角色过滤）
    property string _tasksJson:    ""      // 上一轮 `_tasks` 载荷的内容指纹（作用见 `_fetchOverview`）
    /// 上一轮任务列表里的 `device_id` 集合（排序后逗号连接）。**签出释出的唯一判据**。
    /// 只统计**合法飞机 ID**（`OpsCommon.isValidAircraftDeviceId`：PX4 段且 bit24=0）；
    /// `_fetchOverview` 每轮拿它在**200 且是数组**的响应上做 diff。
    /// ‼️ 初值是空串，与"空集合"同形 ⇒ **首轮就是空数组时不会触发任何释出**。这不是巧合：
    ///    一次返回空数组的异常（后端故障 / 本站还没有任何任务）不该被读成"全部飞机都签出了"，
    ///    那会一次性删掉整个站点的密钥与水位。真正的"最后一架走了"必然经过一次
    ///    **非空 → 空**的转移，那时 `prev` 里确实有东西可释放。
    /// ‼️ "有行但零合法"同理不更新 key（见 `_fetchOverview` 的 `_ovAnomaly` 闸）。
    property string _siteDeviceIdsKey: ""
    /// overview 的**失败原因**（空串 = 最近一轮成功）。2026-11-01 审查补：
    /// 原来失败只打一行 `console.warn`，界面停在上一份名册上——任务卡、飞机 marker、
    /// 机位占用全按旧数据渲染，而"停在旧数据的界面"与"正常的界面"**长得一模一样**。
    /// 快照不可用（后端 503）会**持续**失败，不提示等于让人拿昨天的任务派今天的活。
    /// ‼️ 与 `_routeLoadError` 分开：那个属于监控员视图的 ①②，两者可以同时失败但挂在
    ///    不同视图上，共用一个 ref 会让一个视图清掉另一个视图的提示。
    /// 后端原因原样透出（`{"error":"快照不可用：…"}`），与 `_fetchMyRoutes` 同口径。
    property string _overviewError: ""
    /// overview 上次**成功**的时刻（陈旧提示里要给用户一个时间锚点）。
    /// null = 本次会话从未成功过——那时的提示必须说清"还没有数据"，不能只报错误码，
    /// 否则用户会把"从来没加载过"读成"刚才抖了一下"。
    property var    _overviewUpdatedAt: null
    // 地图 L1 航线的**几何数据源**：只含任务身份 + 航点，**不含状态/交接等非几何字段**。
    /// ‼️ 为什么要跟 `_tasks` 分开：`_tasks` 带状态/交接等字段，业务状态一变内容就变 ⇒ 换身份
    ///    ⇒ 航线**陪着一起销毁重建**（离屏探针实测：只改一条非几何字段，4 条线全量 +4/−4）。
    ///    而航线画的是航点，与任务状态无关 —— 状态变化时这个空转本来每轮都会发生。
    ///    这里再用**内容指纹**兜一层：几何没变就保持原数组身份。
    /// ⚠️ `_taskGeom` 的元素是**新建的 JS 对象**，但 `waypoints` 仍指向原数组（不复制）。
    /// ⚠️ 本属性**必须由 `_rebuildTaskGeom()` 显式维护**，不要改成读 `_tasks` 的绑定。
    property var    _taskGeom:     []
    property string _taskGeomKey:  ""
    property var  _pending:        []      // /handovers/pending 待确认交接数组
    property var  _handoverById:   ({})    // task_id -> pending handover
    property var  _seenHandovers:  []      // 已提示过的 handover id（防重复弹框）
    property var  _selectedTaskId: -1
    property var  _confirmHandover: null   // 交接弹框当前对象
    // 交接弹框的**位置锚点**：那条交接对应的任务卡片的**下缘**（相对本骨架）；-1 = 无锚点。
    // ‼️ 由派生视图在 `rightPanelContent` 的 `Component` **内部**注入（`taskListPanel` 的 id 只在
    //    那个 Component 里可见，根作用域够不到它）。入参 `taskId`，回传卡片下缘相对**本骨架**
    //    的 y；该任务不在本视图的列表里则回传 -1。与 `TaskListPanel` 的 `canTakeoffFn` 同族：
    //    都是"跨不出去、只能注入"的求值函数。
    property var  _handoverAnchorFn: null
    property real _handoverAnchorY: -1
    // ‼️ 必须是 `real`（double），**不能是 `int`**：`Date.now()` 是**毫秒** epoch（≈1.79e12），
    //    而 QML 的 `int` 是 **32 位有符号**（上限 2147483647）——赋值时按 ToInt32 **取模 2³²**。
    //    2026-10-08 实测（Qt 6.11.1 的 `qml` 运行时）：1791426741618 → 425379186。
    //    两个后果都不报错：
    //      ① `OpsCommon.remainingSec` 的交接倒计时显示成 ≈1.79e9 秒（用户实报
    //         「待降落指挥确认：1791001640s」），而且**斜率仍对**（每秒减 1）⇒ 看起来
    //         像个正常倒计时，只是起点错了六个数量级；
    //      ② `OpsCommon.isTimeout` 判的是 `nowMs > deadline` ⇒ 4.25e8 > 1.79e12 **恒假**
    //         ⇒ 本地的超时红条与「超时」字永不触发（真正到点作废交接的是后端 `scanTimeout`，
    //         10 秒一轮，所以界面表现是"到点那一行确实会消失，但全程没有红色告警"）。
    property real  _now:           Date.now()
    property string _handoverActionError: ""  // 交接确认/拒绝/撤回失败提示（handoverDialog 保留可重试）
    // 「那条交接在你眼皮底下消失了」通知框（`handoverGoneDialog`）的正文。
    /// ‼️ 为什么**存成属性**而不是让通知框自己从 `_confirmHandover` 算：关框那一刻
    ///    `_confirmHandover` 已经被清空（那是 watcher 能工作的前提，见
    ///    `_markGoneConfirmHandover` 的 ①）——通知框只能读一份**事先算好**的文案。
    /// ⚠️ 与 `_handoverActionError` 同族、同生命周期：都在"这个框要显示什么"的范围内。
    property string _handoverGoneText: ""
    // 已发现「在眼皮底下消失」、但**归因所需的任务数据还没到**的那条交接（见
    // `_markGoneConfirmHandover` / `_settleGoneConfirmHandover`）。null = 没有挂起项。
    /// ‼️ 为什么必须挂起一轮而不是当场定性：`_poll()` 里 `_fetchOverview` / `_fetchRouteTasks`
    ///    与 `_fetchPending` 是**并发发起**的，而后者的查询轻得多（一条 JOIN 的小查询 vs
    ///    `/ops/route-tasks` 那组）⇒ 它**先回来**是常态。此刻手里的 `_tasks` / `_routeTasks`
    ///    仍是**上一轮**的 ⇒ `signed_in` / `disposition` 都还是"事件发生前"的值，
    ///    当场定性会把**回航**和**被接管**统统误报成「站点方已取消交接」。
    ///    推迟一轮之后，手里的那份数据必然是**它消失之后**取的（同轮同发，见 `_poll`）⇒
    ///    三档才都读得准。
    property var _goneHandoverPending: null
    // 本站站点 id 来自登录响应 role_sites 单值（AuthController.siteId，仅内存），不再从任务反推。
    property var   _mySiteId:       AuthController.siteId
    // 站点视图右栏的两个勾选框（出站 / 进站，默认都勾）。
    /// ‼️ 定义在**本骨架**而不是 `OpsView`：地图那三层 `MapItemView` 在本文件里，而地图上的
    ///    飞机 marker **不随勾选增减**（"所有飞机都在"是既有行为）——它只把**颜色**交给
    ///    `OpsCommon.siteMarkerColor`，而那个函数要读这两个值。留一份在子类、这里再抄一份
    ///    就会"列表按 A 过滤、地图按 B 上色"，表现只是某几架飞机颜色不对，**没有任何报错**。
    ///    （`TaskListPanel` 那边同样要拿到同一组值，由 `OpsView` 显式传参，见那里的注释。）
    property bool  _outbound:      true    // 站点视图勾选：出站
    property bool  _inbound:       true    // 站点视图勾选：进站
    // 本站站点**坐标**（`GET /api/snapshot/sites/:id` 的 `lat`/`lon`）。站点视图套视野的**中心锚点**。
    /// ‼️ 为什么 id 与坐标分两个属性：id 是登录响应直接给的（内存里就有），坐标要走一次接口。
    /// ‼️ 站点表**本身不存坐标**——`table_site` 只有 `waypoint_id`，坐标在关联的 `table_waypoint`。
    ///    后端快照端点的 SQL 已 `LEFT JOIN table_waypoint` 把 `w.lat`/`w.lon` 并进响应，
    ///    所以这里拿到的是**权威值**，前端不需要（也无法）自己拼。
    /// ‼️ 走**快照**端点而不是实时的 `/api/sites/:id`（用户 2026-11-01）——理由见 `_fetchMySite`。
    /// ⚠️ `null` = 还没拿到 / 本站没挂航点（后端 `COALESCE(w.lat,0)` 会给出 0，被有效性检查挡掉）
    ///    ⇒ 套视野退化为"居包围盒中心"，与监控员视图逐字一致；`center` 兜底链另有落点。**不崩**。
    property var   _mySiteCoord:    null

    // 机位范围圈的**最小可见直径**（屏幕像素）。用户 2026-09-23 裁定：「为站点设置一个最小
    // 像素尺寸，当在某个比例尺下，站点圆圈小于最小像素尺寸，则按照最小像素尺寸显示」。
    /// ‼️ 为什么非要有它：本站机位簇实测跨度约 177 m × 75 m，而「完整显示所有航线」套出来的
    ///    比例尺约 **357 m/px** ⇒ 真实圆圈直径**不到 1 像素**。没有下限就是"画了但看不见"。
    /// ⚠️ 取 120 是"够醒目、又不至于盖住半个屏幕"的**起点值**，没有理论依据——它最终是给
    ///    人眼看的，要按真机目视结果调。别把它当成推导出来的数。
    readonly property real _minSlotCircleDiameterPx: 120

    /// 机位范围圈的**最大显示直径**（屏幕像素）—— 超过就**不画**（判据在地图图层处）。
    /// ‼️ 这是**信息量**判据不是美观判据：圆一旦大到直径是满屏的好几倍，它在屏幕上剩下的
    ///    那段"弧"已经近乎一条直线——用户看不出那是个圈，画出来只是干扰。与
    ///    `_minSlotCircleDiameterPx` 对称：小到看不见就抬到最小可见，大到没信息量就不画。
    /// ⚠️ 它同时是**防御**：`MapQuickItem` 的 `sourceItem` 是**屏幕像素**尺寸（半径要自己除
    ///    米/像素），zoom 21 + 一个几公里跨度的站点能算出几十万像素的 Shape，那是真实的卡顿
    ///    风险。取 20000（≈ 5 倍 4K 屏宽）远超任何真实屏幕，**正常使用永远不触发**——本站机位
    ///    簇直径约 200 m，zoom 21 时也只有约 4400 px。
    readonly property real _maxSlotCircleDiameterPx: 20000

    // 本站机位数组（**已核准**，含维护/故障），**由视图注入** —— 范围圈的原料。
    /// ‼️ 为什么注入的是**原始机位数组**而不是算好的圆：圆的圆心是**站点坐标**，而
    ///    `_mySiteCoord` 是**异步**到手的（`_fetchMySite` 的回调，见 `_fetchMySite` 处）。
    ///    若在视图侧命令式算圆，站点坐标**后到**时没有任何东西会触发重算 —— 圆永远画不出来。
    ///    搬进基类做成**绑定**后，`_mySiteCoord` 与 `_slotList` 两个依赖源任一变化都自动重估。
    /// ‼️ 仍然**必须由视图注入**（不能在基类自己拉）：机位数据挂在派生类型上，而**基类读不到
    ///    派生类成员**。同 `rightPanelWidth` 的模式。
    /// ‼️ 数据源是**已核准机位**（`_slotsAll`，`?include_unusable=1`）而不是"可用机位"：
    ///    范围圈描述的是本站机位的**物理占地**，维护中/故障的机位照样占着那块地。
    /// ⚠️ 视图侧按**几何指纹**维护身份，不是每次轮询都换数组
    ///    （理由见 `OpsView._updateSlotList`）。
    property var   _slotList: []

    // 本站机位范围圈 = `{lat, lon, radiusM, count}`（`OpsCommon.siteCenteredCircle` 的返回值）；
    // `null` = 站点坐标还没到 / 一个有效机位都没有。
    /// ‼️ 圆心 = **站点坐标**，半径 = 站点到各机位的**最大**距离（用户 2026-09-23 裁定
    ///    「改为以站点坐标为中心，圈住各个机位」）。**不是**最小包围圆——两者的差别不是精度
    ///    是语义：机位簇偏心时本式的圆明显更大，那是刻意的。`OpsCommon` 里两个函数并存。
    /// ⚠️ 这里**不许**预先取 `max(…, 最小可见直径)`：那是**渲染时**的事（见地图图层处），
    ///    存进来会让"只有一个机位的站点"永久失去真值。
    readonly property var _slotRangeCircle: OpsCommon.siteCenteredCircle(_mySiteCoord, _slotList)

    // 范围圈在**屏幕上的直径**（像素）= 真实直径 ÷ 米每像素。渲染用。
    /// ‼️ 这一条绑定同时吃三个依赖源（圆数据、地图缩放/就绪/尺寸），缺任一都会让圆不随缩放
    ///    更新，**且不报任何错**。后三个靠**实参位置**读 `opsMap.*` 注册依赖——方法调用本身
    ///    不注册（见 `_metersPerPixelAt` 的注释）。
    /// ⚠️ 返回 0 = 没有可画的圆（没数据 / 地图未就绪 / mpp 无效），调用处据此隐藏。
    /// ⚠️ 上界**不在这里**钳：这条绑定的语义就是"真实直径的像素值"，钳了就等于画错。
    ///    见地图图层处 `_maxSlotCircleDiameterPx` 的判据。
    readonly property real _slotRangeDiaPx: {
        var c = _slotRangeCircle
        if (!c) return 0
        var mpp = _metersPerPixelAt(QtPositioning.coordinate(c.lat, c.lon),
                                    opsMap.zoomLevel, opsMap.mapReady,
                                    opsMap.width, opsMap.height)
        if (!isFinite(mpp) || !(mpp > 0)) return 0
        return Math.max(2 * (Number(c.radiusM) || 0) / mpp, _minSlotCircleDiameterPx)
    }

    //-------------------------------------------------------------------------
    // 航线缓存（设计文档 §2.1；仅 `routeLayersEnabled` 的视图使用）
    //-------------------------------------------------------------------------
    // ‼️ **每次整体重建对象**，不原地改属性：QML 绑定不认识"JS 对象的某个键变了"，
    //    原地 `_routeCache[id].waypoints = xs` **不会**触发任何重估（界面静默停在旧值）。
    property var  _routeCache:      ({})   // { "12": {route_id, route_code, route_name, route_type, waypoints} }
    property var  _routeOrder:      []     // 航线 id 的有序数组（保持服务端返回次序）
    property var  _routeTasks:      []     // ③ 的 tasks[]（**一个任务一行**）
    property var  _routeDevices:    []     // ③ 的 devices[]（**一架飞机一行**，飞机字段的唯一载体）
    property bool _routeCacheReady: false  // 区分「还没拉到」与「拉到了但确实是空的」（§2.1）
    property var  _routeUpdatedAt:  null   // ③ 上次**成功**的时刻（陈旧指示用，§2.4）
    property bool _routeTasksStale: false  // ③ 上次请求失败（保留旧数据 + 显示提示条，§2.4）
    property var  _selectedRouteId: null   // §4.3 选中航线；null = 未选中
    property bool _bootstrapping:   false  // §7.2 首拉防重入
    property int  _routeRetryLeft:  0      // ① 的自动重试剩余次数（§7.2）
    property string _routeLoadError: ""    // ①② 的失败提示（空串 = 正常）
    // ③ 下发的帧超时阈值（毫秒）。**由后端给**，不在这里写死——它是接引链路的参数（㉑）。
    property int  _routeFrameTimeoutMs: 3000

    // 右栏上段航线列表的**唯一数据源**（每行 = 一条负责航线）。
    // ⚠️ 地图的 L1/L2 **不吃它**：那两条 `MapItemView` 的 model 是 `routeRowsDimmed()` /
    //    `routeRowsLit()`，读的是 `_routeGeom`（只含几何，不吃 ③）。理由见 `_routeGeom`
    //    声明处——让地图吃 `_routeRows` 会让任务状态一变就重建全部 `MapPolyline`（画面抖动）。
    // ‼️ 做成**派生属性**而不是在委托里调 `_countFor(route_id)`，理由是**重建次数**：
    //    这里的表达式读 `_routeCache`/`_routeOrder`/`_routeTasks` 三个属性，任一变 ⇒
    //    数组**整体重建一次**；写在委托里则每行各建一次、且与行的存活期纠缠。
    // ⚠️ 但**不要**把这条推广成"`function` 调用不注册绑定依赖"——那句是错的，已证伪：
    //    QML 对 **JS 函数**调用是记录依赖的。反证就在本文件——`center` 的绑定调
    //    `_firstTaskCoord()`、函数体内读 `_tasks`，而 `_fetchOverview` 一判出内容变化就重赋
    //    `_tasks`，它就跟着重估一次；`_routeFitCenter`/`_routeFitZoom` 那套"回读存值"机制**正是
    //    为对抗这个**而存在的。不记录依赖的是 **C++ 的 `Q_INVOKABLE`**，不是 QML/JS 函数。
    //    （本条同时解释了 `routeRowsDimmed()/routeRowsLit()` 写在 `model:` 里为什么有效。）
    readonly property var _routeRows: {
        // ‼️ 分组与计数**住 `OpsCommon` 纯函数**，本文件不再内联实现一遍。
        //    理由有二：纯函数才是 QML 测试基础设施够得着的（写在骨架里只能靠肉眼比对）；
        //    且这两段判据原先在本文件与 `OpsCommon` 里**各有一份定义**，会各演化各的。
        // ‼️ `groupTasksByRoute` 按 `_routeOrder` 建键 ⇒ 无航班的航线拿到的是**空数组
        //    而不是缺键**（缺键会让"这条航线没有航班"与"这条航线的数据还没回来"
        //    在界面上长得一样）。③ 里出现不在名册里的航线时两边都跳过、不新增行。
        // ⚠️ 规则 1（见下面的收窄）落地后，空数组与缺键**在本属性里**已经产出同一结果
        //    （都不出行）——但这不等于 `groupTasksByRoute` 那条区别失效：它仍是纯函数自己的
        //    契约（`tst_OpsCommon.qml` 直接钉它）。本属性是它当前**唯一**的生产调用点，
        //    要改它先现场复跑 `rg -n 'groupTasksByRoute' src/ test/` 重新数一遍。
        var grouped = OpsCommon.groupTasksByRoute(_routeTasks, _routeOrder)
        var out = []
        for (var k = 0; k < _routeOrder.length; k++) {
            var id = _routeOrder[k]
            var r = _routeCache[String(id)]
            if (!r) continue
            var g = grouped[String(id)]
            out.push({
                route_id:     r.route_id,
                route_code:   r.route_code,
                route_name:   r.route_name,
                route_type:   r.route_type,
                waypoints:    Array.isArray(r.waypoints) ? r.waypoints : [],
                active_count: OpsCommon.activeUavCount(g),
                has_abnormal: g.some(OpsCommon.isAbnormal),
                tasks:        g
            })
        }
        // 有告警的航线置顶（用户 2026-09-29 要求）：纯函数，稳定分区，组内保持名册顺序。
        // ‼️ 只改**本属性的输出顺序**，不动 `_routeOrder`：地图图层吃的是 `_routeGeom`
        //    （按 `_routeOrder` 建、只含几何），所以置顶**不会**让地图跟着抖。
        //
        // 规则 1（用户 2026-09-29 原话）：「航线列表中列出当前有执行任务的航线」
        // ⇒ 外挂一层收窄，**没有航班的航线不出行**。名册（`table_route_monitor`）是长期绑定，
        //    "当前有没有航班"是 2s 一变的状态，两者本就不同寿命——收窄后右栏只显示此刻真在飞的东西。
        // ⚠️ 只改本属性 ⇒ **地图不受影响**（L1/L2 吃 `_routeGeom`，见上面的注释）。
        // ⚠️ 先收窄再置顶：收窄是纯筛选、不改相对顺序，与置顶交换次序等价。
        return OpsCommon.routesAbnormalFirst(OpsCommon.routesWithTasks(out))
    }

    // 规则 1 的**配套清理**：选中的那条航线若因"没有航班"而从列表消失，必须把选中清掉。
    //
    // ‼️ 少了它就是一个**关不掉的过滤**，而且三处症状都指向别的地方：
    //    ① `_selectedRouteId` 同时是**航班列表的过滤器**（`romView._panelTasks`）⇒
    //       航班列表被一条屏幕上已经不存在的航线过滤 ⇒ 空列表；
    //    ② 列表里没有那一行 ⇒ **用户没有任何点回来取消的入口**（取消靠再点同一行，
    //       而那一行已经不在列表里了）；
    //    ③ 地图却**仍然**点亮/聚焦那条航线（`routeRowsLit/Dimmed` 吃 `_routeGeom`，
    //       不吃 ③ —— 这是刻意的，见 `_routeGeom` 声明处）⇒ 用户看到"地图亮着一条航线，
    //       但列表里没有它，航班列表还是空的"，看起来像数据没拉到。
    //
    // ⚠️ 走 `clearRouteSelection()` 而不是在这里裸写 `_selectedRouteId = null`：它是
    //    "取消选中"的**唯一落点**（三处取消路径都汇到那里，见该函数注释），
    //    本处理器是**第四条**路径。裸写会漏掉 `routeSelected(null)` 信号与视野回套
    //    （`_requestRoutesFit()`），于是"因无航班而消失"与"用户手动取消"的几何结果不同。
    //
    // ⚠️ 安全性：`_routeRows` 的表达式**不读** `_selectedRouteId`（上面的注释列了它读的三个
    //    属性）⇒ 这里写 `_selectedRouteId` 不会让 `_routeRows` 重估、不会绑成环。
    // ⚠️ 首次求值时 `_selectedRouteId` 是 null ⇒ 立刻返回；此时 `clearRouteSelection` 尚未
    //    进入可用状态也不会被调到。
    // ⚠️ 命中时每轮询都跑一遍 O(航线数) 的线性查找：几十行的量级，可忽略；换来的是
    //    "不必给 `_routeRows` 再加一个反向依赖"。
    // ‼️ 只能用 `Connections`，且函数名必须是 `on_RouteRowsChanged` —— 下划线**要保留**，
    //    再把紧跟其后的首字母大写。**裸写 handler 于属性旁会让整个 OpsShell.qml 加载失败**，
    //    症状是 QGC 起不来、控制台只有一行 `Cannot assign to non-existent property`
    //    （2026-09-29 实际发生过一次）。
    //
    // 实测（Qt 6.11.1 `qml` 工具，下面列出的各种组合 + 阳性对照，同时看 加载/执行/warning 三项）：
    //   · `property var foo` + `onFooChanged`                     ⇒ 可加载、执行、无 warning（基线）
    //   · `property var _foo` + `on_fooChanged` / `onFooChanged`  ⇒ **整个文件加载失败**
    //   · `Connections { … function on_FooChanged() }`            ⇒ **执行、无 warning** ✅ 正确写法
    //   · `Connections { … function on_fooChanged() }`            ⇒ 执行，但有 warning
    //        「is not a properly capitalized signal handler name」
    //   · `Connections { … function onFooChanged() }`             ⇒ 加载成功但 **handler 不执行**
    // 即：以 `_` 开头的属性，裸处理器名 = `on` + 属性名（**下划线保留，下划线后的首字母大写**）+ `Changed`；
    // 上面两个失败变体分别少了"下划线后首字母大写"与"下划线本身"。
    // 同仓 `FlyViewMap.qml:33` 声明 `property var _activeVehicleCoordinate`、`:184` 裸写
    // `on_ActiveVehicleCoordinateChanged`，声明与处理器在同一文件里共存 ⇒ 这类**不是**
    // C++ `Q_PROPERTY`，别把本节两个失败变体推广成"裸处理器一律不行"。
    // `Connections` 里少一个下划线是"**不报错也不执行**"——最难查的一种，所以三个变体都留在这里备查。
    Connections {
        target: opsShell
        function on_RouteRowsChanged() {
            if (opsShell._selectedRouteId === null) return
            var rows = opsShell._routeRows
            for (var i = 0; i < rows.length; i++) {
                if (Number(rows[i].route_id) === Number(opsShell._selectedRouteId)) return
            }
            opsShell.clearRouteSelection()
        }
    }

    //-------------------------------------------------------------------------
    // 监控员视图的「任务完成 ⇒ 释出」——UI 侧收尾（规范 §2.7.2 i，2026-11-24）
    //-------------------------------------------------------------------------
    // C++ 侧在监控名册连续 2 次成功缺席后已做完 `releaseDevice` 的全部动作
    // （移出登记集合、删密钥、清双向水位、让出上行权）。这里只补 UI 侧两件事，
    // 与站点视图 `_releaseSiteDevice` 的后半同形：
    //   · 清该机轨迹 —— `TrajectoryPoints` 是纯内存、与那条加密链路同生命周期；
    //   · 关载具 —— 帧已被 `_releasedDevices` 一律拒绝，不关的话 3.5 s 后会冒出
    //     「通信丢失 + 断开」两个误导性红块（链路本来就该断，不是故障）。
    // ‼️ 用 `Qt.callLater`：本信号在 `setMonitorDevices` 的调用栈里发出（QGC 由 QML 调进
    //    C++），在同一栈帧里销毁载具会把别的 QML 的 `activeVehicleChanged` 处理塞进来。
    // ⚠️ 站点视图永远收不到本信号（它不调 `setMonitorDevices`），两个视图互不干扰。
    Connections {
        target: cryptoController
        function onMonitorDeviceReleased(deviceID) {
            Qt.callLater(function () {
                var v = OpsCommon.matchDeviceToVehicle({ device_id: deviceID },
                                                       QGroundControl.multiVehicleManager.vehicles)
                if (!v) return
                if (v.trajectoryPoints) v.trajectoryPoints.clear()
                v.closeVehicle()
            })
        }
    }

    /// ‼️ **供 L1/L2 的 `model` 用：把航线按「是否选中」拆成两个互斥列表。**
    ///    两态（淡/亮）用两个 model 表达而不是在委托里写 `line.color: _lit ? A : B`：
    ///    选中变化时两个数组都重建 ⇒ `MapItemView` 重建委托 ⇒ 每个委托**整个**带着自己的
    ///    宽度+颜色出生，不存在"改了宽度没改颜色"这类半更新。
    ///
    /// ⚠️ 这里原先写的理由（「`MapPolyline.line` 是 group property，其子属性上的真绑定会被
    ///    **静默丢弃**」）**是错的，已证伪**：实测在 GL 后端下 `line.color` 的绑定/表达式
    ///    **完全正常**。当初得出那个结论，是因为取证用的是 `QT_QPA_PLATFORM=vnc`
    ///    （软件渲染后端会**把 R 与 B 通道互换**），而用于证伪的洋红 `#ff00ff` 恰好 R=B
    ///    ⇒ 在互换下不变 ⇒ **假绿**。详见地图处 L1 的长注释。
    ///    ⚠️ 两个函数必须**互斥且完备**：任一航线恰好出现在一边——否则要么同位置叠两条线，
    ///    要么被选中的那条从地图上消失。
    /// ‼️ 读的是 `_routeGeom`（**只含几何，不吃 ③**），不是 `_routeRows`——理由见 `_routeGeom`
    ///    声明处。改成 `_routeRows` 会让任务状态一变就重建全部 `MapPolyline`（画面抖动）。
    function routeRowsDimmed() {
        if (_selectedRouteId === null) return _routeGeom
        return _routeGeom.filter(function(r) {
            return Number(r.route_id) !== Number(_selectedRouteId)
        })
    }
    function routeRowsLit() {
        if (_selectedRouteId === null) return []
        return _routeGeom.filter(function(r) {
            return Number(r.route_id) === Number(_selectedRouteId)
        })
    }

    /// 航点 → `MapPolyline.path`。
    /// ‼️ 逐点过滤无效坐标：`QtPositioning.coordinate(undefined, undefined)` 产出的是一个
    ///    **无效坐标**，而无效坐标进 `path` 的后果是**整条线不画**（不是跳过那个点）。
    /// ‼️ 守卫**不能**写 `Array.isArray(wps)`：`modelData` 里的嵌套数组由 QML 交给委托时被包成
    ///    **序列对象**——`typeof` 是 `"object"`、`Array.isArray()` 恒 **false**，却有 `length`
    ///    且能下标访问（实测同一个值：`isArr=false type=object len=4`）。用 `Array.isArray`
    ///    守卫会直接返回空数组 ⇒ **一条线都不画、零报错**。判据改成"有没有数字型 length"。
    function routePathOf(wps) {
        if (!wps || typeof wps.length !== "number") return []
        var out = []
        for (var i = 0; i < wps.length; i++) {
            var la = Number(wps[i].lat), lo = Number(wps[i].lon)
            // ‼️ 与 `OpsCommon.routeBounds` / `MapFitFunctions` **同一口径**（判据单点定义在
            //    `OpsCommon.isValidWaypoint`）。原先这里只判 `isFinite`、不滤 0 ⇒ 一个缺省航点
            //    (0,0) 会被**画成一条甩到几内亚湾的长线**，而视野拟合又把那个点忽略了
            //    ——画出来的与套出来的不是同一条航线。口径统一后两者必然一致。
            if (!OpsCommon.isValidWaypoint(la, lo)) continue
            out.push(QtPositioning.coordinate(la, lo))
        }
        return out
    }

    // 任务卡片之间的竖直间距。**单点定义**（值在 `OpsCommon.taskCardGap`）：站点视图与监控员
    // 视图是两个任务列表，但用的是同一种卡，间距就得是**同一个值**——两处各写一个字面量就是
    // 两个"决定者"，改一处忘一处会得到两种疏密。机位间距也取它（用户 2026-09-18：
    // 「间隔参照任务列表中两个卡片的间隔」）。
    readonly property real _taskCardGap: OpsCommon.taskCardGap
    // 任务卡片**右**侧留白：就是原代码 `width: ListView.view.width - 20` 里那个 20。
    // ‼️ 加左空位**不得吃掉它**（用户明确要求"不能挤到右侧的滚动条"）⇒ 左空位是从卡片**宽度**里
    // 减出来的，不是把卡片整体右移；右边缘位置因此一个像素都不变。
    // ⚠️ 实测本模块**没有声明任何 ScrollBar 组件** —— 判据
    // `rg -l 'ScrollBar\s*\{' src/OpsView/` 零命中；同尺在 `Rectangle` / `Item` 上各命中 7 个文件
    // ⇒ 尺子有效，且本文件确实 `import QtQuick.Controls`（类型可用、只是没人用）。
    // ‼️ 判据**不能**写成「`ScrollBar` 零命中」—— 本条注释自己就含这个词，那样写是**自证伪**
    //    （搜它必然搜到本行）。QGC 用 Qt `Basic` 风格，该风格也不会给 ListView 自动附加滚动条，
    // 所以这 20 到底是给谁留的无法从代码确认 —— 按"来历不明的右侧留白"对待，
    // 只保持原值、不替它编一个用途。
    // ‼️ 2026-11-06 起 `TaskListPanel` 改用 `QGCListView` ⇒ 这块留白的右缘现在**确实**会画
    //    一条竖向滚动指示条（宽 ≈ `defaultFontPixelWidth/2`，只占 20 的左边一点点）；
    //    其余宽度仍无出处，20 保持不变。
    property real  _taskCardRightGap: 20
    // 任务卡片**左**空位。原在 `OpsView.qml` 上定义成 `_taskCardMargin: _slotMargin`（机位边距
    // 派生出来的），因为当时监控员视图只是同一实例里的一个分支，借用得到；拆成两个视图后那根
    // 线就断了，故**提升到骨架**做单点定义，与上面两个"任务卡参数"团聚。
    // 站点视图的机位边距 `_slotMargin` 反过来绑它——2026-09-18 用户要求「机位间隔参照任务列表
    // 中两个卡片的间隔」，方向本就该是这个。值不变（10），两个视图因此天然同值。
    readonly property real _taskCardMargin: 10

    /// 动作弹框（`OpsCommon.panelDialogWidth/x` 的后两个实参）两侧的卡片内缩量。
    /// 判据是用户 2026-11-28 三轮给定的一条：**弹框与任务卡同宽同列** ——
    ///   第二轮「你这个右边界对齐方式就有点随意了，建议你右侧与任务卡片有边界对齐」；
    ///   第三轮「干脆左边缘也与任务卡片左边缘对齐」。
    /// 所以 `dialogLeftGap` / `dialogRightGap` 各自 = **本视图任务卡离右栏左/右缘的距离**，
    /// 不是手调常数；对齐到卡片之后 PC 上"边框压在屏幕边缘"也就顺带没了。
    /// ‼️ 缺省值只对**站点视图**成立：那儿的卡片左缘 = 右栏左缘 + `_taskCardMargin`、
    ///    右缘 = 右栏右缘 − `_taskCardRightGap`（`TaskListPanel` 的 `leftMargin` / 委托宽度）。
    ///    RomView 的卡片外面还套着段框（`Layout.left/rightMargin: 6` + `anchors.margins: 2`）
    ///    ⇒ 两侧都是 8，由 `RomView` **覆写这两个属性**（见其声明处）。
    ///    哪一边的卡片留白改了，这边就得跟着复核 —— 判据统一是「弹框与卡片同宽同列」。
    /// ⚠️ 默认值取那两个卡片常量而不是字面量 10/20：卡片留白改一次，弹框跟着走。
    property real dialogLeftGap:  _taskCardMargin
    property real dialogRightGap: _taskCardRightGap

    // 右边栏宽度**严格按参数**折算（Layout 设置组），没有 340/292 之类的硬下限；内容适配由
    // 仪表簇缩放与任务卡按钮夹紧/折行承担（2026-11-05 用户裁定「参数优先」）。
    // 站点视图下按机位图**所需宽**在下限与上限之间取值，其余视图恒取下限。
    readonly property real _rightPanelMinW: ScreenTools.rightPanelMinWidthFor(width)
    readonly property real _rightPanelMaxW: ScreenTools.rightPanelMaxWidthFor(width, _rightPanelMinW)

    // 姿态仪/罗盘宽度：桌面尺寸 272，但不允许超过右栏可用宽——参数优先后小屏右栏可能只有
    // 120dp，固定 272 会占满面板、看起来"非常巨大"（2026-11-05 Android 实测）。仪表高随宽
    // 等比缩放（height = (宽−12)/2），所以只约束宽即可。
    // ‼️ 基准取 `_rightPanelMinW`（只由窗口宽与参数决定），**不能取 `rightPanelWidth`**：
    //    站点视图里 `rightPanelWidth` ← `_slotDesiredPanelWidth` ← SlotLayout 的可用高 ←
    //    `instrumentsHeight` ← 本属性 ⇒ 会闭合成环（面板宽在两值间抖动）。
    //    取 min 也符合原设计「仪表不随边栏加宽而放大」。
    readonly property real _instrBlockW: Math.min(272, Math.max(0, _rightPanelMinW - 2 * _taskCardMargin))

    // 右栏/仪表的实际尺寸，**暴露给视图**：站点视图的机位区可用高必须由它们推出
    //（见 OpsView 的 `_siteAreaH`），而 `rightPanel`/`instrumentsBlock` 是本文件的内部 id，
    // 视图侧看不到。转发成属性后绑定链一模一样，绕开了跨文件读 id 这件事。
    readonly property real rightPanelHeight:   rightPanel.height
    readonly property real instrumentsHeight:  instrumentsBlock.height
    readonly property real instrumentsVGap:    instrumentsBlock._vGap

    // 地图中心跟随：默认跟随首个任务；用户平移地图/点选 marker 后转手动。
    // 手动中心走属性而非直接赋值 opsMap.center —— 直接赋值会破坏 center 绑定，
    // 且 `_tasks` 一旦换身份（真变化）就会触发绑定重估把地图拽回首个任务（抢占用户视野）。
    // ‼️ 「跟随首个任务」现在**只对监控员视图生效**（`center` 绑定里那项带 `routeLayersEnabled &&`
    //    前缀）：站点视图的中心归 §7.4 管，锚点是**本站坐标**（用户诉求「地图中心设置为当前
    //    登陆站点」），不是飞机实时位置。站点视图里 `_mapFollowFirst` 因此成了惰性属性，但
    //    `onMapPanStart` 仍在写它——留着无害，删掉反而让两个视图的平移路径分叉。
    property bool  _mapFollowFirst:  true
    property var   _mapManualCenter: null

    // §7.4 套完视野后**回读**存下来的中心/缩放（仅 `routeLayersEnabled` 的视图会写）。
    // ‼️ 为什么要存：`setVisibleRegion()` 是**从 C++ 侧**写 `center`/`zoomLevel` 的，而这两个
    //    属性在 QML 里挂着绑定。**实测结论（Qt 6.11.1 + `itemsoverlay` 离屏探针）：绑定照旧
    //    活着、不会被解开** ⇒ 只要 `_tasks` 换身份（`_fetchOverview` 的内容指纹判出真变了），
    //    读它的绑定就重估一次，把地图拽回 `QGroundControl.flightMapPosition`
    //    （本机 ini 里是**出厂默认的苏黎世**），航线重新消失。
    //    ✅ 2026-12-03 起载荷不带遥测副本，稳态下指纹每轮相同 ⇒ 重估不再每 2s 发生；
    //    但真变化（新增/结束航班）时依然会，所以这套回读照旧要留。
    //    存下来并让 `center`/`zoomLevel` 的绑定**优先**取这里的值，问题就消掉了。
    // ⚠️ 写法上仍按"两种语义下都对"来写：绑定活着 ⇒ 重算出同一个值（稳定）；万一哪天 Qt 改了
    //    行为、绑定真断了 ⇒ 这两个属性变成惰性值，也不影响任何东西。**不要**因为"实测说绑定
    //    活着"就把回读那一步删掉——那一步正是这条健壮性的载体。
    property var   _routeFitCenter: null
    property real  _routeFitZoom:   0
    // ③ 上一轮载荷的**内容指纹**。作用不是缓存，是"内容没变就别换对象"——见 `_fetchRouteTasks`。
    property string _routeTasksJson:   ""
    property string _routeDevicesJson: ""

    // 地图 L1/L2 与两个套视野函数的**几何数据源**：只含航线身份 + 航点。
    /// ‼️ 为什么要跟 `_routeRows` 分开：`_routeRows` 额外带了 `active_count`/`has_abnormal`/`tasks`
    ///    （右栏列表要），**那几个字段吃 ③ 的任务轮询** ⇒ 任务状态一变，`_routeRows` 整体重建
    ///    ⇒ 地图上所有航线**销毁重建**（用户报「航线过几秒就抖一下」）。
    ///    地图要的只是几何，与 ③ 无关。这里再用**内容指纹**兜一层：几何没变就**保持原数组身份**
    ///    （`property var` 换身份会让 `MapItemView` 重建全部委托）。
    /// ⚠️ 所以本属性**必须由 `_rebuildRouteGeom()` 显式维护**，不要改成读 `_routeRows` 的绑定。
    property var    _routeGeom:    []
    property string _routeGeomKey: ""
    function _rebuildRouteGeom() {
        var g = []
        for (var i = 0; i < _routeOrder.length; i++) {
            var r = _routeCache[String(_routeOrder[i])]
            if (!r) continue
            g.push({
                route_id:   r.route_id,
                route_code: r.route_code,
                route_name: r.route_name,
                route_type: r.route_type,
                waypoints:  Array.isArray(r.waypoints) ? r.waypoints : []
            })
        }
        // ⚠️ 指纹**不能**用 `JSON.stringify(g, ["route_id","waypoints"])` 那种 replacer 数组：
        //    它会把**嵌套**对象的键也一并过滤掉 ⇒ 航点内容被排除在指纹外 ⇒ 航点变了却不重绘。
        var key = JSON.stringify(g)
        if (key === _routeGeomKey) return
        _routeGeomKey = key
        _routeGeom    = g
    }
    // 套视野时包围盒占**可见区**的比例（余下的是边距）。⚠️ 不能取 1.0：`setVisibleRegion`
    // 的实际落点与按公式算的不完全一致（见 `_applyBounds` 的迭代说明），贴边算出来的结果
    // 会有一两成概率**越界几个像素**，而用户看到的正是「航线超过当前视口」。
    readonly property real _fitPad: 0.94

    // 「待套视野」标志。**不要**在数据回来时直接套——那是在跟布局抢时间。
    // ‼️ 真正读 `opsMap.width`/`height` 的是 `_applyBounds`（**不是** `_fitRoutesToViewport`——
    //    它只做 `routeBounds` + 转调）。可用区＝整图**减去**右侧面板宽与上下两条横条，是**减法**
    //    （`w - panelW`），**不是**任何比例系数（这里原先写作"右栏内缩系数 `w/(w−340)`"，
    //    代码里没有这个式子）。数据（本地回环 HTTP，常在个位数毫秒）**几乎必然早于**布局
    //    （下一个渲染帧，~16ms）到达。
    //    此时 `width == 0` ⇒ 可用区退化成空/负，且 `setVisibleRegion` 会算出一个**无意义的 zoom**
    //    被回读进 `_routeFitZoom`——而 `zoomLevel` 绑定一旦看到 `_routeFitZoom > 0` 就**永久接管**，
    //    **没有任何重试路径**，地图就此停在错的比例尺上（用户报障「没有自动缩放显示所有航线」）。
    //    ⇒ 数据回来只**置标志**，真正套视野等 `opsMap.width > 0` 时由 `onWidthChanged` 执行。
    property bool  _routeFitPending: false
    // 选中任务对应的**真实载具**（报文源），直接喂给原版姿态仪/罗盘——`Vehicle` 继承
    // `VehicleFactGroup`（`Vehicle.h:86`），故 `vehicle.roll` / `.heading` / `.groundSpeed` /
    // `.gps.courseOverGround` 这些 Fact 在 QML 里天然可用，**不需要**再拿 REST 遥测伪造一个
    // `{rawValue}` 形的 mock 对象。载具为 null 时两个组件按 QGC 原生行为显示 0 / "OFF"。
    // ‼️ 与下面两处 marker（站点、L3）**同构**的坑，三条缺一不可：
    //    · `vehicles` 必须在**绑定表达式里**读一次当实参传进去（`.pragma library` 里函数体读
    //      属性**不注册绑定依赖**，见 `OpsCommon.js` 头部）；
    //    · `vs.count` 那一读是**依赖注册**不是短路优化：`vehicles` 在 `MultiVehicleManager.h:22`
    //      上是 `CONSTANT`，只读它这个绑定**永不重估** ⇒ 载具建链后仪表永远找不到 Vehicle，
    //      而界面看起来完全正常（显示 0 / "OFF"，与"没数据"无从区分）。
    readonly property var _selectedVehicle: {
        var vs = QGroundControl.multiVehicleManager.vehicles
        if (!vs || vs.count === 0) return null
        return OpsCommon.matchDeviceToVehicle(_selectedTask(), vs)
    }
    // 选中载具的报文侧判定量。**必须是属性**（在 QML 表达式里读 `vehicle.xxx`），不能把读取
    // 挪进 `OpsCommon.*` 的函数体——`.pragma library` 不注册依赖，状态字/状态色会永远停在
    // 第一帧而**不报任何错**（同 `TaskListPanel` 的 `_vtolFwd`/`_onGround`）。
    readonly property bool _selVtolFwd:  OpsCommon.isCruising(_selectedVehicle ? _selectedVehicle.vtolInFwdFlight : undefined)
    readonly property bool _selOnGround: OpsCommon.isLandedOnGround(_selectedVehicle ? _selectedVehicle.flying : undefined)

    // 超时/剩余秒阈值（与后端 OPS_HANDOVER_TIMEOUT 联动；显示用）
    readonly property int _handoverTimeoutSec: 30
    // 「实时遥测」窗口已随 2026-09-27 改报文源而**取消**：原判据是 `latest.timestamp` 距
    // `_now` ≤15s（数据库落库时间），现在直接问 QGC「这架载具还在不在模型里」——
    // `VehicleLinkManager` 心跳超时 3.5s 就把它摘掉，比 15s 窗口更及时，也不再有
    // 「飞机掉线而库里那行还留着 ⇒ 继续报在线」的滞后。见 `OpsCommon.hasLiveTelemetry`。

    //-------------------------------------------------------------------------
    // 轮询：2s 数据 + 1s 时钟（驱动剩余秒/超时红闪）
    //-------------------------------------------------------------------------
    Timer {
        id: pollTimer
        interval: 2000; repeat: true
        // 门控：仅本视图可见（MainWindow.showOpsView/hideOpsView 切换）且已登录时轮询，
        // 避免切走视图/登出后仍在后台拉接口。
        running: opsShell.visible && AuthController.loggedIn
        onTriggered: _poll()
    }
    Timer {
        interval: 1000; repeat: true
        running: opsShell.visible && AuthController.loggedIn
        onTriggered: _now = Date.now()
    }
    // ① 失败后的重试（§7.2：自动重试 3 次、间隔 2s）。一次性，由 `_fetchMyRoutes` 重启。
    Timer {
        id: routeRetryTimer
        interval: 2000; repeat: false
        onTriggered: _fetchMyRoutes(function(ok) {
            // ‼️ 收尾必须走 `_onRoutesReady()`。这条路原先自己写了一遍收尾序列，且**漏了
            //    `_requestRoutesFit()`** ⇒「登录时 ① 抖了一次、重试成功」的结果是：右栏有数据、
            //    地图却停在 `flightMapInitialZoom`(17) 俯视**出厂默认的苏黎世**，一条航线都看不到。
            //    而"① 失败一次"正是这个重试机制**唯一**的存在理由，所以这不是边角情形。
            if (ok) _fetchMyRouteWaypoints(function() { _onRoutesReady() })
        })
    }

    // §7.2 首拉：`visible` 变 true 时**立即**跑一次，不等 Timer 满 2s。
    onVisibleChanged: if (visible && AuthController.loggedIn) _bootstrap()
    // 退出登录清空航线缓存（§2.2）。**不在这里重拉**——重新登录会让本项重新可见，走 `onVisibleChanged`。
    Connections {
        target: AuthController
        function onLoggedInChanged() {
            if (!AuthController.loggedIn) {
                opsShell._routeCache = ({}); opsShell._routeOrder = []
                opsShell._routeTasks = [];   opsShell._routeDevices = []
                opsShell._routeCacheReady = false; opsShell._selectedRouteId = null
                opsShell._routeLoadError = "";     opsShell._routeTasksStale = false
                // 几何与两个内容指纹一并清空：留着旧指纹会让下次登录的**第一发** ③ 被
                // "内容没变"误判成空转（`_routeTasks` 还停在登出时置的 `[]`，界面空白到第二发）。
                opsShell._routeGeom = [];          opsShell._routeGeomKey = ""
                opsShell._routeTasksJson = "";     opsShell._routeDevicesJson = ""
                // 站点视图那一份（`_tasks` 系列）同样要清（2026-11-01 审查补）。
                // 原来只清了监控员视图的四个字段，于是「A 站账号登出 → B 站账号登录」时，
                // B 的第一轮 overview 到达之前，界面上一直是 **A 站的任务与飞机**：
                //   · `_tasksJson` 不清 ⇒ `_tasks` 刚被置空、指纹却还是上一个会话的；若新会话
                //     首发的载荷与它**逐字相同**，守卫会跳过赋值 ⇒ `_tasks` 停在 `[]`，直到
                //     载荷再变一次——界面空着，且没有任何提示（没有错误、没有日志）；
                //   · `_taskGeom` 不清 ⇒ **地图上的旧航线照画**（L1 的 model 就是它），
                //     而且它是 `_requestRoutesFit()` 的取景依据 ⇒ 视野套在别人的站上；
                //   · `_siteDeviceIdsKey` 不清 ⇒ B 的第一轮 diff 以 A 的飞机集合为 prev，
                //     会对着从未属于 B 的 deviceID 走一遍释出分支（见该属性的声明）。
                // `_overviewError`/`_overviewUpdatedAt` 一并清：否则上一个会话的故障提示条
                // 会跨账号挂着，且"更新于"是**别人的**时间。
                opsShell._tasks = [];              opsShell._tasksJson = ""
                opsShell._taskGeom = [];           opsShell._taskGeomKey = ""
                opsShell._siteDeviceIdsKey = ""
                opsShell._overviewError = "";      opsShell._overviewUpdatedAt = null
                // 视野状态一并清空。‼️ `_mapManualCenter` 必须清——它**优先级高于** `_routeFitCenter`
                // （见 `center` 绑定），一旦在上一个会话里被平移/点选置上而这里不清，下次登录
                // `_fitRoutesToViewport()` 把 **zoom 套对了、中心却被旧的手动位置压住** ⇒ 航线在
                // 视野外 ⇒ 屏幕上什么都没有，且不报错、日志无声。
                opsShell._mapManualCenter = null;  opsShell._mapFollowFirst = true
                opsShell._routeFitCenter = null;   opsShell._routeFitZoom = 0
                opsShell._routeFitPending = false
                // 本站坐标一并清：它是套视野的中心锚点，且在 `center` 的兜底链里**排在
                // `_routeFitCenter` 之后**（见 `center` 绑定）。留着上一个站点的坐标，会让下一个
                // 账号登录的瞬间把地图摆在**别人的站点**上，直到自己的坐标回来才纠正——
                // 画面跳一下，且跳的方向是错的。
                // ⚠️ `_mySiteId` 不用清：它是 `AuthController.siteId` 的**绑定**，登出自动失效。
                opsShell._mySiteCoord = null
                // ‼️ `_bootstrapping` 也必须清。它的复位只写在 `_bootstrap()` 自己的回调里，
                //    而首拉的 ① 是**可以整个回调都到不了**的（② 的重试余额用尽时提前 return、
                //    `_send` 在地址未配置时静默 return、登出发生在请求在途时）。
                //    一旦卡在 true，`_bootstrap()` 从此被 `if (_bootstrapping) return` 挡死，
                //    登出再登录也不恢复 ⇒ 右栏上段永久「航线加载中…」。
                opsShell._bootstrapping = false
            }
        }
    }

    //-------------------------------------------------------------------------
    // 网络层：XHR + Bearer（仿 PlanUploader 的 Bearer 鉴权方式）
    //-------------------------------------------------------------------------
    function _send(method, path, body, onDone) {
        if (_apiBase === "") {
            console.warn("OpsView: gcs_server 地址未配置")
            // ‼️ **必须**回调 `onDone`（状态码 0 = 根本没发出去）。静默 `return` 会让调用方的
            //    "失败"分支永不执行：`_fetchMyRoutes` 的重试计数不递减、错误条不置，
            //    而 `_bootstrap` 的 `_bootstrapping` 只在自己的回调里复位
            //    ⇒ 右栏上段**永久**停在「航线加载中…」，零提示、零日志，只能重启。
            if (onDone) onDone(0, null)
            return
        }
        var xhr = new XMLHttpRequest()
        xhr.open(method, _apiBase + path)
        xhr.setRequestHeader("Content-Type", "application/json")
        xhr.setRequestHeader("Authorization", "Bearer " + AuthController.authToken())
        xhr.onreadystatechange = function() {
            if (xhr.readyState === XMLHttpRequest.DONE) {
                var data = null
                if (xhr.responseText && xhr.responseText.length) {
                    try { data = JSON.parse(xhr.responseText) } catch (e) { console.warn("OpsView 响应非 JSON:", xhr.responseText) }
                }
                onDone(xhr.status, data)
            }
        }
        xhr.send(body ? JSON.stringify(body) : null)
    }
    function _get(path, onDone) { _send("GET", path, null, onDone) }
    function _post(path, body, onDone) { _send("POST", path, body, onDone) }

    /// 从 `_tasks` 抽出地图航线要用的**纯几何**（任务身份 + 航点）。遥测不进指纹。
    /// ‼️ 这是 `_tasks` 之上的**第二层**守卫，两层管的不是一回事：
    ///    · `_tasksJson`（`_fetchOverview` 里）吃掉"整条载荷都没变"的空转，护的是 marker + 列表；
    ///    · 本函数吃掉"航点没变、只是任务状态变了"，护的是**航线**——否则状态一变就白重建一次。
    /// ⚠️ 指纹**不能**用 `JSON.stringify(g, ["task_id","waypoints"])` 那种 replacer 数组：
    ///    它会把**嵌套**对象的键也一并过滤掉 ⇒ 航点内容被排除在指纹外 ⇒ **航点变了却不重绘**。
    ///    （同 `_rebuildRouteGeom` 的既有教训，那边踩过一次。）
    /// 返回**几何是否真的变了**（`true` = 换了数组身份）。调用方据它决定要不要重套视野：
    /// 业务状态变化只改非几何字段、不动 `waypoints` ⇒ 指纹不变 ⇒ **不抢用户视野**。
    function _rebuildTaskGeom() {
        var g = []
        for (var i = 0; i < _tasks.length; i++) {
            var t = _tasks[i]
            g.push({
                task_id:   t.task_id,
                route_id:  t.route_id,
                waypoints: Array.isArray(t.waypoints) ? t.waypoints : []
            })
        }
        var key = JSON.stringify(g)
        if (key === _taskGeomKey) return false
        _taskGeomKey = key
        _taskGeom    = g
        return true
    }

    //---- 签出释出 ----

    /// 释出一架已签出的飞机：交还本端关于它的**全部**本地状态。
    /// - C++ 侧五件套（登记集合 / 密钥 / 上下行水位 / 上行权 / per-device 表）见
    ///   `CryptoController::releaseDevice` 的注释——那里写了"为什么删密钥与清水位必须同批"
    ///   这条因果链，以及"为什么光清表不够、还要挡住残余报文把它重建回来"。
    /// - QML 侧清掉它的**历史轨迹**。`TrajectoryPoints` 是纯内存、与那条加密链路同生命周期，
    ///   飞机走了它的线就该消失（用户报障的「黄箭头没了、红轨迹照跑」正是这两者不同步）。
    ///   ⚠️ 轨迹层是 `MapItemView` 直接吃 `multiVehicleManager.vehicles`，`clear()` 会发
    ///   `pointsCleared`，那层委托里已有处理器清 `path`（见 L3 上方注释），此处不必碰图层。
    ///   ⚠️ 找不到载具（已经断了 3.5s 被摘掉）就不清——那种情况下轨迹线也随之消失了，
    ///   没有任何东西需要擦。
    /// - QGC 侧**干净断开**：把载具对象本身销掉（2026-10-06 补）。
    ///   ‼️ 为什么必须销：控制权交出去了，本端却还挂着一个"活跃载具"——`releaseDevice` 删掉
    ///   密钥后，`MAVLinkProtocol.cc` 把该机的加密帧一律丢弃（`no key for device ...
    ///   dropping encrypted frame`）⇒ 3500ms 收不到心跳 ⇒ `_commLostCheck` 置
    ///   `_communicationLost = true` ⇒ 按钮栏**同时**冒出「通信丢失」红块与「断开」按钮
    ///   （同一个变量驱动的两处）。那两处提示是**误导**的：链路本来就该断，不是出了故障。
    ///   ⚠️ 默认路径**不会**自动销载具：`Vehicle::_autoDisconnect` 默认 false（全仓只有
    ///   `FirmwareUpgrade.qml` 置 true）⇒ 收不到心跳时只置标志、不调 `closeVehicle()`。
    ///   所以这一句必须在这里显式做。
    ///   ⚠️ 销载具**不会**被 mavp2p 转来的残余帧重建。残余帧有两条，两条都堵着：
    ///     · **加密帧**（建链过的那架随后发的）：密钥已删 ⇒ `MAVLinkProtocol::_processEncryptedFrame`
    ///       在 `keyForDevice` 处打 `no key for device ... dropping encrypted frame` 并丢弃
    ///       ⇒ 没有 HEARTBEAT 上浮到 `MultiVehicleManager`。
    ///     · **明文待命心跳**（msgID=0 且 payload block < 28，规范 §2.2）：`MAVLinkProtocol.cc`
    ///       那条分支的**第一句**就是接收权限闸 `isDeviceAuthorized`（2026-11-10）：
    ///       签出后 `releaseDevice` 已把它从 `_linkedDevices` / `_monitorDevices` 摘净并记入
    ///       `_releasedDevices`，而该集合在权限闸里**优先于任何授权证据** ⇒ 帧在任何状态
    ///       写入之前就被丢弃：不学 sysid 映射、不记收帧时间戳、不拉密钥、不建 Vehicle。
    ///       这是比旧的"被动取密钥合取闸 + 建链闸"更早的一道：合取闸将来被改动，残余帧
    ///       也到不了它。（闸要保的就是这个：不挡的话残余帧会把刚清掉的映射与收帧记录
    ///       逐帧写回。）
    ///   ⚠️ **例外**（刻意留的，不是漏洞）：本端若**同时**是这架飞机的监控员，则
    ///   `setMonitorDevices` 会把该 id 纳入名册并**撤销它的 `_releasedDevices` 记号**
    ///   ⇒ 权限闸恢复放行 ⇒ 载具会被重新建出来。那是**正当**的：监控员名册是**航线名册**
    ///   投影、与"场地签出"正交，本端确实需要收它的遥测。判据是「谁在收」，不是「帧从哪来」。
    ///   ⚠️ UDP link 本身会在 1s 内被 `LinkManager::_addUDPAutoConnectLink()` 重建，
    ///   但那只是个空链接对象，不产生载具。
    ///   ⚠️ 销载具会走 `PlanMasterController` / `MissionController` 的 `_managerVehicle`
    ///   生命周期，而 `OpsRouteSync.qml` 那个裸 controller 从不调 `start()`、收不到
    ///   `activeVehicleChanged` ⇒ 悬垂。本行依赖 2026-10-06 那处悬垂崩溃已修（QPointer 化 +
    ///   读点回落）——那笔改动与本次同批，必须在场。
    function _releaseSiteDevice(deviceID) {
        cryptoController.releaseDevice(deviceID)
        var v = OpsCommon.matchDeviceToVehicle({ device_id: deviceID },
                                               QGroundControl.multiVehicleManager.vehicles)
        if (!v) return
        // 先清轨迹（趁载具还在）。销掉之后这一层随委托一起销毁，但显式清一次让回收路径单向。
        if (v.trajectoryPoints) v.trajectoryPoints.clear()
        // 再销载具：链路摘除 + 命令处理停止 + `allLinksRemoved` → `_deleteVehiclePhase1`
        // → 20ms 后 `_deleteVehiclePhase2` → `deleteLater()`。
        // ⚠️ 异步：本函数返回时载具还在，20ms 后才真的销毁。
        v.closeVehicle()
    }

    /// 接手一架飞机：把它的 deviceID 推入 C++ 侧的登记集合，并（在本地尚无密钥时）
    /// 让它去 gcs_server 取那一个密钥。
    /// ‼️ 与 `_releaseSiteDevice` 是**同一对操作的两半**，必须同时在场：只释不加 ⇒
    ///    登录响应已不再下发 `devices`（规范 §2.7.2 c）之后，站点操作员**彻底建不了链**。
    /// ⚠️ `addLinkedDevice` 必须是 `Q_INVOKABLE`（`CryptoController.h` 里已注明原因）：
    ///    普通成员函数在 QML 里是**运行时** `TypeError`，Qt 构建不会报。
    /// ⚠️ 它只做「推入集合 + 按需取密钥」。**取不取得到密钥**由服务端的可接引范围闸决定
    ///    （§2.7.2 d）——这一层客户端不判第二遍。
    /// ‼️ 但「取到密钥」**不等于**「可以握手」：可接引范围 = 出站 ∪ **进站** ⇒ 终点站照样
    ///    拿得到密钥。握手权是**另一维**（起/终维），由 `_fetchOverview` 每轮调
    ///    `setInitiatorDevices` 给出——客户端**要**判第二遍，只是判的不是范围。
    function _adoptSiteDevice(deviceID) {
        cryptoController.addLinkedDevice(deviceID)
    }

    //---- 接口封装 ----
    /// `onDone`（可选）：本次响应**成功且已走完全部赋值**之后回调一次 —— 唯一使用者是
    /// `_markGoneConfirmHandover` 的**定向刷新**（"task 数据一到就结算，不等下一轮 2s"）。
    /// ‼️ 失败路径（非 200 / 非数组）**不调**：宁可让兜底慢一轮，也**不要**拿一份残留数据
    ///    去判"交接为什么消失"（回航会被误报成取消，见那个函数的注释）。
    /// 省略时行为与从前**逐字相同**（`_poll` 就不传）。
    function _fetchOverview(onDone) {
        _get("/api/snapshot/ops/overview?view=" + opsShell.overviewView, function(status, data) {
            if (status !== 200 || !Array.isArray(data)) {
                // 2026-10-24：日志补上 view 与响应体。原先行里只有状态码，无法区分
                // `view=site` / `view=route`，也看不到服务端 500 的原因（gin 把 error 放在 body）。
                // ⚠️ 本行只改诊断，不改变失败路径：仍然整轮 return，保留上一份名册。
                console.warn("OpsView overview", opsShell.overviewView, status,
                             data === null || data === undefined ? "" : JSON.stringify(data))
                // ‼️ 2026-11-01：**不能只打日志**。这条是站点视图的唯一数据源，失败时下面
                //    整段不执行 ⇒ 界面安静地停在上一份名册上（见 `_overviewError` 声明）。
                //    与上面那行 warn 是**两件事**：日志给现场，这个属性给用户。
                //    取 `data.error`（gin 的 503/500 都把它放在 body 里）；拿不到就报状态码，
                //    宁可说"HTTP 500"也不要编一个具体原因。
                _overviewError = (data && data.error)
                                 ? String(data.error)
                                 : qsTr("站点数据加载失败（HTTP %1）").arg(status)
                return
            }
            _overviewError = ""
            _overviewUpdatedAt = new Date()
            //---- 签出释出（站点视图专属）----
            // 判据：一架飞机的 device_id 在**本轮**列表里消失了。见 `_siteDeviceIdsKey` 的声明
            // （初值与空集合同形 ⇒ 空数组的异常响应不会释放整站）。
            // ⚠️ 这段刻意放在 `_tasksJson` 指纹**之外**：那一层判"要不要重建 marker/列表"，
            //    本层判"有没有飞机走了"，两者判据不同——塞进指纹里会让"只有遥测在动"的轮次
            //    跳过释出检查（当轮无害，但两件事的语义就串了）。
            // ⚠️ 释出的时机就是"离开站点任务列表"，而这**只发生在监控员 ACCEPT 移交之后**
            //    （`view=site` 的可见性判据，见 ops-view-visibility-two-branches）⇒ 这是本端
            //    能观测到的**确证**签出；PENDING 挂着还没被接受时，飞机还在本站待命，
            //    那时不该动它的密钥与水位。
            // 号段过滤（协议 §1.3/§1.4）：GCS 段（< 10000000）、bit24 置位、非整数/非数字
            // 一律丢弃，每个脏值只告警一次（`OpsCommon.overviewDeviceIds`）。
            // 这条路是 `_linkedDevices` 的唯一 gcs_server 来源；本端名册与监控员视图是
            // **二选一**（`CryptoController._manifestLocked` 读 `_monitorDevices` 或
            // `_linkedDevices`，不是并集）⇒ 站点视图下这一份就是**整份**登记集合。
            // 本版 mavp2p 会在 80005 payload 侧丢弃脏 ID 并打 `rejected=...`（旧版会建幽灵配对），
            // 但 QGC 这层仍是第一道：脏值还会污染取密钥与建链判据，且 mavp2p 不给回执。
            var _ovIds = OpsCommon.overviewDeviceIds(data)
            // ‼️ 异常闸：响应**有行但一个合法 ID 都没有**时，不更新 key。
            //    否则 `_ovKey` 变成空串，下面的 diff 会把它读成"整站飞机全部离开"，
            //    一次性释出所有密钥与水位（数据源异常 ≠ 签出）。保留上一份名册、本轮不 diff。
            //    判据是 `OpsCommon.deviceRowsAreAnomalous`（三处推送共用，见其头注）。
            var _ovAnomaly = OpsCommon.deviceRowsAreAnomalous(data)
            if (_ovAnomaly) OpsCommon.warnDeviceIdAnomaly(data.length)
            // 排序只为让 key 稳定：同一集合无论按什么顺序到达，都不必每轮进 if 块重建 `now`。
            // ⚠️ 它**不是**"防止误释出"的那一层——防误释出靠下面 `_ovNow` 的集合查表
            //    （node 探针实测：去掉排序，17 格场景一格都不变红）。删掉只损失一点每轮
            //    开销，但别把它当成正确性判据去加固，也别以为有它就万事大吉。
            _ovIds.sort(function(a, b) { return a - b })
            var _ovKey = _ovAnomaly ? _siteDeviceIdsKey : _ovIds.join(",")
            if (_ovKey !== _siteDeviceIdsKey) {
                var _ovPrev = _siteDeviceIdsKey.length ? _siteDeviceIdsKey.split(",") : []
                _siteDeviceIdsKey = _ovKey
                // 只有站点视图释出：监控员视图此时正**接手**这架飞机（它的清单会由
                // `routeTasksUpdated` 整份重推），对它做释出会把刚接上的链路打掉。
                if (!routeLayersEnabled) {
                    var _ovNow = {}
                    for (var _ni = 0; _ni < _ovIds.length; _ni++) _ovNow[_ovIds[_ni]] = true
                    for (var _pi = 0; _pi < _ovPrev.length; _pi++) {
                        var _ovGone = Number(_ovPrev[_pi])
                        if (!(_ovGone > 0) || _ovNow[_ovGone]) continue
                        opsShell._releaseSiteDevice(_ovGone)
                    }
                    //---- 接手（与上面的释出**对称**，同用 `!routeLayersEnabled` 闸）----
                    // 判据：一个 device_id 在**本轮**列表里新出现。
                    // ‼️ 与释出共用同一个 diff 块是有意的——清单的「加」与「减」是同一件事的
                    //    两半，分成两处判据必然漂移。**不要**另起 `onPolled` 处理器或新信号。
                    // ⚠️ 闸的理由与释出侧不同、但同样必要：监控员视图走的是 `setMonitorDevices`
                    //    那条通道（`_monitorDevices`），与站点侧 `_linkedDevices` **互斥**
                    //    ⇒ 往 `_linkedDevices` 里塞会让两条通道互相污染。
                    //    ‼️ 旧注释在此写「监控员视图不建链（responsibleParty=false）」——
                    //    该结论自 2026-10-06 起已失效（见 `CryptoController.cc` 同处注释）：
                    //    监控员是有资格的责任方，持有指令权时确实建链（走的是 initiator 名单，
                    //    不是本处这两条推送）。
                    // ⚠️ `_ovPrev` 初值是空数组（`_siteDeviceIdsKey` 初值空串 ⇒ `"" .length` 为 0）
                    //    ⇒ **首轮所有 ID 都算"新出现"**，一次性全推。这正是首拉该做的事，与
                    //    `_siteDeviceIdsKey` 声明里"空数组的异常响应不会释放整站"不冲突：
                    //    那条管的是**释放**，这里是**接手**，方向相反。
                    var _ovBefore = {}
                    for (var _bi = 0; _bi < _ovPrev.length; _bi++) _ovBefore[Number(_ovPrev[_bi])] = true
                    for (var _ai = 0; _ai < _ovIds.length; _ai++) {
                        var _ovNew = Number(_ovIds[_ai])
                        if (!(_ovNew > 0) || _ovBefore[_ovNew]) continue
                        opsShell._adoptSiteDevice(_ovNew)
                    }
                }
            }
            //---- 起/终维（2026-10-04 裁定；2026-10-06 扩到三档）----
            // 用户 2026-10-04 裁定逐字：「一架尚未连入网络的无人机（刚开机）只有在一个飞行任务
            // 的起飞点所在站点的 qgc 才会与之握手」。用户 2026-10-06 补齐另一半：接引方 =
            // **当前持有指令权的那一方** ⇒ 按责任链四段在 起飞站 → 航线监控员 → 降落站 之间流转。
            // 本端把「本端此刻是哪些飞机的责任方」整份推给 C++ 侧；
            // `CryptoController::beginLinking` 只对名单内的飞机开闸。
            // ⚠️ 为什么不能只靠服务端的可接引范围闸：范围 = 出站 ∪ **进站** ⇒ 终点站同样
            //    拿得到密钥 ⇒ 它会与飞机握手并占住单槽，把当时**真正**该说话的那一方挤掉
            //    （规范 §3.1：同一 deviceID 指令方向同一时刻只有一个发送端）。
            // ‼️ 必须**每轮**推、且是**整份替换**，不能塞进上面那个
            //    `_ovKey !== _siteDeviceIdsKey` diff 块：`checkout_state` 与 `landing_accepted`
            //    都能在行的集合**完全不变**时翻转（同站起降最典型：行一直由进站支留着，而责任方
            //    在起飞站与降落站之间转了两次），那种变化不会让 key 变动。整份替换同时覆盖
            //    "某架被移出名单"——C++ 侧会因此当场让出上行权。
            // ⚠️ 监控员那一侧走的是**同一个** `_initiatorDevices` 集合、**不是**第二条通道：
            //    由 `RomView._pushInitiatorDevices` 用 `OpsCommon.initiatorDeviceIds` 推。
            //    两个视图各自整份替换自己的那一份（同一时刻只有一个视图在跑）。
            // ⚠️ 无站点身份（平台级账号 / `role_sites` 为空）时**不推**，而不是推空集：
            //    「没推过」在 C++ 侧退回旧形态，「推了空集」是"本端此刻不持有任何一架的指令权"
            //    ⇒ 全拒。两者的建链答案相反。口径同 `_fetchMySite` 的 `if (!(sid > 0)) return false`。
            // ‼️ `_ovAnomaly` 时同样不推：那一轮的 `data` 有行但全部非法 ⇒ `_initIds` 必为空，
            //    推空集等于宣称「本端此刻不持有任何一架的指令权」会全拒建链。口径与
            //    「无站点身份时不推」相同：数据源异常 ≠ 责任方消失。
            var _mySid = Number(_mySiteId)
            if (!routeLayersEnabled && _mySid > 0 && !_ovAnomaly) {
                var _initIds = []
                // 引入权名单：与指令权**同步整份替换**（两维取自同一份行快照，分两次读会让
                // 两者落在不同轮次上）。判据见 `OpsCommon.siteMayIntroduce` 头注。
                var _introIds = []
                for (var _ri = 0; _ri < data.length; _ri++) {
                    var _rrow = data[_ri]
                    if (!_rrow) continue
                    var _rdid = Number(_rrow.device_id)
                    // 与上面登记集合**同一判据**（`isValidAircraftDeviceId`）：非法 ID 不进建链名单。
                    // 告警已由 `overviewDeviceIds` 按值打过一次，这里不再重复。
                    if (!OpsCommon.isValidAircraftDeviceId(_rdid)) continue
                    // ‼️ 引入权是**另一维**：只含起飞档，不含降落档。降落站签入后虽有指令权，
                    //    但飞机不在本场机位，PX4 待命时不得由它建链（用户 2026-11-10 裁定）。
                    if (OpsCommon.siteMayIntroduce(_rrow, _mySid)) _introIds.push(_rdid)
                    // 判据 = `OpsCommon.siteHoldsControl`（纯函数、有单测，**唯一**判据点）：
                    //   起飞档 `takeoff_site_id == 本端 ∧ checkout_state !== "ACCEPTED"`
                    //   降落档 `landing_site_id == 本端 ∧ landing_accepted`
                    // 两档互斥（同一真值轴上的三段之一），理由与「为什么站点字段与状态位缺一不可」
                    // 见该函数头注。规范口径 = §2.7.2 h。
                    //
                    // ‼️ **不要**改用 `OpsCommon.isOutbound` / `isInbound`：那两者判的是「本端该不该
                    //    管它」（**可接引范围**那一维），含任务状态条件；本处判的是**责任方**维。
                    //    两维正交，混用会把「拿得到密钥」当成「可以说话」。
                    //
                    // ⚠️ 服务端行集**仍是一道上游闸**，但它与责任方维**方向一致、不冲突**：
                    //    `siteScopeWhere` 的出站支含 `NOT EXISTS(…phase_to='ROUTE' AND status='ACCEPTED')`
                    //    ⇒ 跨站航班 ROUTE `ACCEPTED` 之后起飞站的行**整条消失**（范围维的正常收窄：
                    //    本端不该再管它了），自然掉出 `_initIds`。
                    //    **同站起降是例外**：行由进站支（`landing_site_id ∈ 本端`）留住，起飞站在整个
                    //    监控员阶段**仍在 `data` 里** ⇒ 此时正是靠本处的状态位把起飞档关掉；同理
                    //    飞机落回本站时也靠它把降落档打开。少了状态位这一半，同站起降必两端同时上行。
                    if (!OpsCommon.siteHoldsControl(_rrow, _mySid)) continue
                    _initIds.push(_rdid)
                }
                cryptoController.setInitiatorDevices(_initIds)
                cryptoController.setIntroducerDevices(_introIds)
            }
            // ‼️ **内容没变就不要重新赋值**（理由同 `_fetchRouteTasks`）。`property var` 一旦换身份，
            //    吃 `_tasks` 的 `MapItemView`（飞机 marker）与右栏列表都会销毁重建全部委托。
            //    实测（改动前）：载荷**逐字节相同**时，4 条航线仍每轮新建 4 个，累计 4→8→12→… 无休止。
            //    判据取 delegate 自身的 `Component.onCompleted/onDestruction` 计数，**不是对象指针**
            //    ——销毁后新建可能拿到同一块地址，指针相同会假绿。
            //    ✅ 2026-12-03 起后台响应**不再携带 `latest` 遥测副本**（遥测只认 MAVLink 报文）
            //       ⇒ 这一层现在能吃掉全部"内容没变"的空转；航线的空转另由
            //       `_rebuildTaskGeom()` 按**几何指纹**挡——两层各管一件事，都要。
            var json = JSON.stringify(data)
            if (json !== _tasksJson) {
                _tasksJson = json
                _tasks     = data
                // ‼️ 几何**真的变了**才重套视野（返回 false = 只是遥测在动，飞机位置变了而航点没变）。
                //    站点视图每 2s 轮询一次，若无条件重套，`_applyBounds` 里的 `_mapManualCenter = null`
                //    会**每 2 秒抢走用户的地图视野**——用户永远没法把地图拖到别处看。
                //    这与 `refreshRoutes` 的既有语义一致：「只在航线集合真的变了时重置视野」。
                if (_rebuildTaskGeom() && !routeLayersEnabled) _requestRoutesFit()
            }
            // 本站站点 id 由 AuthController.siteId（登录 role_sites 单值）提供，不再从任务 data[i].site_id 反推。
        })
    }

    /// 本站站点坐标（`GET /api/snapshot/sites/:id`）。**站点视图套视野的中心锚点**，只取一次。
    /// ‼️ 站点表本身不存坐标（见 `_mySiteCoord` 声明处），坐标由后端 JOIN 航点后下发。
    /// ‼️ 读**快照**而不是实时（用户 2026-11-01）：「站点坐标也要读快照，如果站点坐标实时
    ///    位置改变，视野就没有意义了」。同一张地图上的航线几何取自快照，圆心若读实时，
    ///    当天改了站点绑定的航点就会出现「圈住的东西与画出来的东西不是一套」。
    ///    该端点 fail-closed（503/404），**不回退实时**，也不存在实时旁路。
    /// ⚠️ 拿不到时**保持 `null` 并照常套视野**——退化路径是"居包围盒中心"（`_applyBounds` 的
    ///    `centerOn` 缺省行为），与监控员视图逐字一致。快照不可用 / 站点当天新建（不在快照里）
    ///    走的也是这条退化路径。**不要**在这里 `return` 掉整个套视野：
    ///    那会让"本站没挂航点"变成一个空白地图，而它本该只是一个不那么理想的视野。
    function _fetchMySite() {
        var sid = Number(_mySiteId)
        // 无站点身份（平台级账号 / role_sites 为空）⇒ 不请求。`/api/snapshot/sites/0` 会 400，
        // 而在控制台里打一行无意义的 warning 只会让真正的故障更难看见。
        if (!(sid > 0)) return false
        _get("/api/snapshot/sites/" + sid, function(status, data) {
            if (status !== 200 || !data) { console.warn("OpsView 本站站点（快照）", status); return }
            var la = Number(data.lat), lo = Number(data.lon)
            // 口径与 `OpsCommon.isValidWaypoint` **逐字一致**：两轴有限，且**任一轴为 0 即无效**。
            // 后端对没挂航点的站点给的是 `COALESCE(w.lat, 0)` ⇒ 正好是 0，被这里挡住 ✓。
            if (!OpsCommon.isValidWaypoint(la, lo)) return
            _mySiteCoord = QtPositioning.coordinate(la, lo)
            // 坐标是套视野的**输入**（`centerOn`），可能比首帧晚到 ⇒ 到了要重套一次。
            // ‼️ 只在**站点视图**重套：监控员视图的视野与本站坐标无关，重套会平白抢走用户
            //    正在看的局部（`_applyBounds` 会清 `_mapManualCenter`）。
            // ‼️ 一条航线都没有时不套：`routeBounds` 会返回 null、套不出东西，此时地图中心
            //    由 `center` 绑定链里的 `_mySiteCoord` 兜底给出（那条路不需要套视野）。
            if (!routeLayersEnabled && _taskGeom.length > 0) _requestRoutesFit()
            // ‼️ 放在回调的**最末尾** —— 定向刷新要的是"赋值全部走完"的这一刻。
            //    上方指纹守卫没赋值时（内容与上轮逐字相同）回调同样是**正确**的：那种情况下
            //    判因依据本身没变，用哪一份都一样。
            // ⚠️ `qmllint` 会对**这一行**报 2 条 `Unqualified access`，是**静态分析误报**、
            //    不是真问题：逐字节相同的写法在 `_fetchRouteTasks` 的收尾处、以及既有的
            //    `_fetchMyRoutes` 里**都不报**（同一文本换个位置结果就不同）；且离屏夹具实测
            //    "具名方法 + 参数 + 深嵌套匿名回调里引用它"在 Qt 运行时照常解析（JS 的函数
            //    参数就是局部绑定）。**别为了消这两条告警去改写法。**
            if (onDone) onDone()
        })
        return true
    }

    /// 圆心处**每像素多少米**（返回 `NaN` = 地图未就绪 / 该坐标投影不出来）。
    /// 给机位范围圈的「最小可见尺寸」把像素下限换算成米用。
    ///
    /// ‼️ `zoom`/`ready`/`w`/`h` 四个参数**存在的唯一理由是让调用点的绑定注册依赖**：
    ///    QML 里**方法调用不注册绑定依赖**，函数体内读属性一律不算数（本文件头与
    ///    `OpsCommon.js` 头部（`.pragma library` 那段）都有记录，`rightPanelWidth` 那条链
    ///    就是靠实参传递绕开的）。
    ///    所以依赖必须由调用方在**实参位置**读完再传进来——把 `opsMap.zoomLevel` 从
    ///    实参里删掉，圆圈就再也不会随缩放更新，而且**不会报任何错**。
    ///
    /// ⚠️ 用「圆心右移 1 像素再量距离」而不是自己按 zoom 推公式：实际投影由地图插件决定
    ///    （`FlightMap` 的插件是可换的），推公式会和真实渲染对不上。
    function _metersPerPixelAt(coord, zoom, ready, w, h) {
        if (!coord || !ready || !(w > 0) || !(h > 0)) return NaN
        // `zoom` 不参与换算，只用来注册依赖（见上）。恒假判断会让人以为漏传了参数，
        // 这里用一个**语义上也成立**的检查：zoom 不是有限数说明地图状态本身就不正常。
        if (!isFinite(Number(zoom))) return NaN
        var p = opsMap.fromCoordinate(coord, false)
        if (!p || !isFinite(p.x) || !isFinite(p.y)) return NaN
        var right = opsMap.toCoordinate(Qt.point(p.x + 1, p.y), false)
        if (!right || !right.isValid) return NaN
        return coord.distanceTo(right)
    }

    function _fetchPending() {
        _get("/api/handovers/pending", function(status, data) {
            if (status !== 200 || !Array.isArray(data)) { console.warn("OpsView pending", status); return }
            _pending = data
            var map = {}
            for (var i = 0; i < data.length; i++) map[data[i].task_id] = data[i]
            _handoverById = map
            // ‼️ 三步的顺序不能改：
            //    ① 先**结算上一轮**挂起的那条（此刻 task 数据已齐，见 `_settleGoneConfirmHandover`）；
            //    ② 再处理**本轮**新消失的（只能关框 + 挂起，**不定性**）；
            //    ③ 最后才弹新待办 —— 反过来会被 `_notifyNewPending` 换掉 `_confirmHandover`，
            //       于是②看到的"还开着的那条"已经不是原来那条了。
            _settleGoneConfirmHandover()
            _markGoneConfirmHandover(map)
            _notifyNewPending(data)
        })
    }

    /// `_confirmHandover` 的**唯一**清空点。两个调用它的地方在语义上是同一件事——
    /// "框里那条交接不再是当前对象了"：
    ///   · 我自己处理成功（`_onHandoverActionSucceeded`）；
    ///   · 它在眼皮底下消失（`_markGoneConfirmHandover`）。
    /// ⚠️ 顺手复位 `_handoverActionError`：那是**上一条**交接的失败提示，留着会让下一条
    ///    交接的框一打开就顶着别人的红字（它与 `_confirmHandover` 同生命周期，
    ///    而 `_notifyNewPending` 里那行单独的清零只覆盖"自动弹框"那一路）。
    function _clearConfirmHandover() {
        _confirmHandover = null
        _handoverActionError = ""
    }

    /// 交接动作**成功**后的收尾：框里若正开着**同一条**，一并关掉并清账。
    ///
    /// ‼️ 与 `_markGoneConfirmHandover` 是**互斥的两半**，靠 `_confirmHandover` 是否为空区分：
    ///    走过这里之后它为 null ⇒ 下一轮 `_fetchPending` 看到"名单里没有它"时**不再**动作。
    ///    漏掉这一步的后果是**净负收益**：用户每成功处理一次交接，都会收到一条
    ///    「交接已由他人接管」——而被"接管"的正是他自己。比不通知更坏。
    ///
    /// ⚠️ 判 id 相等而不是无条件清空：`_cancelHandoverWithFeedback` 走的是**卡片上**的
    ///    【撤回】，它撤的那条未必是框里开着的那条。无条件清空会顺手把一个**还开着、
    ///    且仍然有效**的框的账目抹掉（框留在屏幕上、`_confirmHandover` 却为 null ⇒
    ///    它的按钮 POST 到 `/handovers/undefined/...`）。这正是 `handoverId` 那条注释里
    ///    记录过的形状。
    /// ⚠️ `if (!handoverId) return` 是防御：id 缺失时**不清**（交接 id 是自增主键，
    ///    0 不可能是合法值），宁可留一个会被 watcher 正常收掉的框，也不要清错对象。
    function _onHandoverActionSucceeded(handoverId) {
        if (!handoverId) return
        if (OpsCommon.handoverId(_confirmHandover) !== handoverId) return
        _clearConfirmHandover()
        handoverDialog.close()
    }

    /// 框里那条交接**在眼皮底下消失**了 ⇒ 把框自己关掉，并挂起等下一轮归因
    /// （2026-10-10，用户报「操作哪个都有二义性」）。
    ///
    /// 为什么必须自己关：框里的按钮指着 `_confirmHandover`，而它已不在 pending 名单里
    /// ⇒ 点【确认接管】会 POST 到一条已终结的交接上。后端回 404，而前端把 404 当
    /// **幂等成功**（`_acceptHandover` 的 `status === 200 || status === 404`）⇒ 静默关框、
    /// 一个字都不说：监控员既不知道站点方做了什么，也不知道自己**没有**接管成功。
    /// 这正是"两个按钮都有二义性"的来源。
    ///
    /// ‼️ **关框与归因分成两步**（本函数关框，`_settleGoneConfirmHandover` 下一轮归因）：
    ///    此刻手里的 `_tasks` / `_routeTasks` 还是上一轮的（理由见 `_goneHandoverPending`
    ///    那条属性注释），**当场定性必然误报**。关框不依赖任何 task 数据，可以立刻做。
    ///
    /// ‼️ 三条前提，少一条就是"框乱关"或"永远不关"：
    ///   ① `_confirmHandover` 为空即返回 —— **这一条是防误报的关键**。我自己点
    ///      【拒绝】/【确认接管】/【撤回】成功后 `_poll()` 会刷新，那条交接**也**会从
    ///      名单里消失 ⇒ 不判它就会在每次成功操作后弹一条假通知。配套是
    ///      `_onHandoverActionSucceeded` 先清账，**不在本函数里补判据**。
    ///   ② 只对 `phase_to === "ROUTE"` 生效（本轮范围，见下面那段）。
    ///   ③ 失败响应**走不到这里**：`_fetchPending` 非 200 时在上一行就 `return` 了、
    ///      根本不动 `_handoverById` ⇒ 断网不会把框误关。这是既有行为，
    ///      **别**改成"失败也重建映射"，那会把一次网络抖动变成一次误关框。
    function _markGoneConfirmHandover(map) {
        var h = _confirmHandover
        if (!h) return
        // 本轮只覆盖 ROUTE 档（用户 2026-10-10 选定）。降落机场侧的 LANDING 交接**共用**
        // 本骨架的 `handoverDialog`，但"消失"在两个角色那里含义不同（那边是**接收方**，
        // 提出方撤回后它的出口是等对方重提，而不是"我被抢先了"）
        // ⇒ 这一侧**没有**跟着改：**有意差别，不是漏做**。
        // ⚠️ 将来要覆盖降落机场侧，改的就是这一行（判据、通知文案、
        //    `_handoverAnchorFn` 那一路都要一并看），**不要**在别处再写一份 watcher。
        if (h.phase_to !== "ROUTE") return
        if (map && map[h.task_id]) return
        _goneHandoverPending = h
        _clearConfirmHandover()
        handoverDialog.close()
        // ‼️ 关框之后**立刻**再定向拉一次 task 数据，用**这一次**的回调去结算 —— 不再干等下一轮
        //    `_poll`（2s）。用户 2026-10-10 报的"签入框先消失、约 2s 后才弹警告框，非常不连贯"
        //    就是这段等待观感上的代价。
        //
        //    为什么这样**仍然是准的**：本次请求是在"交接已经消失"之后才发出去的 ⇒ 它带回来的
        //    `disposition` / `signed_in` 必然是**消失之后**的值。而推迟一轮要的就是这个
        //    —— `handoverGoneReason` 判「站点方已选择回航」要读 `task.disposition === "RETURNING"`，
        //    用消失**之前**那份数据会把**回航误报成「已取消」**（两句话要监控员做的下一件事正好
        //    相反：取消 ⇒ 可以重新签出；回航 ⇒ 不用管）。⇒ 延迟由"最坏一轮 2s"降为"一次往返"，
        //    **不拿准确性换连贯性**。
        //
        //    ⚠️ 拉哪个源必须与 `_settleGoneConfirmHandover` 的取数口径**同源**
        //       （`routeLayersEnabled ? _routeTasks : _tasks`）—— 拉错源 == 没拉。
        //    ⚠️ 两个 fetch 在**失败路径都不调 `onDone`** ⇒ 不结算 ⇒ 自动退回 `_fetchPending`
        //       里那一步的兜底（**原样保留**）。故最坏只是退化成改动前那个 2s，**不会更慢**，
        //       也绝不会拿一份失败响应的残留数据去判因。
        //    ⚠️ 定向刷新与下一轮兜底**谁先到谁结算**，另一个是 no-op（`_settleGoneConfirmHandover`
        //       自己判 `_goneHandoverPending` 是否为空）⇒ **不会重复弹框**。
        if (routeLayersEnabled) _fetchRouteTasks(_settleGoneConfirmHandover)
        else                    _fetchOverview(_settleGoneConfirmHandover)
    }

    /// 结算上一轮挂起的那条：算文案、弹通知框。
    ///
    /// 位置在 `_fetchPending` 成功回调的**最前面**，且读的是**当前**的 `_tasks` /
    /// `_routeTasks` —— 那两份数据与上一轮那次 `_fetchPending` 同轮同发（`_poll`），
    /// 而那一轮已经看到交接消失 ⇒ 它们必然是**消失之后**取的，`signed_in` /
    /// `disposition` 都已到位。这一轮延迟就是"数据对齐"的代价，2 秒，不可省。
    ///
    /// ⚠️ 任务项从**当前视图的数据源**取，不是恒取 `_tasks`（同 `_selectedTask()` 的分流）。
    ///    监控员视图若读 `_tasks` 就是**恒判不准**，理由是实的：`/api/snapshot/ops/overview` 的
    ///    `opsOverviewItem` 里**根本没有 `signed_in` 这个键**（只有 `opsRouteTaskItem`
    ///    与 `opsMonitorDevice` 有，见 `gcs_server/handlers/ops.go`）⇒ 那两档永远读不到，
    ///    四档里只剩「超时」判得准，**回航与被接管会被一起误报成「取消」**。
    ///    另有第二条：`view=route` 在非 `IN_FLIGHT` 阶段回 0 行 ⇒ `taskById` 也回 null。
    ///    这两条都不报错，只是结论悄悄错档。
    ///    `taskById` 回 null 时判据本身仍安全（落兜底档，不抛）。
    function _settleGoneConfirmHandover() {
        var h = _goneHandoverPending
        if (!h) return
        _goneHandoverPending = null
        var task = OpsCommon.taskById(routeLayersEnabled ? _routeTasks : _tasks, h.task_id)
        _handoverGoneText = OpsCommon.handoverGoneText(
                    OpsCommon.handoverGoneReason(h, task, _now), h)
        handoverGoneDialog.open()
    }
    //---- 航线缓存（设计文档 §1.2/§1.3/§1.4；仅 `routeLayersEnabled` 时调用）----
    /// ① 全部负责航线。**失败不清空已成功的缓存**（§2.2：刷新时保留旧值直到新值到手）。
    /// 自动重试 3 次、间隔 2s（§7.2）；三次都失败才置错误条。
    function _fetchMyRoutes(onDone) {
        _get("/api/snapshot/ops/my-routes", function(status, data) {
            if (status !== 200 || !Array.isArray(data)) {
                console.warn("OpsShell my-routes", status)
                if (_routeRetryLeft > 0) {
                    _routeRetryLeft--
                    routeRetryTimer.restart()
                    // ‼️ 这次尝试是"交给重试"、不是"最终失败"，但**仍然要回调**：
                    //    调用方（`_bootstrap`）的收尾只写在回调里，不回调就永远不复位
                    //    `_bootstrapping`（此后 `_bootstrap()` 全被挡死）。重试本身由
                    //    `routeRetryTimer` 继续，与本回调无关。
                    if (onDone) onDone(false)
                    return
                }
                // §7.3 的菜单项已补上（`toolbar_refreshRoutes`）⇒ 文案改为指向它。
                // ‼️ 当初绕开它的理由——"提示指向一个找不到的入口，比不给提示更糟：用户会先
                //    去找、再怀疑自己找错了"——随菜单项落地而消失。而不改回来则是相反的错误：
                //    入口**存在**却没有任何地方告诉用户，等于白做。
                // 服务端给了原因（`{"error": ...}`，如 503「快照不可用：…」）就原样显示：
                // 快照缺位时"点刷新重试"是**用户做不到的事**，照旧指向那个菜单会把人带偏。
                _routeLoadError = (data && data.error)
                        ? qsTr("负责航线加载失败：%1").arg(data.error)
                        : qsTr("负责航线加载失败，点菜单「刷新航线与航点」重试")
                if (onDone) onDone(false)
                return
            }
            _routeLoadError = ""
            // ‼️ 整体**重建**两个对象（不是原地改），否则绑定不重估（见 `_routeRows` 上方注释）。
            // ‼️ 键一律 `String(route_id)`：JSON 对象的键恒为字符串，`_routeCache[12]` 与
            //    `_routeCache["12"]` 是同一个键，但**读的地方**必须一致地写 `String(...)`，
            //    否则 `_routeCache[id]`（id 来自响应，可能是数字）看着对、实际也对，
            //    却会让人以为可以混用——真混进一处 `Object.keys` 比较就会静默不匹配。
            var cache = {}, order = []
            for (var i = 0; i < data.length; i++) {
                var r = data[i]
                // ‼️ 航点**继承旧值**，**不要**写成 `waypoints: []`。① 回来时 ② 还没发，
                //    置空的话 —— ② 一旦失败（`_fetchMyRouteWaypoints` 的失败分支**不动缓存**，
                //    因为它没有旧航点可保留）—— `_routeCache` 就永久停在"有航线、无航点"：
                //    右栏照常列出航线与活跃数，**地图上折线全部消失**，而 ② 没有周期性重取，
                //    不会自愈。这正是 §2.2 那句「刷新时保留旧值直到新值到手」要挡的情形。
                var prev = _routeCache[String(r.route_id)]
                cache[String(r.route_id)] = {
                    route_id: r.route_id, route_code: r.route_code, route_name: r.route_name,
                    route_type: r.route_type,
                    waypoints: (prev && Array.isArray(prev.waypoints)) ? prev.waypoints : []
                }
                order.push(r.route_id)
            }
            _routeCache = cache
            _routeOrder = order
            _rebuildRouteGeom()
            if (onDone) onDone(true)
        })
    }

    /// ② 全部负责航线的航点，**一次拿回**（返回以**字符串** route_id 为键的对象）。
    /// 单条航线没航点时后端给 `[]` ⇒ 这里再兜一层 `Array.isArray`，让 `waypoints` 恒为数组。
    function _fetchMyRouteWaypoints(onDone) {
        _get("/api/snapshot/ops/my-routes/waypoints", function(status, data) {
            if (status !== 200 || !data || typeof data !== "object" || Array.isArray(data)) {
                console.warn("OpsShell my-routes/waypoints", status)
                // 同 `_fetchMyRoutes`：有服务端原因就原样显示，否则指向 §7.3 的菜单项。
                _routeLoadError = (data && data.error)
                        ? qsTr("航点加载失败：%1").arg(data.error)
                        : qsTr("航点加载失败，点菜单「刷新航线与航点」重试")
                if (onDone) onDone(false)
                return
            }
            var cache = {}
            for (var i = 0; i < _routeOrder.length; i++) {
                var k = String(_routeOrder[i])
                var r = _routeCache[k]
                if (!r) continue
                var wps = data[k]
                cache[k] = {
                    route_id: r.route_id, route_code: r.route_code, route_name: r.route_name,
                    route_type: r.route_type, waypoints: Array.isArray(wps) ? wps : []
                }
            }
            _routeCache = cache
            _rebuildRouteGeom()
            if (onDone) onDone(true)
        })
    }

    /// ③ 2s 轮询。**失败不动缓存**（§2.2：地图上飞机消失会被误读成"飞机没了"，陈旧好过空白），
    /// 只把 `_routeTasksStale` 置起来给故障提示条用（§2.4）。
    /// `onDone`（可选）：语义与 `_fetchOverview` 的那个**逐字相同** —— 成功且赋值走完才调
    /// 一次，失败（非 200 / 结构不符）**不调**。唯一使用者同样是 `_markGoneConfirmHandover`
    /// 的定向刷新。
    function _fetchRouteTasks(onDone) {
        _get("/api/ops/route-tasks", function(status, data) {
            if (status !== 200 || !data || !Array.isArray(data.devices) || !Array.isArray(data.tasks)) {
                console.warn("OpsShell route-tasks", status)
                _routeTasksStale = true
                return
            }
            // ‼️ **内容没变就不要重新赋值**（两个都一样）。`property var` 一旦换身份：
            //    `_routeRows` 整体重建 ⇒ 右栏列表重建委托（`ListView` 可能连带重置滚动位置），
            //    地图 L3 的飞机 marker 也会销毁重建。**每 2s 无条件重建是画面抖动的根源。**
            //    实测（改动前）：载荷 1137 字节**逐字节相同**时，L1 委托仍每轮新建 4 个
            //    （= 航线条数）、累计 4→8→12→… 无休止。
            //    地图 L1/L2 另有 `_routeGeom` 兜底（不吃任务状态），这里管的是任务/飞机状态本身。
            var tJson = JSON.stringify(data.tasks)
            var tChanged = tJson !== _routeTasksJson
            if (tChanged) {
                _routeTasksJson = tJson
                _routeTasks     = data.tasks
            }
            // ⚠️ 飞机**要**随遥测动：位置一变指纹就变，照常赋值。守卫只吃掉"什么都没变"的空转。
            var dJson = JSON.stringify(data.devices)
            var dChanged = dJson !== _routeDevicesJson
            if (dChanged) {
                _routeDevicesJson = dJson
                _routeDevices     = data.devices
            }
            _routeFrameTimeoutMs = (typeof data.frame_timeout_ms === "number" && data.frame_timeout_ms > 0)
                                   ? data.frame_timeout_ms : 3000
            _routeUpdatedAt = new Date()
            _routeTasksStale = false
            opsShell.routeTasksUpdated()
            // ‼️ 末尾（理由同 `_fetchOverview` 里那句）。 ⚠️ 本函数**有**内容指纹守卫，
            //    内容没变时不重新赋值 `_routeTasks` —— 那不影响判因：指纹没变 == 内容没变
            //    == 判因依据没变，此时回调读到的旧对象与新对象**判出来是同一档**。
            if (onDone) onDone()
        })
    }

    /// §7.2 首拉序列：① → ② → `_routeCacheReady` → ③ 的第一发。**不等 Timer 满 2s**
    /// （`running` 变 true 只是启动计时器，首次触发仍要等满一个周期 ⇒ 登录后最多 2s 空白）。
    /// ‼️ `_poll()` 必须在 `_routeCacheReady = true` **之后**：右栏上段要有内容。
    /// ⚠️ 站点视图也走这里（原先是 `!routeLayersEnabled` 直接返回），但只跑 `_fetchMySite()`
    ///    那一步：①② 是监控员视图的**航线缓存**，站点视图的几何来自 `overview?view=site`
    ///    （`_taskGeom`）——两套数据源不相干，站点视图不需要也不该付 ①② 的代价。
    function _bootstrap() {
        if (_bootstrapping) return
        _bootstrapping = true
        // 站点视图：唯一的输入是本站坐标；套视野由 `_fetchMySite` 的回调触发。
        // ‼️ 两条分支都必须复位 `_bootstrapping`——卡在 true 会让 `_bootstrap` 从此被挡死，
        //    登出再登录也不恢复（详见登出处那条长注释）。
        if (!routeLayersEnabled) {
            _fetchMySite()
            _bootstrapping = false
            return
        }
        _routeRetryLeft = 3
        _fetchMyRoutes(function(ok) {
            // ⚠️ 失败时**不** `pollTimer.restart()`：`running` 是绑定
            //    （`opsShell.visible && AuthController.loggedIn`），而 `restart()` 会写 `running`
            //    ⇒ **打断绑定**，此后登出/切视图都停不下这个 2s 轮询（且不报错）。
            //    这里本来也不需要它——间隔已经由定时器自己走，下一次触发在 2s 后。
            if (!ok) { _bootstrapping = false; return }
            _fetchMyRouteWaypoints(function() {
                _onRoutesReady()
                _bootstrapping = false
            })
        })
    }

    /// ② 成功之后的收尾 —— **两条到达路径共用**（首拉 `_bootstrap` 与 ① 的自动重试）。
    /// 抽出来的理由不是 DRY 洁癖：重试那条路原先自己抄了一遍收尾序列，**漏了
    /// `_requestRoutesFit()`**，于是"登录时 ① 抖一次、重试成功"的结果是右栏有数据、
    /// 地图却停在出厂默认视野上（详见 `routeRetryTimer` 处）。
    function _onRoutesReady() {
        _routeCacheReady = true
        // 首拉**立刻**发一次，不等 Timer 满 2s（`running` 变 true 只是启动计时器，
        // 首次触发仍要等满一个周期 ⇒ 登录后最多 2s 空白）。
        _poll()
        // §7.4：拿到航点后把视野套到全部航线上。
        // ‼️ 这一步不是"锦上添花"，是**没有它地图上就看不到航线**：监控员视图的
        //    `_tasks`（`overview?view=route`）实测恒 0 行 ⇒ `_firstTaskCoord()` 恒 null、
        //    `zoomLevel` 落到 `flightMapInitialZoom`（=17.0，硬编码）⇒ 地图停在
        //    `QGroundControl.flightMapPosition`（本机 ini 里是**出厂默认的苏黎世**）
        //    以 17 级（视口约 1km）俯视，而航线在北京/上海。
        // ⚠️ 走 `_requestRoutesFit()` 而**不是**直接 `_fitRoutesToViewport()`：后者要读
        //    `opsMap.width`，而数据（本地回环，毫秒级）几乎必然早于布局（下一帧）到达。
        _requestRoutesFit()
    }

    /// 「刷新航线与航点」（§7.3）：重拉 ①②，**保留旧缓存直到成功**。返回是否真的变了。
    function refreshRoutes(onDone) {
        _routeRetryLeft = 3
        var before = _routeOrder.join(",")
        _fetchMyRoutes(function(ok) {
            if (!ok) { if (onDone) onDone(false); return }
            _fetchMyRouteWaypoints(function() {
                _routeCacheReady = true
                var changed = before !== _routeOrder.join(",")
                // §7.3：**只在航线集合真的变了**时重置视野——用户此刻可能正在看某个局部，
                // 每次刷新都强制复位是**抢走控制权**。
                if (changed) _requestRoutesFit()
                if (onDone) onDone(changed)
            })
        })
    }

    /// 请求「把视野套到全部航线」。**数据回来时调它，不要直接调 `_fitRoutesToViewport()`。**
    /// 布局已给出尺寸就立刻套；否则置 `_routeFitPending`，等 `opsMap` 的 `onWidthChanged` 补套。
    function _requestRoutesFit() {
        if (opsMap.width > 0 && opsMap.height > 0) {
            _routeFitPending = false
            _fitRoutesToViewport(_fitRows(), _fitCenterOn())
        } else {
            _routeFitPending = true
        }
    }

    /// 套视野的**几何数据源**。两个视图各吃各的，形状相同（`{waypoints:[{lat,lon}]}`）
    /// ⇒ `OpsCommon.routeBounds` 两边共用，不必分家。
    /// ‼️ **必须分开、不能合并成一个数组**：站点视图的 `_routeGeom` 恒为空（它不跑 ①②），
    ///    监控员视图的 `_taskGeom` 也恒为空（`overview?view=route` 实测 0 行）⇒ 取错一个
    ///    的结果是「什么都套不出来」，而 `routeBounds` 返回 null 是**合法的静默路径**
    ///    （§7.4 退化情形 2），屏幕上不会有任何提示。
    function _fitRows() {
        return routeLayersEnabled ? opsShell._routeGeom : opsShell._taskGeom
    }

    /// 套视野的**中心锚点**：站点视图钉在本站（用户诉求「地图中心设置为当前登陆站点」），
    /// 监控员视图给 `null`（= 居包围盒中心，既有行为，一字不改）。
    /// ⚠️ 站点坐标还没到（或本站没挂航点）时 `_mySiteCoord` 是 `null` ⇒ 自动退化成居中，
    ///    与监控员视图同一条路径，**不会**套出空视野。
    function _fitCenterOn() {
        return routeLayersEnabled ? null : _mySiteCoord
    }

    /// §7.4 视野：把可见区域套到**全部负责航线**上（用户诉求「比例尺要能够显示所有要显示的航线」）。
    /// 返回是否真的调了 `setVisibleRegion`。
    /// `rows` 缺省 = 监控员视图的全部负责航线；**两个视图都走这里**，各自的几何由 `_fitRows()` 给。
    /// `centerOn` = 中心锚点（站点视图给本站坐标，监控员视图给 `null`）——见 `_fitCenterOn`。
    ///
    /// 📌 **本条原是"只能由 `routeLayersEnabled` 的视图调用"，2026-09-23 撤销。** 原文那两条理由
    ///    都随需求变更失效了。留档的理由：下一个人会**再次**生出"站点视图不该套视野"的直觉，
    ///    而当时的直觉是有依据的——要知道依据是怎么没的，才不会把它当噪音删掉又重建一遍：
    ///    ① 「它会写 `_routeFitCenter`/`_routeFitZoom`，在 `center`/`zoomLevel` 的优先级链里插进
    ///       站点视图不该有的语义」——用户现在**要**的正是这套语义。`center` 原先跟随首个任务
    ///       （飞机实时位置），需求「地图中心设置为当前登陆站点」把那条语义取代掉了；
    ///       而 `_routeFitZoom` 接管 `zoomLevel` 恰恰就是"按航线范围定比例尺"想要的效果。
    ///    ② 「站点视图的 `center` 靠 `_firstTaskCoord()` 跟随首个任务，套视野与那套语义互相干扰」
    ///       ——同上，两条语义不能共存，留下的是用户点名的那条（站点）。`center` 绑定里那个
    ///       分支现在**带 `routeLayersEnabled &&` 前缀**，站点视图根本走不到它。
    ///    ⚠️ 至于更早那句"`setVisibleRegion()` 会打断 `center`/`zoomLevel` 的绑定"——**它从来就是错的**
    ///       （那是 C++ 侧写 `_map.visibleRegion`，QML 绑定照旧活着；实测见 `_routeFitCenter` 声明处）。
    ///       本条曾同时存在三种互相矛盾的说法，现已统一到"不打断"这一条。
    ///
    /// ⚠️ 调用点必须在几何数据到位之后：航点没回来时每条航线的 `waypoints` 都是空数组 ⇒
    ///    `routeBounds` 返回 null ⇒ 这里直接返回、什么都不做（这正是 §7.4 退化情形 2 的要求）。
    /// ‼️ 站点视图的**触发闸在上游**（`_fetchOverview` 按几何指纹、`_fetchMySite` 按坐标到达），
    ///    本函数自己**不做**节流：每被调一次就真的重套视野、并清掉 `_mapManualCenter`。
    function _fitRoutesToViewport(rows, centerOn) {
        var b = OpsCommon.routeBounds(rows !== undefined ? rows : opsShell._routeGeom)
        // §7.4 退化情形 2：一条航线都没有（没被指派，或数据还没回来）⇒ **不要**调
        // `setVisibleRegion`——传空矩形进去的缩放结果不可预测。保持当前视野。
        if (b === null) return false
        return _applyBounds(b, centerOn)
    }

    /// 选中某条航线 ⇒ 套到**该条航线**的包围盒（用户诉求：「点击某航线，地图应该自动缩放以
    /// 最佳视图显示该航线」）。找不到该行（已从缓存消失）时**保持当前视野**，不套空矩形。
    function _fitRouteToViewport(routeId) {
        if (!routeLayersEnabled) return false
        if (routeId === null || routeId === undefined) return false
        var one = opsShell._routeGeom.filter(function(r) {
            return Number(r.route_id) === Number(routeId)
        })
        if (one.length === 0) return false
        var b = OpsCommon.routeBounds(one)
        if (b === null) return false
        return _applyBounds(b)
    }

    /// 包围盒 → 视口。**全部航线与单条航线共用这一条路径**（退化保护 + 遮挡内缩 + 落位），
    /// 所以「点航线」与「登录自动套」的几何行为必然一致，不会两处漂移。
    ///
    /// ‼️ `opsMap` 是 `anchors.fill` **满铺**的，而三块兄弟项**盖在它上面**：
    ///      · 顶部命令条 `commandBarWrap`        → 盖住上边 `toolbarHeight`
    ///      · 底部状态栏 `instrumentPanel`        → 盖住下边（左区宽，高度按屏幕比例折算）
    ///      · 右栏 `rightPanel`（从命令条下沿到底）→ 盖住右边 `rightPanelWidth`
    ///    ⇒ **可见区** = `[0, w−右栏宽] × [命令条高, h−状态栏高]`。既不是整张地图，
    ///    也不是只挖掉右边一块。历史教训（用户报「航线超过当前视口」）：只按右栏缩经度、
    ///    而且是**对称**放大＝把包围盒摆在**视口正中**，于是右边缘正好落在右栏下 `右栏宽/2`
    ///    处；纵向更是一点没让 ⇒ 航线北端压在命令条下、南端压在状态栏下。
    ///
    /// 做法：**用地图自己当量具 + 迭代收敛**，全程不做墨卡托换算（纬度方向像素↔度不是线性的，
    /// 按度数换算会在跨度大、纬度高的场景下差出可观的量）：
    ///   ① 先把包围盒原样套进去 —— 这一步只为**造出一个已知状态**当量具；
    ///   ② 用 `fromCoordinate` 量出包围盒此刻在屏幕上占多少像素、中心在哪；
    ///   ③ 反解出"包围盒要占可见区的 `_fitPad`"所需的**目标比例尺** σ（相对当前），把目标视口
    ///      换算成当前比例尺下的像素矩形（边长 `w/σ × h/σ`，中心由"包围盒中心要落在**可见区**
    ///      中心"反推），取两角 `toCoordinate` 成地理矩形后 `setVisibleRegion` 套上去；
    ///   ④ **回到 ② 再量一次**。`setVisibleRegion` 的实际落点与按公式算的并不完全相等（Qt 在
    ///      `fitViewportToGeoShape` 里对墨卡托包围盒另有取整/留白处理，实测偏差约 2%），一次
    ///      到位会在贴边处越界几像素。迭代把这点误差当**残差**消掉——实测（1741×971）跑满
    ///      3 轮后落在「高 789px / 可用 857px」，两轴都在界内且各留 30px 上下边距。
    /// ‼️ 全程**不直接赋** `center`/`zoomLevel`：那是 QML 赋值，会**打断**这两个绑定（两个视图都
    ///    靠绑定取回 `_routeFitCenter`/`_routeFitZoom`）。`setVisibleRegion` 是 C++ 侧写入，绑定照旧活着。
    ///
    /// 中心锚点 `centerOn`（可省）：站点视图传**本站坐标**，把本站钉在可见区中心；监控员视图
    ///    不传 ⇒ 居包围盒中心，与改动前**逐字等价**。比例尺随之改由"锚点到盒子的**最远**距离"
    ///    反解——锚点居中时它退化成原来的"半个盒宽"，两条路径共用同一式，不会各自漂移。
    function _applyBounds(b, centerOn) {
        var minLat = b.minLat, maxLat = b.maxLat, minLon = b.minLon, maxLon = b.maxLon

        // 中心锚点解析。⚠️ 锚点钉的是**可见区**中心，不是视口几何中心——右栏与上下两条横条
        //    盖住的那部分用户根本看不见，他说的"地图中心"就是他看得见的那块区域的中心。
        //    下面 `cx`/`cy` 那两处偏移正是为此而设。‼️ 因此 `_routeFitCenter` 回读出来的
        //    **视口**中心与本站坐标**不是同一个点**——那是**对的**，不要"顺手修正"成锚点坐标，
        //    那会让视口整体offset、航线被面板盖掉一截。
        var anchored = false, cA = null
        if (centerOn && isFinite(Number(centerOn.latitude)) && isFinite(Number(centerOn.longitude))) {
            cA = QtPositioning.coordinate(Number(centerOn.latitude), Number(centerOn.longitude))
            anchored = true
        }

        // §7.4 退化情形 1：包围盒零面积（全部航线退化成一个点）⇒ `setVisibleRegion` 会缩放到
        // **最大级别**（贴到地面），用户看到的是"点一下刷新地图突然掉下去了"。补最小跨度
        // 0.005° ≈ 500m，**对称**扩，中心不动。
        var minSpan = 0.005
        if (maxLat - minLat < minSpan) {
            var dLat = (minSpan - (maxLat - minLat)) / 2
            minLat -= dLat; maxLat += dLat
        }
        if (maxLon - minLon < minSpan) {
            var dLon = (minSpan - (maxLon - minLon)) / 2
            minLon -= dLon; maxLon += dLon
        }

        // 可见区尺寸。⚠️ 必须在**布局完成之后**算：`opsMap.width` 还是 0 时下面会算出 0 或
        // 负数，把跨度压成 0 ⇒ 又回到退化情形 1（`_requestRoutesFit()` 已经保证了这一点，
        // 这里只是兜底——它同时也是"尺寸没起来就别动地图"的最后一道闸）。
        var w = opsMap.width, h = opsMap.height
        var panelW = opsShell.rightPanelWidth
        var topH   = commandBarWrap.height
        var botH   = instrumentPanel.height
        var uw = w - panelW
        var uh = h - topH - botH
        if (!(w > 0 && h > 0 && uw > 1 && uh > 1)) return false

        // 角点顺序：`rectangle(topLeft, bottomRight)` ⇒ 左上 = (最大纬度, 最小经度)。
        // `opsMap` 是 `FlightMap`（它自己就是 `Map`），**必须**走它自己的 `setVisibleRegion`
        // 而不是直接写 `visibleRegion` 属性——那里面有一句"先设成退化矩形再设真值"的
        // Qt bug 绕行（`FlightMap.qml:32-41`，连设两次同一个 region 第二次不生效），
        // 还有 zoomLevel 上限 20 的钳位。
        var cTL = QtPositioning.coordinate(maxLat, minLon)
        var cBR = QtPositioning.coordinate(minLat, maxLon)

        // 套视野 ＝ 用户**明确要求重控视野**（登录 / 刷新 / 点选航线）⇒ 必须清掉手动中心。
        // ‼️ 不清的后果：`center` 绑定里 `_mapManualCenter` **排在 `_routeFitCenter` 前面**，
        //    而它一旦被 `onMapPanStart`（拖动地图）或点选 marker 置上就**再没人清**（登出原先
        //    也不清）⇒ 此后每次套视野都是 **zoom 套对了、中心被旧的手动位置压住** ⇒ 航线落在
        //    视野外 ⇒ 屏幕上什么都没有，**不报错、日志无声**。
        _mapManualCenter = null

        // ① 原样套一次，纯为**造出量具的起始状态**（下面的迭代会把它改掉）。
        opsMap.setVisibleRegion(QtPositioning.rectangle(cTL, cBR))

        // ②③④ 迭代（见函数头说明）。
        var applied = false
        for (var i = 0; i < 3; i++) {
            var p1 = opsMap.fromCoordinate(cTL, false)
            var p2 = opsMap.fromCoordinate(cBR, false)
            if (!p1 || !p2) break
            var bx0 = Math.min(p1.x, p2.x), bx1 = Math.max(p1.x, p2.x)
            var by0 = Math.min(p1.y, p2.y), by1 = Math.max(p1.y, p2.y)
            var bw = bx1 - bx0, bh = by1 - by0
            if (!isFinite(bw) || !isFinite(bh) || bw <= 0 || bh <= 0) break
            // 地图还没 `mapReady` 时 `fromCoordinate` 会给出与"装得下"无关的数字。① 刚把包围盒
            // 套满整张地图 ⇒ 此刻它两轴都不可能超过视口，明显超了就是量具坏了，宁可什么都不做。
            if (i === 0 && (bw > w * 1.01 || bh > h * 1.01)) return false

            // 视口该以哪个**像素点**为中心：有锚点用锚点，没有就用包围盒中心。
            // ⚠️ 锚点与盒子是在**同一个比例尺**下量出来的（都在 ① 造出的那个状态里）⇒ 可直接比。
            var cxp, cyp, halfW, halfH
            var pa = anchored ? opsMap.fromCoordinate(cA, false) : null
            if (pa && isFinite(pa.x) && isFinite(pa.y)) {
                cxp = pa.x; cyp = pa.y
                halfW = Math.max(pa.x - bx0, bx1 - pa.x)
                halfH = Math.max(pa.y - by0, by1 - pa.y)
            } else {
                // 锚点缺失、或 `fromCoordinate` 量不出 ⇒ 退回居包围盒中心，与改动前一致。
                cxp = (bx0 + bx1) / 2; cyp = (by0 + by1) / 2
                halfW = bw / 2;        halfH = bh / 2
            }
            if (!(halfW > 0) || !(halfH > 0)) break

            // 目标比例尺（相对**当前**）：两轴取更紧的那个，缩完恰好有一轴贴在 `_fitPad` 上。
            // ‼️ 分母是"中心点到盒子的**最远**横向（纵向）距离"，**不是**半个盒宽——锚点偏心时
            //    （本站挂在航线一端，很常见）按半盒宽算会让**远端那一侧出界**，正是用户报过的
            //    「航线超过当前视口」。锚点居中时 `halfW === bw/2` ⇒ 本式退化成原来那一式。
            var sig = Math.min(uw * _fitPad / (2 * halfW), uh * _fitPad / (2 * halfH))
            // 已达标（还需要放大/缩小的幅度可忽略）⇒ 不动地图，避免无谓的瓦片重取。
            if (Math.abs(sig - 1) < 0.02) break

            // 目标视口在当前比例尺下看，就是一块 `w/σ × h/σ` 的像素矩形；它的中心由"中心点
            // 要落在**可见区**中心"反推：屏幕坐标下 `screen(q) = (q − C)·σ + (w/2, h/2)`，
            // 令 `screen(中心点) = (uw/2, topH + uh/2)` 解出 C。无锚点时中心点就是包围盒中心，
            // 此时 `cxp = (bx0+bx1)/2`，与改动前的式子**逐字相同**。
            var vw = w / sig, vh = h / sig
            var cx = cxp + (panelW / 2) / sig
            var cy = cyp + ((botH - topH) / 2) / sig
            var tl = opsMap.toCoordinate(Qt.point(cx - vw / 2, cy - vh / 2), false)
            var br = opsMap.toCoordinate(Qt.point(cx + vw / 2, cy + vh / 2), false)
            if (!tl || !tl.isValid || !br || !br.isValid) break

            opsMap.setVisibleRegion(QtPositioning.rectangle(
                QtPositioning.coordinate(tl.latitude, tl.longitude),
                QtPositioning.coordinate(br.latitude, br.longitude)))
            applied = true
        }

        // 回读给 `center`/`zoomLevel` 的绑定优先取用（见声明处的长注释）：依赖一变绑定就重估，
        // 没有这两个值就会被拽回模板缺省比例尺。
        _routeFitCenter = opsMap.center
        _routeFitZoom   = opsMap.zoomLevel
        return applied
    }

    /// 选中航线（§4.3）。**再点已选中的那一行 = 取消选中**（toggle）。
    /// ⚠️ 用户没明说 toggle——但"再点一次还是选中"会让用户除了点别处找不到取消的办法。
    /// **这是设计决定，不是用户裁定**，若用户不同意改这一个函数即可。
    function selectRoute(routeId) {
        if (_selectedRouteId !== null && Number(_selectedRouteId) === Number(routeId)) {
            // 取消选中 ⇒ 回到**全部航线**视图（没有别的合理视图：此刻屏幕上只剩淡线）。
            // ⚠️ 回套**不在这里**做：三条取消路径（列表再点一次 / 点地图空白 / 点右栏空白）
            //    全部落在 `clearRouteSelection()` 里，那里是唯一落点。此前这里另调过一次
            //    `_requestRoutesFit()`，是"只有这条路回套"的历史遗留，已收拢。
            clearRouteSelection()
        } else {
            _selectedRouteId = routeId
            opsShell.routeSelected(_selectedRouteId)
            // 「点击某航线，地图自动缩放以最佳视图显示该航线」。航点未到/该行已消失时
            // `_fitRouteToViewport` 返回 false 并保持当前视野，不会把地图套成空矩形。
            _fitRouteToViewport(routeId)
        }
    }
    /// 「点击界面其他部分则取消航线选择」（裁定 ⑥）。落点是**已有的**、本来就要接收点击的
    /// 容器（地图 / 右栏背景），**不新增覆盖层**——铺满全屏的 MouseArea 会吃掉下层所有控件的
    /// 点击且**不报错**（`toast-eats-clicks-under-it` 那个坑的形状）。
    ///
    /// ‼️ 取消选中后**把视野套回全部负责航线**（用户 2026-09-23 裁定）：「取消以后……此时应该
    ///    让地图缩放到显示所有监控航线（如登录后进入的状态）」。三条取消路径共用本函数，
    ///    所以"列表里再点一次"与"点卡片外的屏幕"视野行为**必然一致**，不会两处漂移。
    /// ⚠️ 这一条**推翻**了本函数原先的一句判断：「地图空白处的点击……**不**回套——用户此刻
    ///    是在看地图，把视野拽走是抢控制权」。那句是**我加的**、不是用户裁定；用户看过实际
    ///    表现后明确要求回套，以本节为准。
    /// ⚠️ `_selectedRouteId === null` 时**直接返回、不回套**：那不是"取消"，是"本来就没选中"。
    ///    此时若也回套，用户每点一下地图（含拖完松手那次）都会被拽回全景，那才是真的抢控制权。
    function clearRouteSelection() {
        if (_selectedRouteId === null) return
        _selectedRouteId = null
        opsShell.routeSelected(null)
        // 与登录首拉（§7.4）走**同一条**路径 ⇒「取消后」与「刚进来」的几何结果必然相同。
        // 用 `_requestRoutesFit()` 而不是 `_fitRoutesToViewport()`：前者带"布局未就绪时补套"
        // （`_routeFitPending`），后者要直接读 `opsMap.width`。
        _requestRoutesFit()
    }

    // 只拉**两个视图共用**的两份数据；视图专属的请求（如机位）由视图自己连 `polled()`。
    // 顺序与拆分前一致：overview → pending → （视图的）机位。
    function _poll() {
        if (_apiBase === "") return
        _fetchOverview()
        _fetchPending()
        if (routeLayersEnabled) _fetchRouteTasks()
        opsShell.polled()
    }

    //---- 交接动作 ----
    // 动作统一成功即 _poll()（乐观刷新按钮态/landing_accepted，防 2s 轮询窗内重复点按 409 噪音）。
    // 弹框类动作带 onDone(success)：失败返回 false → 调用方保留弹框供重试（防瞬时失败后无入口再确认）。
    // 404 视为"已被他端处理"＝成功（幂等收口）。
    //
    // ‼️ 「成功码」**逐端点各读各的后端**，不共用一个数字（2026-10-06 修）。本文件三个弹框动作
    //    打的是 `Accept`/`Reject`/`Cancel`，三者都回 `200`；`Propose` 回的是 **`201 Created`**
    //    （`handlers/ops.go` 的 ROUTE 与 LANDING 两条成功路径都是 `StatusCreated`）。
    //    ⚠️ 这条**只能**逐端点回后端读，不能从"旁边三个动作判 200 且工作正常"推出来——
    //       它们本来就是不同的 handler。
    function _proposeHandover(taskId, phaseTo) {
        _post("/api/tasks/" + taskId + "/handover", { phase_to: phaseTo },
              function(status, data) {
                  // ⚠️ 这里原判 `status === 200`，而 `Propose` **从不回 200** ⇒ `_poll()` 一次都
                  //    没执行过，成功也落进 `console.warn`。上面那句"成功即 _poll() 防重复点按
                  //    噪音"因此**从未生效**：点完【移交降落指挥】后，按钮态与 `landing_accepted`
                  //    要等下一次 2s 轮询才变，那个窗口里再点一次就是一次 409。
                  if (status === 201) { _poll(); return }
                  // ‼️ 失败必须说出来（2026-10-06，审查 C1）。`Propose` 的每个 409 都带一句**各不相同**
                  //    的 `error`（已有生效中的交接 / 任务状态非 IN_FLIGHT / 尚未签入本航班 /
                  //    降落机场无操作员 / 降落机场不可推导…，见 `handlers/ops.go` 各分支），
                  //    而 `_send` 早把响应体解析好当第二参传下来了（本函数此前只接了第一个）。
                  //    只留 `console.warn` 一个状态码的后果不是"日志少一行"：操作员看到的是
                  //    **按钮点了没反应**，于是「闸拦住了」与「网线断了」在下游一模一样——
                  //    可这两件事该做的处置相反（等两秒再点 / 去给降落机场开操作员账号）。
                  //    成功路径**不弹框**：`_poll()` 刚把下一步入口变出来，弹框会盖住它。
                  //
                  // ‼️ 原因句走 `OpsCommon.handoverActionErrorText`（2026-10-06 审查 §1②订正）。
                  //    本处原自己拼过一份三元式，于是同一件事有了**两份实现**——而下面 `_acceptHandover`
                  //    那段注释恰恰自称"同一机制、单点保证"，这正是它自己警告的漂移形态。
                  //    两份实现的差别不是措辞：`status === 0`（`_apiBase` 为空或断网）时旧式给的是
                  //    「服务端未返回原因（**HTTP 0**）」，把"根本没发出去"说成"服务端没给原因"，
                  //    而库函数对同一格给的是正确的「操作未送达服务端，请重试」。
                  var reason = OpsCommon.handoverActionErrorText(status, data)
                  console.warn("OpsView propose", status, reason)
                  QGroundControl.showMessageDialog(opsShell, qsTr("移交未完成"), reason)
              })
    }
    // ‼️ 下面三个函数失败时**把服务端说的原因带出去**（2026-10-06，审查 C1 另半边）。
    //    端点各自的错误集合见 `OpsCommon.handoverActionErrorText` 的注释（五类，不止"未送达"）。
    //    `data` 一直都在——`_send` 早把它解析好当第二参传下来了（与 `_proposeHandover` 同一机制），
    //    此前只是被这三个函数的**单参签名**吞掉。故回调改成 `onDone(ok, errText)`：
    //    ⚠️ **恒传两个实参**（成功时 `errText` 是空串，不是把第二个参数整个省掉）——
    //       调用点一律用 `if (ok) return` 分流，别依赖 arity。
    //    ⚠️ 404 之外的失败**不再**一律报"未送达"，理由与后果逐条写在上面的库函数处。
    function _acceptHandover(handoverId, onDone) {
        _post("/api/handovers/" + handoverId + "/accept", null,
              function(status, data) {
                  if (status === 200) _poll()
                  else console.warn("OpsView accept", status, data ? data.error : "")
                  if (onDone) {
                      var ok = status === 200 || status === 404
                      // ‼️ 成功就**先收尾框**，再回调调用点（2026-10-10）。收尾放在这里而不是
                      //    各调用点，是因为这三个函数共有四个调用点（弹框两个按钮、卡片【签入】、
                      //    卡片【撤回】），漏掉任何一个都会让那个入口在成功后**多收一条假通知**
                      //    ——而这类漏项不会报错，只会表现为"每次成功都弹一句别人接管了"。
                      if (ok) _onHandoverActionSucceeded(handoverId)
                      onDone(ok, ok ? "" : OpsCommon.handoverActionErrorText(status, data))
                  }
              })
    }
    function _rejectHandover(handoverId, onDone) {
        _post("/api/handovers/" + handoverId + "/reject", { reason: "" },
              function(status, data) {
                  if (status === 200) _poll()
                  else console.warn("OpsView reject", status, data ? data.error : "")
                  if (onDone) {
                      var ok = status === 200 || status === 404
                      if (ok) _onHandoverActionSucceeded(handoverId)
                      onDone(ok, ok ? "" : OpsCommon.handoverActionErrorText(status, data))
                  }
              })
    }
    function _cancelHandover(handoverId, onDone) {
        _post("/api/handovers/" + handoverId + "/cancel", null,
              function(status, data) {
                  if (status === 200) _poll()
                  else console.warn("OpsView cancel", status, data ? data.error : "")
                  if (onDone) {
                      var ok = status === 200 || status === 404
                      if (ok) _onHandoverActionSucceeded(handoverId)
                      onDone(ok, ok ? "" : OpsCommon.handoverActionErrorText(status, data))
                  }
              })
    }

    /// 撤回/取消交接，**失败时给操作员可见反馈**。两个视图共用（`RomView` 与 `OpsView`）。
    ///
    /// ‼️ 为什么必须有这一层（2026-10-06 审查 §1③）：`_cancelHandover` 的 `onDone` 是**可选**的，
    ///    而它原先的**两个调用点一个都没传** ⇒ `if (onDone)` 整段跳过，失败只剩一行 `console.warn`。
    ///    后果与 `_checkinFromCard` 那段注释写的是同一个病，但更坏：
    ///      · `OpsView`：`actionConfirmDialog` 是**先 close 再派发**（`_execPendingAction` 随即
    ///        把 `_pendingAction` 置空）⇒ 框已关、又无新提示 ⇒ 与「撤回成功」在界面上**逐字相同**；
    ///      · `RomView`：本视图**没有任何弹窗设施**（见其卡片上那段注释）⇒ 按钮点了没反应。
    ///    而撤回失败最常见的两种恰恰**必须**说出来：403「仅提出方可撤回，或交接已处理」
    ///    （对方恰在你点确认的那两秒里签入了）与 500——不说，操作员就会反复重试一个已终结的交接。
    ///
    /// ‼️ 住骨架的理由与 `_checkinFromCard` 同：错误提示只有一套机制，而骨架是两个视图共同的
    ///    祖先 ⇒ 写在这里＝只写一份、两边同时有。各视图各写一份就会漏边——本轮漏的就是这一边。
    ///
    /// ⚠️ 用 `showMessageDialog` 而**不复用** `handoverDialog`（`_checkinFromCard` 那边复用了）：
    ///    两者的前提不同——`_checkinFromCard` 只在"名下还有这条待办"时才开框，因为那**有重试对象**；
    ///    而撤回失败的典型语义正是"这条已经不是你提的 PENDING 了"，多半已不在 `_handoverById` 里
    ///    ⇒ 开一个没有对象的框，它的按钮会 POST `/handovers/undefined/...`。故这里**只报不给重试**。
    function _cancelHandoverWithFeedback(handoverId) {
        _cancelHandover(handoverId, function(ok, err) {
            if (ok) return
            QGroundControl.showMessageDialog(opsShell, qsTr("撤回未完成"), err)
        })
    }

    /// 求一次交接弹框的锚点并记账。**两个打开点都先走这里**（`_checkinFromCard` 与
    /// `_notifyNewPending`）——各写各的会让"哪些入口定位"失去单一口径（同 `cardBottomY` 那条
    /// 注释的纪律）。
    ///
    /// ‼️ 结果落在 `[0, 骨架高]` 之外就判**无锚点**：`cardBottomYForTask` 如实回传几何，而卡片
    ///    滚出列表可视区时那个值是**负的**或**大于列表高**的。这类坐标会把弹框推出屏幕
    ///    （比"左上角"更糟——整个框看不见），故一律退回居中。
    ///
    /// ⚠️ 取值是**一次性**的（存进 `_handoverAnchorY`），与 `actionConfirmDialog` 的
    ///    `_confirmAnchorY` 同语义：弹框开着时列表若滚动，框**不**跟着走。改成绑定就得让
    ///    `_handoverAnchorY` 随 `_tasks` 重估，而命令式赋值又会打断绑定——两头不讨好。
    /// ⚠️ 时序上是安全的：`_notifyNewPending` 跑在 `_poll()` 的响应回调里，此刻 `_handoverById`
    ///    刚赋值、`tasks` 的绑定**还没重估**，读到的可能仍是上一批委托——但匹配判据是
    ///    `task_id`，新旧委托的 `task_id` 相同、位置也相同 ⇒ 读哪一批都对。
    function _setHandoverAnchor(taskId) {
        var fn = _handoverAnchorFn
        var y = (fn && taskId !== undefined && taskId !== null) ? fn(taskId) : -1
        _handoverAnchorY = (y >= 0 && y <= opsShell.height) ? y : -1
    }

    /// 卡片上的【签入】（`TaskListPanel.checkinRequested` 的唯一落点，**两个视图共用**）。
    ///
    /// ‼️ 为什么住骨架、而不是各视图各接一次：失败反馈只有一套机制——复用 `handoverDialog`
    ///    的 `_handoverActionError` 与它的「确认接管」重试入口。而 `actionConfirmDialog`
    ///    定义在 `OpsView.qml`（站点视图私有），RomView 那边**没有任何弹窗或错误提示设施**
    ///    ⇒ 各写一份的话，监控员侧签入失败就只剩 `console.warn`。骨架是两个视图共同的祖先，
    ///    写在这里=只写一份、两边同时有。
    ///
    /// ‼️ 这个入口同时是**缺口②（"关框即无再确认入口"）的修法**：待办到达时
    ///    `_notifyNewPending` 会自动弹框，但那个框关掉之后就再也不会弹（`_seenHandovers`
    ///    去重），而 `Dialog` 默认还允许点框外关闭 ⇒ 误关一次就永远签不进来，只能干等超时。
    ///    卡片上这一格是**常驻**入口，不依赖弹框出现过几次。
    ///
    /// ⚠️ 失败时若名单里已经没有这一条，**不开框**：那种情况说明它已被处理（`_poll()` 之后
    ///    界面已自洽），而一个没有对象的弹框，它的按钮会 POST `/handovers/undefined/accept`。
    function _checkinFromCard(handoverId, task) {
        if (handoverId === undefined) return
        _acceptHandover(handoverId, function(ok, err) {
            if (ok) return
            var h = task ? _handoverById[task.task_id] : undefined
            if (!h) return
            // 与弹框内 accept 失败那句**逐字相同**：两处同因同果，分开写就会漂移。
            // ‼️ 2026-10-06 起"同因"由 `OpsCommon.handoverActionErrorText` 单点保证（原因句共用），
            //    本行只留后缀——原先靠两处人工照抄一整句，后端每加一种错误就多一处可漂移的地方。
            _handoverActionError = err + qsTr("；仍失败请通知对方人工处理")
            _confirmHandover = h
            _setHandoverAnchor(h.task_id)
            handoverDialog.open()
        })
    }

    // 选中任务：**唯一写点**（地图 marker 与列表点击都走它），写状态与发信号成对出现。
    //
    // ‼️ 2026-09-29 用户裁定：点航班卡片要「在地图区域点亮该航班」，而地图的点亮机制是
    //    **按航线**走的（`routeRowsLit` / `routeRowsDimmed`），`_selectedRouteId` 同时还是
    //    航班列表的过滤器 ⇒ 于是这里**一并选中该航班所属航线**：地图点亮该航线、列表收缩到
    //    该航线、仪表切到该航班。收窄列表这个副作用用户明确接受（选的就是这个方案）。
    //
    // ⚠️ 三条不能这么写的地方（都不是风格问题，各自有具体的坏结果）：
    //    ① **不能改调 `selectRoute()`**：它是 **toggle** 语义（点同一行取消选中）。同一条航线上
    //       点第二张航班卡会命中 toggle 分支 ⇒ 把刚点亮的航线**取消**掉，地图反而全暗，
    //       而列表则收缩到……什么都不剩。症状是"点第二条航班界面就空了"，不报错。
    //    ② **不能顺手调 `_fitRouteToViewport()`**：`selectRoute` 里会套视野，但点卡片是
    //       **列表内**操作，用户可能刚把地图缩放到某处看细节，套视野会把它拽走。只点亮，不动视野。
    //    ③ **必须带 `routeLayersEnabled` 闸**：`_selectedRouteId` 不是 RomView 私有的，
    //       本文件后半那层飞机 marker 的可见性（`OpsCommon.visibleForSelection`）也吃它。
    //       站点视图（`routeLayersEnabled === false`）没有航线列表面板 ⇒ **没有点回来取消的入口**，
    //       在这里写进去就是个关不掉的过滤。今日该 marker 层的 model 已被
    //       `routeLayersEnabled ? … : []` 挡成空数组（所以站点视图眼下看不出差别），加这道闸
    //       是防将来接线一变就静默漏进去。
    //    ⚠️ 值真变时才写、才发信号：`_selectedRouteId` 一动，`romView._panelTasks` 就整表重算。
    function selectTask(task) {
        if (!task) return
        _selectedTaskId = task.task_id
        if (routeLayersEnabled) {
            var rid = task.route_id
            // `route_id` 缺失/为 null 时**保持现状**：写成 null 等于"清空选中"，而点一张
            // 查不到航线的卡片就把地图点亮清掉，是用户看不懂的连带动作。
            if (rid !== undefined && rid !== null &&
                (_selectedRouteId === null || Number(_selectedRouteId) !== Number(rid))) {
                _selectedRouteId = rid
                opsShell.routeSelected(_selectedRouteId)
            }
        }
        opsShell.taskSelected(task)
    }

    function _notifyNewPending(list) {
        for (var i = 0; i < list.length; i++) {
            var h = list[i]
            var hid = OpsCommon.handoverId(h)
            if (_seenHandovers.indexOf(hid) >= 0) continue
            _seenHandovers.push(hid)
            if (_seenHandovers.length > 200) _seenHandovers.shift()   // 防长会话无界增长（缓慢内存泄漏）
            _handoverActionError = ""
            _confirmHandover = h
            _setHandoverAnchor(h.task_id)
            handoverDialog.open()
        }
    }
    // 地图中心：首个任务的**航线起点**，否则全局设置位置兜底。
    // ‼️ 这里**不再读** `t.latest`（2026-12-03 用户裁定：QGC 的遥测只认 MAVLink 报文，
    //    后台轮询载荷不再携带遥测副本）。语义变化是刻意的：载具尚未建链时，地图落到
    //    航线起点（静态业务几何），而不是库里那行可能已经陈旧几小时的「最后位置」。
    //    「航线起点 ≠ 飞机当前位置」由此成为**明写**的取舍，不再靠 REST 兜底掩盖。
    function _firstTaskCoord() {
        for (var i = 0; i < _tasks.length; i++) {
            var t = _tasks[i]
            if (t.waypoints && t.waypoints.length) return QtPositioning.coordinate(t.waypoints[0].lat, t.waypoints[0].lon)
        }
        return null
    }

    //-------------------------------------------------------------------------
    // 顶部命令条：原样复用原主界面（FlyView）的 FlyViewToolBar —— Q 标（☰）打开完整
    // 工具菜单（mainWindow.showToolSelectDialog），含主状态/飞行模式/遥测指示器等原始
    // 部件。自定义工具（操作员名/时间/锁屏/全屏/视图专属控件）叠加在命令条中间空白区，
    // 不再单开右侧栏（原版中间区无 GuidedActionConfirm 时为空，可安全叠放）。
    //-------------------------------------------------------------------------
    Item {
        id: commandBarWrap
        anchors { top: parent.top; left: parent.left; right: parent.right }
        height: ScreenTools.toolbarHeight
        opacity: 0.8
        z: 100

        FlyViewToolBar {
            id:                 commandBar
            anchors.fill:       parent
            // 本视图无引导动作滑杆；GuidedActionConfirm 仅在有引导动作时才显示，置 null 安全
            guidedValueSlider:  null
            // 模式变更只能走本视图的业务流，不暴露工具条上的「飞行模式」按钮及其下拉。
            showFlightModeIndicator: false
            // 工具栏遥测指示器（GPS/电池/电调）的查询弹框贴本视图右栏 ——
            // 与设备状态条红绿灯查询窗同位置（用户 2026-12-06 要求）。
            dialogShell:        opsShell
            // 工具栏遥测指示器跟**选中的无人机**走，与右栏红绿灯同一口径——
            // 多机同屏时 `activeVehicle` 恒为最先建链那架，选任务不会切换它
            // （用户 2026-12-06 核对后要求）。选中机未建链 ⇒ null ⇒ 指示器空态。
            selectedVehicle:    opsShell._selectedVehicle
            // 多机选择器切的是 `activeVehicle`，与「选任务」是两个口径，本视图不显示；
            // 否则切了它，电池/GPS/螺旋桨并不会跟着变（用户 2026-12-06 定）。
            allowVehicleSelector: false
        }

        /// 右侧窗口按钮组须让开的遥测指示器区宽。窗口按钮的锚定与命令条可用宽的计算
        /// **共用这一个值**：两处各写一份 `6 + indicatorsWidth` 时，改一处忘一处就会
        /// 出现「按钮让开了、文字没让开」的重叠。
        readonly property real windowButtonsRightMargin: 6 + commandBar.indicatorsWidth

        // 自定义工具——靠右停放（操作员名 + 时间 + 视图专属控件），
        // 锚到最右侧全屏/锁屏按钮组的左边。外层加深色圆角底条，
        // 保证白色文字/白色对勾在命令条浅底上清晰可见。
        Rectangle {
            id: extrasBar
            anchors { right: commandBarWindowButtons.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
            height: ScreenTools.defaultFontPixelHeight * 3
            width: commandBarExtras.width + 24
            radius: 6
            color: "transparent"

            Row {
                id: commandBarExtras
                anchors.left: parent.left; anchors.leftMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                visible: AuthController.loggedIn

                //-------------------------------------------------------------------------
                // 窄屏自适应（2026-11-25 用户方案；前一版「按平台字号整体放大」已否决并回退）
                //-------------------------------------------------------------------------
                // 进视图时按**实测字宽**算间距档与显隐：字号由设置参数（`uiScalePercent` ×
                // `fontScalePercent`）决定，本块只做适配，**不改字号**、**不加新配置参数**。
                // 退让顺序（用户 2026-11-25 裁定，按此顺序逐级，不许换行）：
                //   ① 间距 12 → 8 → 6（各项之间**始终保留间隔**，6 px 为下限）
                //      首档由 18 收到 12（2026-11-25 手机实测：「各按钮间距有点大」）
                //   ② 去掉「操作员」
                //   ③ 去掉「日期时间」
                //   ④ 再不够**不再处理**（已知极限：会压到左侧 Q 标/主状态/飞行模式上）
                // ‼️ 间距是**绝对像素**，不随 `fontScalePercent` 缩放：放大字号时若间距同步
                //    放大，等于把"缝吃掉的宽度"再翻一倍（2026-11-24 手机实测教训）。
                // ‼️ 不只"进入时算一次"：左侧原生区（建链后冒出飞行模式指示器）与右侧遥测
                //    指示器都会变宽 ⇒ 这里做成绑定重算，对外仍是三个**稳定状态位**。
                // ‼️ 宽度未就绪（进入首帧全为 0）⇒ 一律按"全显示 + 最宽间距"，避免闪一下。
                readonly property real _scale:   ScreenTools.uiTextScaleFactor
                readonly property real _fontPx:  Math.round(13 * _scale)
                readonly property var  _spacings: [12, 8, 6]

                FontMetrics {
                    id: _extrasFm
                    font.pixelSize: commandBarExtras._fontPx
                    font.bold: true
                }

                /// 可用宽 = 命令条宽 − 左侧原生区 − 右侧窗口按钮 − 遥测指示器 − 左右边距；
                /// 布局没算出宽度时返回 -1（见 `_plan` 的兜底）。
                readonly property real _available: {
                    if (commandBarWrap.width <= 0 || commandBar.leftPanelWidth <= 0
                            || commandBarWindowButtons.width <= 0) {
                        return -1
                    }
                    return Math.max(0, commandBarWrap.width
                        - commandBar.leftPanelWidth
                        - commandBarWindowButtons.width
                        - commandBarWrap.windowButtonsRightMargin
                        - 24)
                }

                readonly property real _operatorW: _extrasFm.advanceWidth(operatorText.text)
                /// 时钟宽度取**定长样串**：格式固定但数字字宽不等，逐秒量真实文本会让
                /// 间距档在阈值上每秒跳一次（整排左右晃）。
                readonly property real _clockW: _extrasFm.advanceWidth("8888年88月88日 88:88:88")
                readonly property real _extrasW: extrasLoader.implicitWidth

                function _fitsSet(showOperator, showClock, spacing) {
                    var w = (showOperator ? _operatorW : 0)
                          + (showClock ? _clockW : 0)
                          + _extrasW
                    var n = (showOperator ? 1 : 0) + (showClock ? 1 : 0) + (_extrasW > 0 ? 1 : 0)
                    return w + spacing * Math.max(0, n - 1) <= _available
                }

                readonly property var _plan: {
                    if (_available < 0) {
                        return { spacing: _spacings[0], showOperator: true, showClock: true }
                    }
                    // 三档显隐：全显示 → 去操作员 → 再去日期时间；每档内先试宽间距
                    var sets = [[true, true], [false, true], [false, false]]
                    for (var i = 0; i < sets.length; ++i) {
                        for (var s = 0; s < _spacings.length; ++s) {
                            if (_fitsSet(sets[i][0], sets[i][1], _spacings[s])) {
                                return { spacing: _spacings[s],
                                         showOperator: sets[i][0], showClock: sets[i][1] }
                            }
                        }
                    }
                    return { spacing: _spacings[2], showOperator: false, showClock: false }
                }

                readonly property real _spacing:      _plan.spacing
                readonly property bool _showOperator: _plan.showOperator
                readonly property bool _showClock:    _plan.showClock

                spacing: _spacing

                // 当前日期时间（中国习惯 yyyy年MM月dd日 hh:mm:ss），每秒刷新
                property date nowTime: new Date()
                Timer {
                    interval: 1000; repeat: true; running: AuthController.loggedIn
                    onTriggered: commandBarExtras.nowTime = new Date()
                }

            Text {
                id: operatorText
                anchors.verticalCenter: parent.verticalCenter
                visible: commandBarExtras._showOperator
                color: "#e6edf7"
                font.pixelSize: commandBarExtras._fontPx; font.bold: true
                text: qsTr("操作员：") + (AuthController.displayName !== "" ? AuthController.displayName : AuthController.currentUser)
            }

            // 当前年月日时分秒（操作员与视图专属控件之间）
            Text {
                id: clockText
                anchors.verticalCenter: parent.verticalCenter
                visible: commandBarExtras._showClock
                color: "#e6edf7"
                font.pixelSize: commandBarExtras._fontPx; font.bold: true
                text: Qt.formatDateTime(commandBarExtras.nowTime, "yyyy年MM月dd日 hh:mm:ss")
            }

            // 视图专属控件注入槽（站点视图：出站/进站、机位朝向；监控员视图：留空或自有控件）。
            // ‼️ 槽位对两个视图**对称**：骨架不给任何一方开小灶，谁都不必改本文件就能挂控件。
            // 展开后的根项是 `Row`：本 Row 的 spacing 只作用于"操作员↔时钟↔扩展区"这三段；
            // 扩展区**内部**的间距归子类自己管（见 `OpsView.qml` 的同名注释）。
            Loader {
                id: extrasLoader
                anchors.verticalCenter: parent.verticalCenter
                sourceComponent: opsShell.commandBarExtras
            }

        }
        }

        // 窗口控制（全屏/锁屏）靠屏幕右侧——与 Q 图标同组件（QGCToolBarButton logo:true）
        // 同尺寸契约（icon 高 = defaultFontPixelHeight*2，按钮高 = 3×行高），透明背景 SVG 徽标。
        // 右距让开 FlyViewToolBar 自带的载具遥测指示器区（电池/卫星/RSSI 等）：那排图标
        // 铺在命令条最右端，若不避让会与扩展区的操作员名/勾选控件叠在一起。让位宽度取实际
        // 占宽而非常数——指示器数量随载具状态变（无载具时≈0，建链后整排出现）。
        // extrasBar 锚在本行的 left，故一并跟着让位。
        Row {
            id: commandBarWindowButtons
            anchors {
                right:         parent.right
                rightMargin:   commandBarWrap.windowButtonsRightMargin
                verticalCenter: parent.verticalCenter
            }
            spacing: 4
            visible: AuthController.loggedIn

            QGCToolBarButton {
                anchors.verticalCenter: parent.verticalCenter
                icon.source:  "/res/OpsFullScreen.svg"
                logo:         true
                onClicked: {
                    if (mainWindow.visibility === Window.FullScreen) mainWindow.showNormal()
                    else mainWindow.showFullScreen()
                }
            }
            QGCToolBarButton {
                anchors.verticalCenter: parent.verticalCenter
                icon.source:  "/res/OpsLockScreen.svg"
                logo:         true
                onClicked:    AuthController.lockScreen()
            }
        }
    }

    //-------------------------------------------------------------------------
    // 主体：左侧地图+仪表（flex:1） / 右侧边栏（15–20% × 窗口宽 × 缩放因子）
    //-------------------------------------------------------------------------
    Item {
        id: body
        anchors.fill: parent

        //---- 左侧：地图 ----
        FlightMap {
            id: opsMap
            anchors.fill: parent
            allowGCSLocationCenter:     false
            allowVehicleLocationCenter: false
            planView:                   false
            // 优先级：用户手动平移 > §7.4 套出全部航线 > 本站坐标（站点视图）> 模板缺省。
            // 监控员视图的 `_tasks` 恒 0 行（`overview?view=route`），没有 §7.4 那一段它就会
            // 停在模板缺省（本机 = 出厂默认苏黎世）。见 `_routeFitCenter` 的声明处。
            // ⚠️ `zoomLevel` 去掉了 `routeLayersEnabled &&` 前缀：站点视图现在也用 §7.4 定比例尺
            //    （用户诉求「完整显示当前所有航线」）。没有它，站点视图会停在
            //    `_tasks.length ? 14 : 17` 这个**与航线范围无关**的固定值上。
            zoomLevel:                  _routeFitZoom > 0
                                        ? _routeFitZoom
                                        : (_tasks.length ? 14 : QGroundControl.flightMapInitialZoom)
            // ‼️ 首项「跟随首个任务」**加了** `routeLayersEnabled &&` 前缀，不是顺手加的：站点视图的
            //    center 现在由 §7.4 钉在本站（用户诉求「地图中心设置为当前登陆站点」），而
            //    `_firstTaskCoord()` 给的是首个任务的**航线起点**——两条语义不能共存，留下的是用户点名
            //    的那条。加前缀而不是删掉整个分支，是为了让监控员视图**逐字不变**：它 `_tasks`
            //    恒 0 行、这分支从未生效过，但"从未生效"是**实测结论不是结构保证**，不能拿它当
            //    删除的理由（哪天 `view=route` 有数据了，行为就变了）。
            center:                     routeLayersEnabled && _mapFollowFirst && _firstTaskCoord() !== null
                                        ? _firstTaskCoord()
                                        : (_mapManualCenter !== null
                                           ? _mapManualCenter
                                           : (_routeFitCenter !== null
                                              ? _routeFitCenter
                                              // 站点视图在**一条航线都没有**（套不出视野）时的落点：
                                              // 中心仍是本站，只是比例尺走上面那条与范围无关的固定值。
                                              : (_mySiteCoord !== null
                                                 ? _mySiteCoord
                                                 : (QGroundControl.flightMapPosition.isValid
                                                    ? QGroundControl.flightMapPosition
                                                    : QtPositioning.coordinate(31.2, 121.5)))))
            // 用户平移地图：先冻结当前中心（此时仍=跟随值，无跳变）再退出跟随，
            // 顺序不可颠倒（先退跟随会回落到 GCS 位置兜底，画面跳变）。
            onMapPanStart: { _mapManualCenter = opsMap.center; _mapFollowFirst = false }
            onMapPanStop:  { _mapManualCenter = opsMap.center }
            // 数据早于布局到达时的补套（见 `_routeFitPending` 的长注释）。两个方向都挂：
            // 布局可能先给宽后给高，只挂一个会漏。
            onWidthChanged:  if (_routeFitPending) _requestRoutesFit()
            onHeightChanged: if (_routeFitPending) _requestRoutesFit()

            // 本站机位范围圈 —— **站点视图**用。
            // 用户 2026-09-23：「在当前登陆站点显示一个能够圈进所有机位范围的圆圈」，
            // 同日改口径：「改为以站点坐标为中心，圈住各个机位，圆圈用虚线」。
            // ‼️ 声明在**航线之前**：QML 里先声明的 item 在地图**下层**。它是背景性的范围
            //    提示，压住航线或飞机 marker 就成了干扰。
            // ‼️ 为什么不是 `MapCircle`（QGC 有 4 处裸先例，属性写法也对得上）：QtLocation 的
            //    `MapCircle` 边框**只有** width/color，**没有任何虚线能力**
            //    （`grep -i dash .../QtLocation/plugins.qmltypes` 返回空）⇒ 做不出要的虚线。
            //    唯一可行路径是 `MapQuickItem` + `Shape`：虚线 = `ShapePath.DashLine` +
            //    `dashPattern`（先例：同目录 `SlotLayout.qml` 的机位卡空心虚线，但在**地图里**
            //    没有先例，故另开探针实测过类型与属性名）。
            // ‼️ 代价：`sourceItem` 是**屏幕像素**空间，半径得自己除以米/像素 —— 这恰好与
            //    「最小像素尺寸」是同一件事，两者合并进 `_slotRangeDiaPx` 一次算完。
            //    ⇒ 圆随缩放**重估**靠的是那条绑定的依赖注册，不再是 MapCircle 的 `radius`。
            // ⚠️ 它不是 `MapItemView`：单个 item（不是 model 驱动），没有"委托整体重建"那类
            //    抖动；但 `coordinate` / 尺寸仍是绑定，同样靠 `_slotRangeCircle` 的**身份稳定**
            //    （视图侧按几何指纹维护）来避免每 2s 重算。
            MapQuickItem {
                objectName: "slotRangeCircle"
                // ‼️ 三个条件缺一不可：`routeLayersEnabled` 是视图闸（监控员视图不显示范围圈）；
                //    `> 0` = 没有可画的圆（无数据 / 地图未就绪 / mpp 无效，见 `_slotRangeDiaPx`）；
                //    `<= 上界` = 大到没有信息量，**不画**（判读见 `_maxSlotCircleDiameterPx`）。
                //    上界那个条件同时还挡住了"几十万像素的 Shape"这条卡顿路径——`visible:false`
                //    的 item 不渲染，`sourceItem` 也就不会生成几何。
                visible: !opsShell.routeLayersEnabled
                         && opsShell._slotRangeDiaPx > 0
                         && opsShell._slotRangeDiaPx <= opsShell._maxSlotCircleDiameterPx
                coordinate: {
                    var c = opsShell._slotRangeCircle
                    return c ? QtPositioning.coordinate(c.lat, c.lon)
                             : QtPositioning.coordinate(0, 0)
                }
                // 圆心 = 站点 ⇒ 锚点取 `sourceItem` 的**正中心**。直径变了锚点必须跟着变，
                // 否则圆会偏心（此处是绑定，自动跟随）。
                anchorPoint: Qt.point(opsShell._slotRangeDiaPx / 2, opsShell._slotRangeDiaPx / 2)
                sourceItem: Shape {
                    width:  opsShell._slotRangeDiaPx
                    height: opsShell._slotRangeDiaPx
                    ShapePath {
                        // 用户 2026-09-23：「圆圈用虚线」。`DashLine` 是**唯一**能出虚线的枚举
                        //（`ShapePath` 只有 SolidLine / DashLine / 无描边三种）。
                        strokeStyle: ShapePath.DashLine
                        // ⚠️ 单位是**线宽倍数**不是像素（Qt 文档：pattern is specified in units
                        //    of the pen width）⇒ 配合下面的 strokeWidth: 2，实得 10 px 实 / 8 px 空。
                        //    改 strokeWidth 会连带改虚线密度，别把它当成两个独立的旋钮。
                        dashPattern: [5, 4]
                        // 用户 2026-10-03：「把站点的虚线圆圈改成白色虚线」⇒ 由 #ffd400（琥珀）改白。
                        // ⚠️ 只动了**颜色**这一个值：线宽 2、`dashPattern [5,4]`、空心
                        //    （`fillColor: transparent`）都与改前逐字相同 ⇒ 虚线段长与线宽没变。
                        // ⚠️ 白色在卫星底图上够不够显眼**没实测**（改前那版琥珀也没做过对比度
                        //    实测，是"亮而不荧光"的意图挑选）。真机若发灰/看不清，旋钮就是这一个值。
                        // ‼️ 别拿 `SlotLayout.qml` 机位卡上那两条虚线当参照 —— 那是**卡片**上的
                        //    （颜色走 `_style.outline` / `_style.mark`），与本圈各改各的。
                        strokeColor: "#ffffff"
                        strokeWidth: 2
                        // 空心圈：实心填充会盖住底图上的地形与航线。**别改成半透明填充**——
                        // 那在深色卫星底图上只会让圈与底图的对比度下降。
                        fillColor: "transparent"
                        PathAngleArc {
                            centerX: opsShell._slotRangeDiaPx / 2
                            centerY: opsShell._slotRangeDiaPx / 2
                            // `- 1` 给 2 px 线宽留半个线身，让描边整个落在 `sourceItem` 内
                            //（超出去的会被 item 边界裁掉）。`max(0, …)` 防直径极小时的负数。
                            radiusX: Math.max(0, opsShell._slotRangeDiaPx / 2 - 1)
                            radiusY: Math.max(0, opsShell._slotRangeDiaPx / 2 - 1)
                            startAngle: 0
                            sweepAngle: 360
                        }
                    }
                }
            }

            //-----------------------------------------------------------------
            // 轨迹线 —— 全部**已建链**载具各一条（**仅站点视图**）
            // ‼️ 2026-09-29 起吃 `routeLayersEnabled` 闸（用户要求：「在 RomView 中，只显示箭头，
            //    不显示轨迹」）：监控员视图看的是**航线与航班态势**，飞机在哪由 L3 的箭头 marker
            //    表达就够，历史轨迹属于站点侧的联调信息。
            //    ⚠️ 判据方向：与本层**同向**的是另两个**站点视图**层——航路（`_taskGeom`）与
            //    无人机 marker（`_tasks`），同为 `routeLayersEnabled ? [] : …`；**反向**的是
            //    L1/L2/L3 三层（航线 / 选中点亮 / 航班 marker），写成 `? … : []`（监控员视图吃）。
            //    ⚠️ 闸用**清空 model**、不用 `visible: false`：本文件对"这个视图不要这一层"一律
            //    这么写（其余五处同款），因为 `MapItemView` 的委托是**直接注册进地图**的，
            //    `visible` 管不到它们（详见 L1 上方那段长注释）。
            // ‼️ 数据源是 `QGroundControl.multiVehicleManager.vehicles`（**真实** MAVLink 载具），
            //    不是 `_tasks` / `_routeDevices`——那两个是后端 REST 的投影、按 2 s 轮询跳变；
            //    轨迹是**逐帧**的东西，只有载具侧的 `TrajectoryPoints` 有它。
            //    ⇒ 这也正是「OpsView 里飞机轨迹不出现」的根因：本文件此前**从未引用过**
            //      `trajectoryPoints`（全文件零引用）。
            // ‼️ `TrajectoryPoints` 是**纯内存、不落库**的（`Vehicle.h:155`，`CONSTANT` 属性），
            //    且**只在解锁(armed)期间记录**：`Vehicle::_updateArmed`（`Vehicle.cc:1246`）
            //    在转 armed 时 `start()`、转 disarmed 时 `stop()` ⇒ 未起飞的载具这条线天然是空的，
            //    **不要**在这里再加一道"是否在飞"的判据。抽稀也由它自己做
            //    （2 m / 1.5°，`TrajectoryPoints.h:40-41`）。
            // ‼️ 参照实现 = `src/FlyView/FlyViewMap.qml:239-260`（用户点名的那份，已在 FlyView
            //    实测通过）。与它的**唯一差别**：FlyView 只画**当前选中**载具一条
            //    （靠 `onActiveVehicleChanged` 换 `Connections.target`），这里按 model **展开成
            //    每条一架** ⇒ "换车时全量重取"那件事改由 `Component.onCompleted` /
            //    `on_TpsChanged` 承担（FlyView 那份由 `Connection` 的 target 变化承担）。
            //-----------------------------------------------------------------
            // ‼️ `MapItemView` 而非裸 `Repeater`——理由见 L1 上方的长注释：**晚于地图创建**的
            //    `MapPolyline` 不会被注册进地图（`path` 有值、`pathLength()` 正确、QML 零报错，
            //    就是一条线都不画）。
            MapItemView {
                model: opsShell.routeLayersEnabled ? [] : QGroundControl.multiVehicleManager.vehicles
                delegate: MapPolyline {
                    id: trajLine
                    line.width: 3
                    line.color: OpsCommon.trajectoryColor(index)
                    z: QGroundControl.zOrderTrajectoryLines
                    // ‼️ `path` **故意不给绑定**（对照本文件里其它几个 `MapPolyline` 都是
                    //    `path: …` 绑定）：轨迹靠 `onPointAdded` **增量** `addCoordinate()` 追加，
                    //    而绑定会在下一次重估时把已追加的点**整体覆盖掉**。
                    //    FlyView 那份同样是命令式赋值（`FlyViewMap.qml:250`），也没有绑定。
                    path: []
                    // ‼️ 角色名是 **`object`** 不是 `modelData`：`vehicles` 是 `QmlObjectListModel`，
                    //    它有两个角色 ⇒ `modelData` 会是 `QVariantMap` 而非 `Vehicle`。
                    //    逐条理由见 `OpsView.qml:662-677`，以及下面 L3 marker 的同款注释。
                    readonly property var _tps: object ? object.trajectoryPoints : null
                    // 全量重取（`list()`：`TrajectoryPoints.h:18`）。`path` 无绑定 ⇒ 幂等，
                    // 重复调用无害，所以下面两条触发路径可以重叠。
                    function _reset() { path = _tps ? _tps.list() : [] }
                    // ‼️ 两条触发路径**都要**，缺一条就是个静默错误：
                    //    · `Component.onCompleted` 覆盖"**委托出生时**车上已有历史轨迹"
                    //      （委托随 `vehicles` 增删重建）；
                    //    · `on_TpsChanged` 覆盖"`object` **晚到**或被复用"——`QQmlDelegateModel`
                    //      会把销毁的委托回收再派给别的行，只写前者的话，被复用的那条线会
                    //      **停在上一架飞机的轨迹上**（而界面看起来完全正常）。
                    //    ⚠️ 处理器名是 `on_TpsChanged` 不是 `on_tpsChanged`（下划线后首字母大写）。
                    //       这不是照文档推的：同仓 `FlyViewMap.qml:33` 声明
                    //       `property var _activeVehicleCoordinate`、`:184` 用
                    //       `on_ActiveVehicleCoordinateChanged`，声明与处理器在同一文件里共存。
                    Component.onCompleted: _reset()
                    on_TpsChanged: _reset()
                    Connections {
                        target: trajLine._tps
                        // 三个信号与 `TrajectoryPoints.h:26-29` 一一对应。
                        function onPointAdded(coordinate) {
                            trajLine.addCoordinate(coordinate)
                        }
                        // `updateLastPoint` 改的是**最后一个点**（原地更新，抑制静止时的抖动）。
                        // ⚠️ 这里加了长度守卫，**不是**照抄 `FlyViewMap.qml:257` 的裸减法：
                        //    空数组时 `pathLength()-1` 是 -1，会不会崩只取决于 Qt 对越界的容忍度
                        //    ——不该把"Qt 恰好不崩"当成保证。
                        function onUpdateLastPoint(coordinate) {
                            if (trajLine.pathLength() > 0) {
                                trajLine.replaceCoordinate(trajLine.pathLength() - 1, coordinate)
                            }
                        }
                        function onPointsCleared() { trajLine.path = [] }
                    }
                }
            }

            // 航路（全部任务 waypoints 连线）——**站点视图**用。
            // 监控员视图改吃航线缓存（下面的 L1），此处置空数组即可：Repeater 的 model 为
            // 空时**不创建任何项**，没有"隐藏但仍在"的残留（`visible: false` 才会留下不可见项）。
            // ‼️ `MapItemView` 而非裸 `Repeater`——理由见 L1 上方的长注释。
            // ‼️ 吃 **`_taskGeom`** 而不是 `_tasks`：航线画的是航点，与 `latest` 遥测无关，
            //    而吃 `_tasks` 会让飞机每动一次就整条线销毁重建（每 2s）。`_taskGeom` 由
            //    `_rebuildTaskGeom()` 按**几何指纹**维护，航点不变就保持数组身份。
            //    ⚠️ 元素只有 `task_id`/`route_id`/`waypoints`——**没有 `latest`**，
            //       所以这里（以及今后往 delegate 里加的东西）不能引用任务的位置/状态；
            //       要位置/状态就用下面吃 `_tasks` 的那个 marker `MapItemView`。
            MapItemView {
                model: opsShell.routeLayersEnabled ? [] : _taskGeom
                delegate: MapPolyline {
                    line.width: 2
                    line.color: "#00bfff"
                    path: modelData.waypoints ? modelData.waypoints.map(
                              function(wp) { return QtPositioning.coordinate(wp.lat, wp.lon) }) : []
                }
            }

            // 无人机 marker —— **站点视图**用（吃 `overview` 的 task）
            // ‼️ `MapItemView` 而非裸 `Repeater`——理由见 L1 上方的长注释。
            MapItemView {
                model: opsShell.routeLayersEnabled ? [] : _tasks
                delegate: MapQuickItem {
                    id: siteMarker
                    // ‼️ 位置**只吃报文**（用户 2026-09-24 报障：「飞机图标不会在 OpsView 中
                    //    出现」；2026-10-03 进一步裁定「位置/箭头/方向/轨迹都从 mavlink 报文来，
                    //    不是取数据库」）。本 delegate 的 `coordinate` 只来自 `_veh.coordinate`；
                    //    2026-12-03 起后端轮询载荷也不再携带 `latest` 遥测副本，库里没有第二个位置源。
                    //    ‼️ 2026-10-03 已把 `OpsCommon.resolvePosition` 里那条 REST 兜底**删掉**：
                    //    库是报文的派生副本，报文读不到库里也没有新值 ⇒ 兜底只会画出假 marker。
                    //    ⇒ 本 marker **没有位置就不画**（下面 `visible` 那条）。
                    // ‼️ 下面两段与 L3（监控员视图）marker **逐条同构**，是同一处坑：
                    //    · `vehicles` 必须在**绑定表达式里**读一次当实参传进去（`.pragma library`
                    //      里函数体读属性**不注册绑定依赖**，见 `OpsCommon.js` 头部）；
                    //    · `vs.count` 那一读是**依赖注册**不是短路优化：`vehicles` 在
                    //      `MultiVehicleManager.h:22` 上是 `CONSTANT`，只读它这个绑定**永不重估**
                    //      ⇒ 载具建链后 marker 永远找不到 Vehicle，而界面看起来完全正常；
                    //    · `_veh.coordinate` 同理必须在**实参位置**读，否则 MAVLink 位置一变
                    //      这个绑定不重估，marker **永远停在第一帧**。
                    readonly property var _veh: {
                        var vs = QGroundControl.multiVehicleManager.vehicles
                        if (!vs || vs.count === 0) return null
                        return OpsCommon.matchDeviceToVehicle(modelData, vs)
                    }
                    readonly property var _pos: OpsCommon.resolvePosition(
                                                     _veh, _veh ? _veh.coordinate : null)
                    // 无载具 / 坐标无效 ⇒ **不画**（与 L3 同一判据）。**没有库兜底**（2026-10-03 裁定）。
                    visible: _pos !== null
                    coordinate: _pos !== null
                                ? QtPositioning.coordinate(_pos.lat, _pos.lon)
                                : QtPositioning.coordinate(0, 0)
                    anchorPoint: Qt.point(12, 12)
                    // 填色：出站黄 / 进站绿，**告警优先**（用户 2026-10-02 裁定；三档告警各自的
                    // 理由与"为什么逐档列举"见 `OpsCommon.siteMarkerColor`）。
                    // ‼️ `opsShell._outbound` / `_inbound` / `_mySiteId` / `_now` / `_handoverById`
                    //    必须在这个**绑定表达式里**读一次、作为实参传进去：`OpsCommon` 是
                    //    `.pragma library`，函数体内读属性**不注册绑定依赖**（见该文件头部）⇒
                    //    写成内部读取的话，勾选/取消勾选时**地图颜色不跟着变**、交接超时红
                    //    永远不出现，而界面看起来完全正常。
                    readonly property color _markerColor: OpsCommon.siteMarkerColor(
                                                             modelData,
                                                             opsShell._outbound, opsShell._inbound,
                                                             opsShell._mySiteId, opsShell._handoverById,
                                                             opsShell._now,
                                                             OpsCommon.isLandedOnGround(_veh ? _veh.flying : undefined))
                    // 加密**上行灯点**（规范 §3.1.1 节末「界面灯」）：与任务卡灯点**同一规则、
                    // 同一套颜色**（`OpsCommon.uplinkLightKey/Color/DotStyle/DotColor`）。
                    // 两条视觉通道：颜色 = 链路档；实心 = 本端持该机指令权，空心环 = 无权限仍画
                    // （环色仍是链路档）；`off` / 有权时的 `gray`（从未建链）不画。
                    // ‼️ 箭头本体的颜色已被"出站黄 / 进站绿 / 告警"占用（`siteMarkerColor`），
                    //    上行档因此画在**机号标签**里，**不得**去改 `_markerColor` 的语义。
                    // ‼️ `opsShell._now` 那一读是**依赖注册**（理由见任务卡同一段注释）。
                    readonly property int _uplinkDeviceID: _veh ? _veh.deviceID() : 0
                    readonly property var _uplinkLight: {
                        var tick = opsShell._now
                        if (_uplinkDeviceID <= 0 || typeof cryptoController === "undefined") return null
                        return cryptoController.uplinkLight(_uplinkDeviceID)
                    }
                    readonly property string _uplinkKey: OpsCommon.uplinkLightKey(_uplinkLight)
                    // ‼️ 图标（箭头）与编号标这两块，与 L3（监控员视图）marker **基本重复**，
                    //    是**刻意**重复的（同上面 `_veh`/`_pos` 那两段）。不抽共用组件的理由：
                    //    抽了就会让监控员视图跟着站点视图的改动一起变，而两者本就可以各自演进。
                    //    ⚠️ 两处**并非逐字同款**：`text:` 的回退链长度不同（本处两级、L3 三级，
                    //    各自那段注释里有说明）。除这一行外其余逐字相同。
                    //    ‼️ **改一处要回头看另一处**——两边漂移的表现是"同一系统里两个视图的飞机
                    //    长得不一样"，没有任何报错。
                    sourceItem: Item {
                        // ‼️ 本项宽度是**「图标 + 编号标」整块**，不是图标的 24：命中区要盖住两者
                        //    （理由见下面 MouseArea）。`anchorPoint` 是 (12,12) 而图标仍从 (0,0)
                        //    起画 ⇒ 只把本项撑宽**不会移动**图标，标注落点不受影响。
                        width: 24 + 3 + siteLabelBox.width
                        height: 24
                        // 图标 = QGC 缺省的地图飞机图标（`src/FlightMap/Images/vehicleArrowOpaque.svg`，
                        // `FirmwarePlugin.h:327` 的 `vehicleImageOpaque()`）的**两个填充三角**。
                        // ‼️ 用 `Shape` 自绘而**不是** `Image` + `MultiEffect` 染色：后者要过 shader，
                        //    而"多色 SVG 到底有没有被压成单色"会变成只能靠肉眼验的隐含前提
                        //    （原图是**硬编码三色红**）。这里只取两个填充三角、去掉原来那两条深红
                        //    描边 —— 描边是多色硬编码的，去掉才能按归属染色。
                        //    path 坐标与上游 SVG **逐字相同**，便于日后与上游比对。
                        // ‼️ 顶点在 (35.5, 2.118) ⇒ **机头朝正北**，故 `rotation` 就是航向本身。
                        //    ⚠️ **不要**叠 −90°：站点机位图那个 `_airplanePath` 机头朝**右**、
                        //    需要 −90°，两者朝向约定相反，别把那边的手法照搬过来。
                        Item {
                            width: 24; height: 24
                            // ‼️ 航向旋转放在**这一层**，不放 `Shape` 上：`Shape` 内部那层
                            //    `Scale`（72→24）与 `rotation` 谁先作用取决于 Qt 的变换合并顺序，
                            //    "绕原点还是绕中心"会因此不同。在外层转，只绕 24×24 的中心，没有歧义。
                            // 航向取**报文**（ATTITUDE.yaw → `Vehicle::heading`）。
                            // ‼️ 依赖落在这里读 `_veh.heading.rawValue` 上 —— 挪进函数体就不注册
                            //    依赖，机头会永远朝第一帧的方向（同 `_veh` 的注释）。
                            // ⚠️ `heading` 缺失/NaN 时回 0（正北）：NaN 不是合法角度，
                            //    不能直接传给 `rotation`（同族坑见 `qml-nan-to-int-property-becomes-1`）。
                            rotation: {
                                var h = _veh ? _veh.heading.rawValue : NaN
                                return (typeof h === "number" && !isNaN(h)) ? h : 0
                            }

                            Shape {
                                width: 72; height: 72
                                // 原图 viewBox 是 72×72，缩到 24。用 `Scale` 而不是把 path 里的
                                // 数字改小——改了数字就再也看不出它来自哪个图标了。
                                transform: Scale { origin.x: 0; origin.y: 0; xScale: 1 / 3; yScale: 1 / 3 }

                                // 白边（2026-10-03 加）：一条**白色剪影**垫在最底下，形状就是上游
                                // `vehicleArrowOpaque.svg` 里那块飞镖轮廓（上面两条填充三角正是
                                // 从它里面抠出来的，边缘内缩 0.5 单位）。垫在下面 ⇒ 填充的 path 与
                                // 坐标一像素没动，也不像"给填充描白边"那样在两边的宽度里各吃一半。
                                // ⚠️ 但这**不等于**"状态色一点没少"。离屏探针（QSvgRenderer 渲染
                                //    24×24，改前 / 本档两图逐像素比）实测：
                                //      近白像素         0 → 111
                                //      "明显偏黄"像素  250 → 182（−27%）
                                //    掉的**全在尖端与薄边**——那些像素覆盖率本就不足四成，原先与
                                //    透明底混出接近纯色的值，现在改成与白混。填充的**几何范围没变**，
                                //    变的是边缘混色的对象。
                                // ⚠️ 单位是 72 制的 path 坐标，父级那层 Scale 缩 1/3 之后才是视觉值
                                //    ⇒ 视觉白边 ≈ (0.5 + 8÷2) ÷ 3 ≈ 1.5 px。
                                // ⚠️ RoundJoin：36.87° 的翼尖用斜接会拉出 3.2 倍尖刺（同上游 SVG）。
                                ShapePath {
                                    fillColor: "#ffffff"
                                    strokeColor: "#ffffff"
                                    strokeWidth: 8
                                    joinStyle: ShapePath.RoundJoin
                                    PathSvg { path: "M36 0 0 72l36-18 36 18z" }
                                }
                                ShapePath {
                                    fillColor: siteMarker._markerColor
                                    strokeColor: "#ffffff"
                                    // 本条填充**常态不描边**（图标的白边由上面那条白色剪影负责，
                                    // 不占填充面积）：同样 3px 在圆点上只占周长 12.5%，在这条
                                    // **尖三角形**上会把填充色糊掉。L3 那边为这一档做过离屏探针
                                    // （实测「状态色只剩 19%、其余全被白边盖住」，图标看上去是
                                    // **白的**）——本块的形状、缩放与描边宽度与它**逐字相同**，
                                    // 故那个结论直接适用；**我没在本 marker 上重测**。
                                    // 本站视图没有"点亮"这一态，故恒为 0
                                    //（L3 那边是 `_vis === "lit" ? 3 : 0`，**别照搬那三档**）。
                                    // ⚠️ `strokeWidth` 的单位是 **path 的坐标（未缩放的 72 制）**，
                                    //    缩放 1/3 之后视觉宽度才等于它的三分之一。
                                    strokeWidth: 0
                                    PathSvg { path: "M35.5 2.118v51.573L1.118 70.882zM36.5 53.691V2.118l34.382 68.764z" }
                                }
                            }
                            // 加密上行灯点**不画在箭头旁**了（用户 2026-11-24：先嫌它随航向
                            // 在箭头左右乱窜，改到随航向旋转后又觉得难看）⇒ 移进右侧的
                            // 无人机编号标签里、放在编号**前面**，见 `siteLabelBox`。
                        }
                        // 无人机编号标在图标右侧（自绘，**不用 ToolTip**：地图项是画在场景里的，
                        // ToolTip 的 parent 会落到地图根而非被悬停项上，位置会漂移）
                        // ‼️ 标的是**无人机编号**（`uav_no`）—— 用户 2026-10-02 明说"后面带无人机编号"。
                        //    监控员视图（L3）同日起也由航班号改为标 `uav_no`，两个视图标的**都是飞机**。
                        //    ⚠️ 但两处的**回退链长度**不同（本处两级、L3 三级），别为了"看起来一样"
                        //    随手补齐 —— 那会改变 `uav_no` 为空时显示的内容。
                        //    被替换掉的是原来的**序号**（`String(index + 1)`）—— 那是"列表里第几张卡"，
                        //    与飞机本身无关，离开列表就看不懂。
                        // ⚠️ 回退 `#device_id`：`uav_no` 在库里可空（未登记的飞机），
                        //    而 `device_id` 一定在（后端 `opsOverviewItem.UAVDeviceID`）。
                        Rectangle {
                            id: siteLabelBox
                            x: 27                        // = 图标宽 24 + 间距 3（与上面的 width 同源，别只改一处）
                            anchors.verticalCenter: parent.verticalCenter
                            // 上行灯点的画法（2026-11-24 改）：**颜色=链路档、实心/空心=有无发送权**，
                            // 规则单点在 `OpsCommon.uplinkDotStyle/DotColor`（状态栏灯、任务卡灯点同读）。
                            // ⚠️ `opsShell._now` 的依赖已在上面 `_uplinkLight` 里注册过，这里只读结果。
                            readonly property string _dotStyle: OpsCommon.uplinkDotStyle(siteMarker._uplinkKey)
                            readonly property bool   _dotVisible: _dotStyle !== "none"
                            // 灯点可见时整块宽 13px（点 9 + 间距 4），文字右移同一距离；
                            // 不可见时回到原样（左右各 4px 内边距）。
                            width: siteLabel.width + 8 + (_dotVisible ? 13 : 0)
                            height: siteLabel.height + 4
                            radius: 3
                            // 2026-11-24 用户：底色半透明（原 `#cc0d1526` 的 80% 看着像实心）⇒ 降到 50%。
                            color: "#800d1526"
                            border.color: "#3a4a66"; border.width: 1
                            // 加密**上行灯点**：放在无人机编号**前面**（用户 2026-11-24：放箭头旁难看）。
                            // 实心=本端持该机指令权；**空心环=只能看、发不出去**（无权限），环色仍是链路档。
                            // 深色描边：底图可能是亮色卫星图，没有描边的浅色点会糊掉。
                            Rectangle {
                                visible: siteLabelBox._dotVisible
                                x: 4
                                anchors.verticalCenter: parent.verticalCenter
                                width: 9; height: 9; radius: 4.5
                                color: siteLabelBox._dotStyle === "hollow" ? "transparent"
                                                                            : OpsCommon.uplinkDotColor(siteMarker._uplinkLight)
                                border.width: siteLabelBox._dotStyle === "hollow" ? 2 : 1
                                border.color: siteLabelBox._dotStyle === "hollow"
                                              ? OpsCommon.uplinkDotColor(siteMarker._uplinkLight) : "#0d1526"
                            }
                            Text {
                                id: siteLabel
                                // 点可见时让出「点 9 + 间隔 4」；不可见时回到 4px 内边距。
                                x: 4 + (siteLabelBox._dotVisible ? 13 : 0)
                                anchors.verticalCenter: parent.verticalCenter
                                color: "#e6edf7"; font.pixelSize: Math.round(10 * ScreenTools.uiTextScaleFactor); font.bold: true
                                text: modelData.uav_no ? modelData.uav_no : ("#" + modelData.device_id)
                            }
                        }
                        // ‼️ 命中区靠**撑宽 parent** 来涵盖编号标，而不是在这里写
                        //    `width: parent.width + 3 + siteLabelBox.width`：
                        //    原先只 `anchors.fill: parent` 填图标的 24×24，而标画在图标**之外**
                        //    （x=27 起）⇒ **点标毫无反应**。而用户眼里那是「飞机 + 编号」一个
                        //    整体，点在哪一半都该算点中了这架飞机。
                        // ⚠️ 本项是最后一个子项（后声明者在上）。日后若往 sourceItem 里再加
                        //    Button/MouseArea，必须排在**本项之前**，否则会把命中区切掉一块。
                        MouseArea {
                            anchors.fill: parent
                            onClicked: {
                                opsShell.selectTask(modelData)
                                // 走属性更新中心（而非直接赋值 opsMap.center）：保留绑定，
                                // 防止后续轮询/再次点击时中心被不期望地覆盖或绑定失效
                                _mapFollowFirst = false
                                // ‼️ 用 `_pos`（唯一位置源）：`modelData` 里**没有** `latest`
                                //    （2026-12-03 起轮询载荷不带遥测副本），位置只认 MAVLink 报文。
                                //    与 `visible` 同源，保证"点得到的一定画得出来"；
                                //    `null` 判据挡在赋值前，避免对 null 取 `.lat` 抛 TypeError。
                                if (_pos !== null) {
                                    _mapManualCenter = QtPositioning.coordinate(_pos.lat, _pos.lon)
                                }
                            }
                        }
                    }
                }
            }

            //-----------------------------------------------------------------
            // L1 航线（常驻，淡色） + L2 选中航线点亮 —— **监控员视图**用（设计文档 §5.1）
            // ‼️ 「常驻」= **不看该航线有没有航班**：集合来自 ① 的缓存，与 ③ 的轮询结果无关。
            //    一架飞机都没有的航线，这条淡线**照样画**（只是上段数字是 0）。
            //    **不要**用"有没有活跃飞机"去过滤它。
            // ‼️ L1/L2 是**同一层**的两态（线宽与颜色一起变）：两条 `MapItemView` 的 model
            //    **互斥**（`routeRowsDimmed()` / `routeRowsLit()`），任一时刻同一条航线只被
            //    画一次——所以不会在曲线段上露出旧线的边（那是"同一条画两遍"才会有的问题）。
            //-----------------------------------------------------------------
            // ‼️ **必须是 `MapItemView`，不能是裸 `Repeater`。**
            //    `Repeater` 的委托是在**地图创建之后**才由 model 填充的（`_routeGeom` 登录前恒空），
            //    这种"晚到"的 MapPolyline **不会被注册进地图**——`path` 有值、`path.length` 正确、
            //    **QML 零报错**，就是一条线都不画（实测 Qt 6.11.1 + QGC 地图插件：同一份 model，
            //    裸 Repeater 出 0 像素、`MapItemView` 出 7279 像素）。`MapItemView` 正是
            //    QtLocation 为此提供的组件，QGC 自己的 `MissionLineView.qml` 用的也是它。
            //    ⚠️ 这个坑**只在真实地图插件上显形**：用 `itemsoverlay` 插件写的离屏探针会**假绿**。
            // 【两态靠换 model，不靠改 `line.*` 绑定】
            //    `line` 是 `MapPolyline` 的 group property（CONSTANT），`line.width/color` 是它的
            //    子属性。两态（淡/亮）用两个**互斥的 model** 表达，选中变化时两个数组都重建 ⇒
            //    `MapItemView` 重建委托 ⇒ 新委托带着自己的颜色出生。这样两态不共享同一个委托实例，
            //    避免"改了宽度没改颜色"这类半更新。
            //
            // ‼️ **颜色必须选得够亮——这是本功能唯一真正踩过的坑。**
            //    深色卫星底图上，初版淡色 `#4a6fa5` 与底图的蓝灰色调几乎融在一起：实测线心与
            //    邻域底图的相对亮度比只有 **2.21**，肉眼判定为"地图上根本没画航线"（用户三次报障）。
            //    换 `#9fc4e8` 后比值 3.15（苏黎世底图）/ 4.70（华北深色底图）。**淡 ≠ 看不见**：
            //    调这个颜色时必须在真实底图上量对比度（线心亮度 vs 线旁底图亮度），别凭 RGB 直觉。
            //
            // ⚠️ **取证时的陷阱**：在 `QT_QPA_PLATFORM=vnc`（该插件不支持 OpenGL，Qt Quick 退回
            //    软件渲染）下，`MapPolyline.line.color` 的 **R 与 B 通道会被互换**——写 `#ff0000`
            //    渲染成纯蓝、写 `#4a6fa5` 渲染成暗橙褐。**同一份代码在 WSLg 的 GL 后端下颜色完全
            //    正确**（三条原色探针各 3830 px、零偏差）。所以在 VNC 下截图判色会得出"绑定被丢弃"
            //    这类**完全错误**的结论（本功能为此绕了一大圈）。
            //    ⇒ 判颜色一律在 GL 后端（用户实跑的环境）；VNC 只用于判布局/交互。
            MapItemView {
                model: opsShell.routeLayersEnabled ? opsShell.routeRowsDimmed() : []
                delegate: MapPolyline {
                    line.width: 3
                    line.color: "#9fc4e8"
                    path: opsShell.routePathOf(modelData.waypoints)
                }
            }
            MapItemView {
                model: opsShell.routeLayersEnabled ? opsShell.routeRowsLit() : []
                delegate: MapPolyline {
                    line.width: 5
                    line.color: "#00e5ff"
                    path: opsShell.routePathOf(modelData.waypoints)
                }
            }

            //-----------------------------------------------------------------
            // L3 航班 marker —— **监控员视图**用（设计文档 §5.1/§5.2/§5.3）
            // ‼️ 吃 ③ 的 **`devices[]`**（不是 `tasks[]`）：`event`（异常着色）、
            //    `task_id`（关联出航班）、`route_id`（选中淡化）**只在这个数组里**。
            //    位置与**航向**不在响应里——只从 MAVLink 报文取（`_veh.coordinate` / `_veh.heading`）；
            //    2026-12-03 起后台也不再为它们下发 `latest` 遥测副本。
            //    ⚠️ 不要为了"看起来对称"而改吃 `tasks`——两者的字段集不相交，互换只会缺字段。
            //    ⚠️ **着色是唯一的例外**：它按 `task_id` 关联回 `tasks[]` 取**航班**状态色
            //       （`OpsCommon.markerColor`，用户 2026-09-23 定的口径，理由见该函数注释）。
            //       关联只取颜色，位置与航向仍然只认报文（单一位置源约定）。
            // ‼️ **恒画全部**，不随选中增减（用户 ⑥ 修正的原始冲突）：选中只改**样式**，
            //    不改**集合**——所以这里的 model 永不经过任何按选中过滤的函数。
            // ✅ 每个 device 都经任务→航线关联而来，`route_id` **必非 null**，没有"无航线飞机"这一支。
            //-----------------------------------------------------------------
            // ‼️ `MapItemView` 而非裸 `Repeater`——理由见 L1 上方的长注释。
            MapItemView {
                model: opsShell.routeLayersEnabled ? opsShell._routeDevices : []
                delegate: MapQuickItem {
                    id: devMarker
                    // ‼️ `QGroundControl.multiVehicleManager.vehicles` 必须在这个**绑定表达式里**
                    //    读一次，作为实参传进去：`OpsCommon` 的函数体里读属性**不注册绑定依赖**
                    //    （`.pragma library` 的硬约束，见该文件头部）。写成函数内部读取的话，
                    //    载具建链/断开都不会让这里重估 ⇒ 永远找不到 Vehicle。
                    readonly property var _veh: {
                        var vs = QGroundControl.multiVehicleManager.vehicles
                        // ‼️ `vs.count` 这一读是**依赖注册**，不是短路优化：`vehicles` 在
                        //    `MultiVehicleManager.h:22` 上是 **CONSTANT** 属性，只读它的话这个绑定
                        //    **永不重估**（`.pragma library` 里读 count 不算进调用方的依赖，
                        //    见 OpsCommon.js 头部）⇒ 载具建链后 marker 永远找不到 Vehicle，
                        //    而界面看起来完全正常。`count` 有 NOTIFY countChanged。
                        if (!vs || vs.count === 0) return null
                        return OpsCommon.matchDeviceToVehicle(modelData, vs)
                    }
                    // 同理：`_veh.coordinate` 也必须在**实参位置**读一次，否则 MAVLink 位置一变
                    // 这个绑定不重估，marker **永远停在第一帧**——而界面看起来完全正常。
                    readonly property var _pos: OpsCommon.resolvePosition(
                                                     _veh, _veh ? _veh.coordinate : null)
                    readonly property string _vis: OpsCommon.visibleForSelection(modelData, opsShell._selectedRouteId)
                    // 本机所属的航班。`_routeTasks` 与 `_routeDevices` 是后端**同一条 WHERE
                    // 的两个投影**，所以这里查得到是常态、查不到才是异常（`markerColor` 对此有兜底）。
                    readonly property var _task: OpsCommon.taskById(opsShell._routeTasks, modelData.task_id)
                    // ‼️ `opsShell._now` 必须**作为实参**读进来：`.pragma library` 里函数体内读属性
                    //    **不注册绑定依赖**（见 `OpsCommon.js` 头部）⇒ 写在 `markerColor` 内部读的话
                    //    这个绑定永不重估，**交接超时红就永远不会出现**（而界面看起来完全正常）。
                    readonly property color _markerColor: OpsCommon.markerColor(
                                                             modelData, _task, opsShell._now, opsShell._handoverById,
                                                             OpsCommon.isLandedOnGround(_veh ? _veh.flying : undefined))
                    // 加密**上行灯点**（规范 §3.1.1 节末「界面灯」）：与站点视图 marker 逐条同源
                    // （规则、颜色、画法都同 `OpsCommon.uplinkLightKey/Color/DotStyle/DotColor`），
                    // 改一处要看另一处。
                    // ‼️ `opsShell._now` 那一读是**依赖注册**（理由见任务卡同一段注释）。
                    readonly property int _uplinkDeviceID: _veh ? _veh.deviceID() : 0
                    readonly property var _uplinkLight: {
                        var tick = opsShell._now
                        if (_uplinkDeviceID <= 0 || typeof cryptoController === "undefined") return null
                        return cryptoController.uplinkLight(_uplinkDeviceID)
                    }
                    readonly property string _uplinkKey: OpsCommon.uplinkLightKey(_uplinkLight)

                    // 无载具 / 坐标无效 ⇒ **不画**（2026-10-03 裁定：位置**只吃报文**，没有库兜底）
                    visible: _pos !== null
                    coordinate: _pos !== null
                                ? QtPositioning.coordinate(_pos.lat, _pos.lon)
                                : QtPositioning.coordinate(0, 0)
                    // 异常飞机恒 1.0（`visibleForSelection` 已保证），此处只需区分 dimmed
                    opacity: _vis === "dimmed" ? OpsCommon.dimmedOpacity : 1.0
                    anchorPoint: Qt.point(12, 12)

                    sourceItem: Item {
                        // ‼️ 本项宽度是**「图标 + 机号标」整块**，不是图标的 24：命中区要盖住两者
                        //    （理由见下面 MouseArea）。`anchorPoint` 是 (12,12) 而图标仍从 (0,0)
                        //    起画 ⇒ 只把本项撑宽**不会移动**图标，标注落点不受影响。
                        width: 24 + 3 + markerLabelBox.width
                        height: 24
                        // 图标 = **QGC 缺省的地图飞机图标**的形状。来源是
                        // `src/FlightMap/Images/vehicleArrowOpaque.svg`（`FirmwarePlugin.h:327`
                        // 的 `vehicleImageOpaque()`，FlyView 地图用的就是它，PX4 插件未覆盖）。
                        // ‼️ 用 `Shape` 自绘而**不是** `Image` + `MultiEffect` 染色：后者要过 shader，
                        //    而"多色 SVG 到底有没有被压成单色"会变成一个只能靠肉眼验的隐含前提
                        //    （原图是**硬编码三色红**，QGC 自己也没给它染过色——`VehicleMapItem`
                        //    里那个 `MultiEffect` 只用来打阴影）。这里只取原图的**两个填充三角**
                        //    （原图另有两条深红描边，是多色硬编码的，去掉才能按状态染色），
                        //    path 坐标与上游 SVG **逐字相同**，便于日后与上游比对。
                        // ‼️ 顶点在 (35.5, 2.118) ⇒ **机头朝正北**，故 `rotation` 就是航向本身。
                        //    ⚠️ **不要**叠 −90°：站点机位图那个 `_airplanePath` 机头朝**右**、
                        //    需要 −90°，两者朝向约定相反，别把那边的手法照搬过来。
                        Item {
                            width: 24; height: 24
                            // ‼️ 航向旋转放在**这一层**，不放 `Shape` 上：`Shape` 内部那层
                            //    `Scale`（72→24）与 `rotation` 谁先作用取决于 Qt 的变换合并顺序，
                            //    "绕原点还是绕中心"会因此不同。在外层转，只绕 24×24 的中心，没有歧义。
                            // 航向取**报文**（ATTITUDE.yaw → `Vehicle::heading`）。依赖落在这里读
                            // `_veh.heading.rawValue` 上——挪进函数体就不注册依赖，机头会永远朝
                            // 第一帧的方向（同 `_veh` 的注释）。
                            // ⚠️ `heading` 缺失/NaN 时回 0（正北）——不能把 NaN 传给 `rotation`。
                            rotation: {
                                var h = _veh ? _veh.heading.rawValue : NaN
                                return (typeof h === "number" && !isNaN(h)) ? h : 0
                            }

                            Shape {
                                width: 72; height: 72
                                // 原图 viewBox 是 72×72，缩到 24。用 `Scale` 而不是把 path 里的
                                // 数字改小——改了数字就再也看不出它来自哪个图标了。
                                transform: Scale { origin.x: 0; origin.y: 0; xScale: 1 / 3; yScale: 1 / 3 }

                                // 白边（2026-10-03 加）：与站点视图 marker 那一块**逐字同源**
                                // （形状、宽度、RoundJoin 都一样，改一处要回头看另一处）。
                                // 一条**白色剪影**垫在最底下，形状就是上游
                                // `vehicleArrowOpaque.svg` 里那块飞镖轮廓（上面两条填充三角正是
                                // 从它里面抠出来的，边缘内缩 0.5 单位）。垫在下面 ⇒ 填充的 path 与
                                // 坐标一像素没动。⚠️ 但边缘混色会变：同探针实测 近白 0 → 111、
                                // "明显偏黄" 250 → 182，去掉的全是尖端/薄边——详见站点视图那一块
                                // 的同名注释（两处**逐字同源**，那条说理也只写了一份）。
                                // ⚠️ 单位是 72 制的 path 坐标，父级那层 Scale 缩 1/3 之后才是视觉值
                                //    ⇒ 视觉白边 ≈ (0.5 + 8÷2) ÷ 3 ≈ 1.5 px。
                                // ⚠️ 与下面那条 `strokeWidth: _vis === "lit" ? 3 : 0` 的关系
                                //    （2026-10-03 实测，同探针）：常态 近白 111 / 明显偏黄 182；
                                //    点亮 近白 162 / 明显偏黄 122。⇒ 点亮**不是**"再描一圈更粗的"
                                //    （3 < 8，外缘一点没往外长），而是白描边**吃进填充**：
                                //    白色 +46%、可见填充 −33%。两档差别仍在，只是从"有没有边"
                                //    变成了"白多黄少"。
                                //    ‼️ 顺带记一笔**原有**现象（本轮没引入、也没修）：那条白描边
                                //    作用在两条三角的**公共中缝**上 ⇒ 点亮时箭头正中会多出一条
                                //    白色竖线，把箭头劈成两半。要修得单独处理中缝。
                                ShapePath {
                                    fillColor: "#ffffff"
                                    strokeColor: "#ffffff"
                                    strokeWidth: 8
                                    joinStyle: ShapePath.RoundJoin
                                    PathSvg { path: "M36 0 0 72l36-18 36 18z" }
                                }
                                ShapePath {
                                    fillColor: devMarker._markerColor
                                    strokeColor: "#ffffff"
                                    // ‼️ 宽度是**量出来的**，不是照搬原来那个圆点的 `border.width`
                                    //    —— 同样的 3px 在两种形状上完全不是一回事：圆点的 3px 边框
                                    //    只占 24px 周长的 12.5%，而这条**尖三角形**最窄处趋近于零，
                                    //    3px 描边会把填充色糊掉。离屏探针实测「状态色只剩 19%、
                                    //    其余全被白边盖住」，图标看上去是**白的**——正好毁掉
                                    //    "按状态显示不同颜色"这个诉求。
                                    //    实测各档（橙色像素 / 描边+填充总像素）：
                                    //      1.5px = 48%   1px = 64%   无描边 = 100%
                                    //      0.67px ≈ 98%，但它被抗锯齿吃成 2 个像素 ⇒ 等于没画，
                                    //      所以**没有**"细到刚好"这一档可选。
                                    //    ⇒ 本条填充**常态不描边**（状态色完整可见），点亮时在本条上
                                    //      **再加** 1px 白边。
                                    //      ⚠️ 2026-10-03 起两档的差别**不再是**"有没有边"——图标常态
                                    //      就有白边了（上面那条白色剪影），差别落在**边粗不粗**上。
                                    // ⚠️ `strokeWidth` 的单位是 **path 的坐标（未缩放的 72 制）**，
                                    //    缩放 1/3 之后视觉宽度才等于它的三分之一 ⇒ 要 1px 视觉就写 3。
                                    strokeWidth: devMarker._vis === "lit" ? 3 : 0
                                    PathSvg { path: "M35.5 2.118v51.573L1.118 70.882zM36.5 53.691V2.118l34.382 68.764z" }
                                }
                            }
                            // 加密上行灯点不画在箭头旁，与站点视图 marker 同改（2026-11-24）：
                            // 移进右侧的机号标签里、放在编号前面，见 `markerLabelBox`。
                        }
                        // 机号标在图标右侧（自绘，**不用 ToolTip**：地图项是画在场景里的，
                        // ToolTip 的 parent 会落到地图根而非被悬停项上，位置会漂移）
                        // ‼️ 标的是**机号**（`uav_no`）。原先标的是航班号（`task_no`，用户
                        //    2026-09-23 定「地图上画的就是"航班"」），**用户 2026-10-02 改成机号**：
                        //    与站点视图统一，两个视图的地图上标的都是**飞机**。
                        //    三级回退：机号 → 航班号 → 设备号。中间那级不是多余的：`uav_no` 与
                        //    `task_no` 都可能为空（前者在库里可空，`devices[]` 里由后端关联出来），
                        //    而 `device_id` 一定在。
                        //    ⚠️ 站点视图那条链只有两级（机号 → 设备号）。两边**首选字段一致、
                        //    回退链长度不同**是现状，别为了"看起来一样"随手补齐。
                        Rectangle {
                            id: markerLabelBox
                            x: 27                        // = 图标宽 24 + 间距 3（与上面的 width 同源，别只改一处）
                            anchors.verticalCenter: parent.verticalCenter
                            // 上行灯点画法：与站点视图 marker 逐条同源（规则在 `OpsCommon`）。
                            // ‼️ 监控员视图里本端**大多数时刻不是指令权方**（签入航线段之前责任在
                            //    起飞站、签入降落段之后在降落站）⇒ 不能把 `noPermission` 当"不画"，
                            //    否则这张图上永远没有点（2026-11-24 用户报的正是这个）。
                            readonly property string _dotStyle: OpsCommon.uplinkDotStyle(devMarker._uplinkKey)
                            readonly property bool   _dotVisible: _dotStyle !== "none"
                            // 灯点可见时整块宽 13px（点 9 + 间距 4），文字右移同一距离。
                            width: markerLabel.width + 8 + (_dotVisible ? 13 : 0)
                            height: markerLabel.height + 4
                            radius: 3
                            // 2026-11-24 用户：底色半透明（同站点视图）。
                            color: "#800d1526"
                            border.color: "#3a4a66"; border.width: 1
                            // 加密**上行灯点**：放在机号**前面**（与站点视图 marker 同款）。
                            // 实心=持指令权；空心环=只能看、发不出去，环色仍是链路档。
                            Rectangle {
                                visible: markerLabelBox._dotVisible
                                x: 4
                                anchors.verticalCenter: parent.verticalCenter
                                width: 9; height: 9; radius: 4.5
                                color: markerLabelBox._dotStyle === "hollow" ? "transparent"
                                                                             : OpsCommon.uplinkDotColor(devMarker._uplinkLight)
                                border.width: markerLabelBox._dotStyle === "hollow" ? 2 : 1
                                border.color: markerLabelBox._dotStyle === "hollow"
                                              ? OpsCommon.uplinkDotColor(devMarker._uplinkLight) : "#0d1526"
                            }
                            Text {
                                id: markerLabel
                                // 点可见时让出「点 9 + 间隔 4」；不可见时回到 4px 内边距。
                                x: 4 + (markerLabelBox._dotVisible ? 13 : 0)
                                anchors.verticalCenter: parent.verticalCenter
                                color: "#e6edf7"; font.pixelSize: Math.round(10 * ScreenTools.uiTextScaleFactor); font.bold: true
                                text: modelData.uav_no ? modelData.uav_no
                                      : (modelData.task_no ? modelData.task_no : ("#" + modelData.device_id))
                            }
                        }
                        // ‼️ 命中区靠**撑宽 parent** 来涵盖机号标，而不是在这里写
                        //    `width: parent.width + 3 + markerLabelBox.width`：
                        //    原先只 `anchors.fill: parent` 填图标的 24×24，而标画在图标**之外**
                        //    （x=27 起）⇒ **点标毫无反应**。而用户眼里那是「飞机 + 编号」一个
                        //    整体，点在哪一半都该算点中了这架飞机。
                        // ⚠️ 本项是最后一个子项（后声明者在上）。日后若往 sourceItem 里再加
                        //    Button/MouseArea，必须排在**本项之前**，否则会把命中区切掉一块。
                        MouseArea {
                            anchors.fill: parent
                            onClicked: {
                                // 点 marker = 选中该机**所属的航线**（§4.3 的选中是航线级；
                                // 任务级选中仍由中段列表发 taskSelected 驱动）
                                opsShell.selectRoute(modelData.route_id)
                                _mapFollowFirst = false
                                _mapManualCenter = QtPositioning.coordinate(devMarker._pos.lat, devMarker._pos.lon)
                            }
                        }
                    }
                }
            }

            // 「点击界面其他部分则取消航线选择」（裁定 ⑥）。**直接接 `mapClicked`**，
            // 不另铺覆盖层——铺满的 MouseArea 会吃掉下层所有控件的点击且不报错。
            //
            // ‼️ 这里**曾经挂的是 `TapHandler`，它是个永远不触发的死 handler**：
            //    `FlightMap` 内部有一层 `anchors.fill` 的 `MultiPointTouchArea`
            //    （`mouseEnabled: true`），它**先消费**点击并发出 `mapClicked`；挂在
            //    `FlightMap` **自身**上的 handler 属于父项 handler，子项一旦接受事件就再也
            //    收不到。2026-09-23 实测（选中 RT-004 后点地图空白）：选中区像素 diff = 0，
            //    界面毫无反应——而**同一时刻点右栏空白是生效的**（那条路没被覆盖层挡）。
            //    所以改成接它本来就在发的那条信号，零新增控件。
            // ⚠️ 不要改回 TapHandler「顺手统一两个视图」的写法。右栏那条能不能收到，取决于
            //    **子项有没有把这次按下消费掉**，而不是"点了哪块区域"：
            //      · 两段列表的 `ListView` 在**内容溢出视口**时会消费按下（`Flickable` 要支持
            //        拖动）⇒ 落在列表上的点击收不到；
            //      · 命令条那 66px（`commandBarWrap` 在本文件内 `z:100`，高 `toolbarHeight`
            //        =**66**，不是 48）压根不属于右栏。
            //    ⇒ 一句话：**右栏上「列表溢出」处点不动，「不溢出的空白」点得动。**
            //
            //    ‼️ 本条**原先的结论是错的，已被探针证伪**。原文说「列表占的区域都被它吃掉，
            //       包括列表末尾下方的空白」，读起来像"右栏有一大片点不动的空白"。把两个条件
            //       摆在一起看，它们是**互斥**的：
            //         · 列表**装得下** ⇒ `Flickable` 不可拖 ⇒ **不消费**按下 ⇒ 事件冒泡到父项，
            //           这个 handler **照常生效**——"列表末尾下方的空白"正在此列；
            //         · 列表**溢出**   ⇒ 消费按下 ⇒ handler 收不到 ⇒ 但此时视口已被卡片**铺满**
            //           （只剩卡与卡之间 `cardGap`=**6px** 的缝）⇒ **没有可点的空白**。
            //       ⇒ 真正会失效的只有那 **6px 卡缝**，"大片空白点不动"这个说法不成立。
            //       2026-09-23 竖扫报出的 y=290/320/700 三点与"卡缝"相符（该步长下缝约占 1/5），
            //       但那一轮没留原始坐标与截图，**无法回查确认**——此处存疑，别当成已证。
            //
            //    ⚠️ **试过、不行的修法**（`qmltestrunner` + offscreen 实测，别重试）：
            //      · 把 `TapHandler` 从 `rightPanel` 挪到 `ListView` **自身**上 —— 列表溢出时
            //        **同样**收不到（实测 0 次）。推测是 handler 的抓取被 `Flickable` 的按下
            //        夺走，**机制未查证**。
            //      · 覆写 `ListView.contentItem` 往里挂 handler —— Qt 6.11 起 `contentItem`
            //        是**只读**属性，这么写直接编译不过。
            //    地图那条没有这个问题：`mapClicked` 覆盖整张地图，且拖动时不发。
            onMapClicked: opsShell.clearRouteSelection()
        }

        //---- 右侧边栏 ----
        Rectangle {
            id: rightPanel
            anchors { top: parent.top; topMargin: ScreenTools.toolbarHeight; bottom: parent.bottom; right: parent.right }
            // 宽度不再是常量：站点视图下随机位图所需宽在下限与上限之间伸缩（视图侧算好传进来）。
            // 地图是 anchors.fill 铺满的，边栏变宽只是多盖住一点地图，不改变地图自身的尺寸。
            width: opsShell.rightPanelWidth
            color: QGroundControl.globalPalette.windowTransparent
            opacity: 0.8

            // 点右栏**空白处**也取消航线选择（裁定 ⑥「点击界面其他部分」）。
            // ⚠️ 声明在父项上不会抢子项的点击：指针事件先给子项，子项不接受才冒泡上来
            //    ⇒ 航线行/任务卡自己的 MouseArea 先消费，**不会**出现"点一行选上又立刻被清掉"。
            //    （这也正是不能换成"铺满全屏的 MouseArea"的原因：那会**无条件**吃掉下层点击。）
            TapHandler {
                enabled: opsShell.routeLayersEnabled
                onTapped: opsShell.clearRouteSelection()
            }

            // 姿态仪 + 罗盘：右边栏最下方，宽度自适应右边栏宽度，高度随宽等比缩放。
            Item {
                id: instrumentsBlock
                // 上（内容区↔仪表）/下（仪表↔设备状态条）各留仪表高度 1/20 的空隙
                readonly property real _vGap: height / 20
                anchors { horizontalCenter: parent.horizontalCenter; bottom: deviceStatusBar.top; bottomMargin: _vGap }
                // ‼️ 不跟 parent.width：仪表面板宽取 `_instrBlockW` = min(272, 下限栏宽−20)。
                //    栏宽 ≥292 时恒 272；窄栏（参数优先后可能出现）随下限缩小，但不随机位图
                //    请求加宽而变大。
                width: _instrBlockW
                height: Math.max(0, (instrumentsBlock.width - 12) / 2)

                QGCAttitudeWidget {
                    id: attitudeWidget
                    anchors.left: parent.left
                    anchors.verticalCenter: parent.verticalCenter
                    size: Math.max(0, (instrumentsBlock.width - 12) / 2)
                    vehicle: _selectedVehicle
                }
                QGCCompassWidget {
                    id: compassWidget
                    anchors.left: attitudeWidget.right
                    anchors.leftMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    size: Math.max(0, (instrumentsBlock.width - 12) / 2)
                    vehicle: _selectedVehicle
                }
            }

            // 设备状态条（2026-11-30 用户要求；12-01 改为**通栏**）：右栏最下方一行等宽色块，
            // 高度与底部状态栏相同；仪表块锚在它上面。未收到 80010 概要时自身高度为 0（不放空带）。
            // ‼️ 宽度＝右栏全宽、左右两边**贴右栏两条边**（用户 2026-12-01 原话：「按照右边栏的
            //    宽度调整，两端都对齐右边栏的两边」）。不跟 `_instrBlockW`（那是仪表面板的宽度，
            //    为的是机位图加宽右栏时仪表不跟着变大），也不再居中 —— 条是右栏的底边，不是仪表
            //    的附属。栏宽随 `rightPanelWidth` 伸缩时，块的均分宽度自动跟着变。
            DeviceStatusBar {
                id: deviceStatusBar
                objectName: "deviceStatusBar"
                // ‼️ 底边贴右栏底（`bottomMargin: 0`），与左侧底部状态栏同一条底边；
                //    仪表块与条之间的空隙由 `instrumentsBlock.bottomMargin` 单独给。
                //    这里若再留一个 _vGap，条会比左侧状态栏高出一截，空态（条高 0）时
                //    仪表底下的空隙还会变成两倍。
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                manager: opsShell._selectedVehicle ? opsShell._selectedVehicle.deviceStatus : null
                shell:   opsShell
            }

            // 右栏中段：顶部=右栏顶、底部=姿态仪之上（空隙同原先的 _vGap），左右=右栏两侧。
            // 展开后的根项是 `ColumnLayout`，锚点挂在本 Loader 上——与拆分前那条
            // `anchors { top: parent.top; bottom: instrumentsBlock.top; ... }` 逐字等价。
            Loader {
                id: rightPanelContentLoader
                anchors { top: parent.top; bottom: instrumentsBlock.top; bottomMargin: instrumentsBlock._vGap
                          left: parent.left; right: parent.right }
                sourceComponent: opsShell.rightPanelContent
            }
        }

        //---- 底部状态栏（占满左区宽，高度按窗口高比例折算，内容居中，字号按任务栏登录用户名）----
        Rectangle {
            id: instrumentPanel
            anchors { left: parent.left; right: rightPanel.left; bottom: parent.bottom }
            height: ScreenTools.statusBarHeightFor(opsShell.height)
            color: QGroundControl.globalPalette.windowTransparent
            z: 5

            //-------------------------------------------------------------------------
            // 窄屏自适应（2026-11-25 用户方案）——与命令条同一思路，但**分别处理**：
            // 字号由设置参数（`uiScalePercent` × `fontScalePercent`）决定，本块不改字号；
            // 按**实测字宽**选间距档，放不下再按固定顺序隐项。退让顺序（用户裁定）：
            //   ① 间距 18 → 12 → 8 → 4（各项之间**始终保留间隔**，4 px 为下限）
            //   ② 去掉「上行灯后面的文字」（只留灯点）
            //   ③ 去掉「航向」
            //   ④ 去掉「状态」
            // ‼️ 灯宽按**常量**算（灯点 + 可选的**最宽**文字），不读灯当前宽度：
            //    否则会形成「去文字 ⇒ 灯变窄 ⇒ 又放得下 ⇒ 文字回来」的绑定环路。
            // ‼️ 但必须按**该档自己的**灯宽算可用宽：若一律按最宽文字预留，「去灯文字」
            //    这一档的判定就与上一档完全相同 ⇒ 它永远选不中（2026-11-25 审查发现）。
            // ⚠️ 判据用实时字宽：遥测数值变宽/变窄时档位可能随之切换（整排随之一动）。
            //    这是"永远按真实内容判断"的必然代价；真要稳压只能加滞回，暂不做。
            readonly property real _scale:    ScreenTools.uiTextScaleFactor
            readonly property real _fontPx:   Math.round(13 * _scale)
            readonly property real _margin:   16
            readonly property real _lightGap: 24
            /// 间距是**绝对像素**，不随 `fontScalePercent` 缩放：放大字号时若间距同步
            /// 放大，等于把"缝吃掉的宽度"再翻一倍（2026-11-24 手机实测教训）。
            /// 末档 4 px 是"必要的间隔"的下限，不再往下压。
            readonly property var  _spacings: [18, 12, 8, 4]

            FontMetrics { id: _statusFm; font.pixelSize: instrumentPanel._fontPx; font.bold: true }
            /// 灯文字用的字体（`QGCLabel` 缺省：defaultFontPointSize + 常规字重）。
            FontMetrics {
                id: _lightFm
                font.pointSize: ScreenTools.defaultFontPointSize
                font.family:    ScreenTools.normalFontFamily
            }
            /// 灯点（含与文字之间的间距）宽；与 `UplinkLightIndicator.qml` 的算式同源。
            readonly property real _lightDotW: Math.round(ScreenTools.defaultFontPixelHeight * 0.55)
                                             + ScreenTools.defaultFontPixelWidth * 0.5
            /// 灯文字的最宽形态（noPermission + 最长的链路词）。
            readonly property real _lightLabelW:
                _lightFm.advanceWidth(qsTr("上行 无权限（链路未建链）"))

            function _statusItemText(key, label) {
                return label + "：" + _instrumentValue(key)
            }
            /// 逐项实测宽（`key → 宽`）。**每次重算只量 7 次**：下面的档位表会把同一批
            /// 条目在「4 个隐项档 × 4 档间距」上反复试，逐组合去量就是 100+ 次字符串
            /// 格式化（`_instrumentValue` 不是纯取值，`status` 还要走一次状态映射）。
            readonly property var _itemWidths: {
                var m = {}
                for (var i = 0; i < _itemsAll.length; ++i) {
                    var it = _itemsAll[i]
                    m[it[0]] = _statusFm.advanceWidth(_statusItemText(it[0], it[1]))
                }
                return m
            }
            /// `items`（`[key, label]` 数组）在给定间距下的实测宽。
            function _statusRowWidth(items, spacing) {
                var w = 0
                for (var i = 0; i < items.length; ++i) {
                    w += _itemWidths[items[i][0]]
                }
                return w + spacing * Math.max(0, items.length - 1)
            }
            /// 给定档位（灯文字显/隐）下的右排可用宽；布局未就绪（首帧）返回 -1。
            /// 就绪时**夹到 0 以上**：负宽不是"未就绪"，而是"这一档放不下任何东西"。
            function _availFor(showLightLabel) {
                if (width <= 0 || selectedTaskText.width <= 0) return -1
                var avail = width - _margin * 2 - 8 - selectedTaskText.width
                if (uplinkLight.visible) {
                    avail -= _lightGap + _lightDotW + (showLightLabel ? _lightLabelW : 0)
                }
                return Math.max(0, avail)
            }

            // 三套候选条目。**稳定数组**（只在翻译变化时重建）⇒ `Repeater.model` 只在
            // **档位切换**时换引用，同一档内值变化不重建代理。
            readonly property var _itemsAll: [
                ["alt", qsTr("高度")], ["speed", qsTr("水平速度")], ["airspeed", qsTr("空速")],
                ["climb", qsTr("爬升")], ["thrust", qsTr("推力")], ["heading", qsTr("航向")],
                ["status", qsTr("状态")]]
            function _withoutKey(items, key) {
                var out = []
                for (var i = 0; i < items.length; ++i) {
                    if (items[i][0] !== key) out.push(items[i])
                }
                return out
            }
            readonly property var _itemsNoHeading: _withoutKey(_itemsAll, "heading")
            readonly property var _itemsNoStatus:  _withoutKey(_itemsNoHeading, "status")

            /// 档位表按用户裁定的顺序：先全显示（灯带文字），再去灯文字，再去航向，
            /// 再去状态；每一档内都从最宽间距试起。
            /// ‼️ 每档用**自己的** `_availFor(showLightLabel)`：去灯文字后灯确实变窄，
            ///    这一档必须按"窄下来的宽度"判定，否则它是一档永远选不中的死档。
            readonly property var _statusPlan: {
                var tiers = [
                    { items: _itemsAll,       showLightLabel: true  },
                    { items: _itemsAll,       showLightLabel: false },
                    { items: _itemsNoHeading, showLightLabel: false },
                    { items: _itemsNoStatus,  showLightLabel: false }
                ]
                for (var t = 0; t < tiers.length; ++t) {
                    var avail = _availFor(tiers[t].showLightLabel)
                    // 布局未就绪（首帧）：全显示 + 最宽间距，不砍项
                    if (avail < 0) {
                        return { items: _itemsAll, spacing: _spacings[0], showLightLabel: true }
                    }
                    for (var s = 0; s < _spacings.length; ++s) {
                        if (_statusRowWidth(tiers[t].items, _spacings[s]) <= avail) {
                            return { items: tiers[t].items, spacing: _spacings[s],
                                     showLightLabel: tiers[t].showLightLabel }
                        }
                    }
                }
                // 只剩 5 项 × 最小间距仍放不下：按最后一档画（已知极限，会压到左端）
                return { items: _itemsNoStatus, spacing: _spacings[3], showLightLabel: false }
            }
            // 拆成三个**值**属性：`_statusPlan` 重算时是新对象，但同一档内的数组引用 /
            // 数值不变 ⇒ `Repeater` 与 `Row` 收不到变更通知。
            readonly property var  _statusItems:    _statusPlan.items
            readonly property real _statusSpacing:  _statusPlan.spacing
            readonly property bool _showLightLabel: _statusPlan.showLightLabel

            // 选中任务 —— 靠左
            Text {
                id: selectedTaskText
                anchors.left: parent.left; anchors.leftMargin: instrumentPanel._margin
                anchors.verticalCenter: parent.verticalCenter
                color: "#e6edf7"; font.pixelSize: instrumentPanel._fontPx; font.bold: true
                // 只显示编号本身（用户 2026-11-25：「选中任务：」四个字去掉）。
                // 注意取的是 `OpsCommon.taskNo()`：优先 `uav_no`（无人机编号），
                // 机号为空时回退 `task_no`——两种值的长度不同，宽度由下面的实测兜住。
                text: OpsCommon.taskNo(_selectedTask())
            }

            // 加密**上行灯**（规范 §3.1.1 节末「界面灯」）：跟**选中任务**的载具走。
            // ‼️ 传 `_selectedVehicle` 而不是让组件用 `activeVehicle`：多机同屏时
            //    两者可以不是同一架，灯必须描述状态栏这排遥测所描述的那一架。
            UplinkLightIndicator {
                id: uplinkLight
                vehicle: opsShell._selectedVehicle
                // 窄屏退让第 ② 步：放不下时只留灯点，去掉后面的文字（悬停提示仍在）
                showText: instrumentPanel._showLightLabel
                anchors.left: selectedTaskText.right
                anchors.leftMargin: instrumentPanel._lightGap
                anchors.verticalCenter: parent.verticalCenter
            }

            // 参数排：标题：数值横向一行 —— 靠右（条目取 `_statusItems`、间距取 `_statusSpacing`）
            Row {
                id: telemetryRow
                anchors.right: parent.right; anchors.rightMargin: instrumentPanel._margin
                anchors.verticalCenter: parent.verticalCenter
                spacing: instrumentPanel._statusSpacing
                Repeater {
                    model: instrumentPanel._statusItems
                    delegate: Text {
                        textFormat: Text.RichText
                        font.pixelSize: instrumentPanel._fontPx; font.bold: true
                        color: "#e6edf7"
                        text: "<span style='color:#8fa1bd;'>%1：</span>%2".arg(modelData[1]).arg(_instrumentValue(modelData[0]))
                    }
                }
            }
        }
    }

    // 仪表取值（**报文源**：选中任务对应载具的实时 Fact，不再读 `/api/snapshot/ops/overview` 的 `.latest`）。
    // QML 文件内普通函数体里读属性**照常注册绑定依赖**（只有 `.pragma library` 的 JS 文件
    // 不注册），故这里直接读 `v.xxx.rawValue` 是对的——Fact 一变文本就刷新，无需轮询触发。
    // ⚠️ Fact 无数据时 `rawValue` 是 **NaN 而不是 0** ⇒ 必须折成 "—"。直接 `toFixed()` 会
    //    渲染出 "NaN m"，而界面上那看起来跟有数据无异。
    function _fmtFact(fact, digits, unit) {
        if (!fact) return "—"
        var x = fact.rawValue
        if (typeof x !== "number" || isNaN(x)) return "—"
        return x.toFixed(digits) + " " + unit
    }
    function _instrumentValue(key) {
        if (key === "status")
            return OpsCommon.displayStatus(_selectedTask(), opsShell._handoverById, _selVtolFwd, _selOnGround)
        var v = _selectedVehicle
        if (!v) return "—"
        switch (key) {
        case "alt":      return _fmtFact(v.altitudeRelative, 0, "m")     // GPI.relative_alt（EXT relAlt）
        case "speed":    return _fmtFact(v.groundSpeed, 1, "m/s")         // VFR_HUD.groundspeed（vx/vy 合成）
        case "airspeed": return _fmtFact(v.airSpeed, 1, "m/s")            // VFR_HUD.airspeed（EXT airspeed）
        case "climb":    return _fmtFact(v.climbRate, 1, "m/s")           // VFR_HUD.climb（−vz）
        case "heading":  return _fmtFact(v.heading, 0, "°")               // ATTITUDE.yaw
        case "thrust": {
            // 推力指令：`VFR_HUD.throttle` ← 加密心跳 EXT 保留区 v1 的 `reserved[1]`（%）。
            // ‼️ 不走 `_fmtFact`：未知哨兵 -1 经 `throttlePct`（uint16 Fact）折成 4294967295，
            //    直接 toFixed 会渲染出 "4294967295 %"，看起来跟有数据无异；0–100 之外一律 "—"。
            if (!v.throttlePct) return "—"
            var thr = v.throttlePct.rawValue
            if (typeof thr !== "number" || isNaN(thr) || thr < 0 || thr > 100) return "—"
            return thr.toFixed(0) + " %"
        }
        default: return "—"
        }
    }

    //-------------------------------------------------------------------------
    // 交接确认弹框（pending 到达自动弹出）——两个视图共用，故留在骨架
    //-------------------------------------------------------------------------
    OpsDialog {
        id: handoverDialog
        parent: opsShell
        // 宽度与右边栏那一列对齐、上部与**那条交接对应的任务卡片**下缘对齐——
        // 与签出确认框（`OpsView.actionConfirmDialog`）同一套规则（用户 2026-09-28 要求）。
        // 原先没写 `x`/`y`，`Dialog` 缺省落 (0,0) ⇒ 用户报的"左上角"。
        // ‼️ 与签出确认框唯一的差别在**锚点怎么来**：那个框只由"点卡片上的按钮"触发，坐标随
        //    信号带回；这个框还能由**待办到达自动弹出**（`_notifyNewPending`），那一路没有触发
        //    卡片 ⇒ 按 `task_id` 回列表里找（`_handoverAnchorFn`，视图侧注入）。两条路都收进
        //    `_handoverAnchorY`，这里只管消费，不认识自己是被谁打开的。
        // ‼️ 2026-11-22：宽度拴在右栏上（去掉 320 下限与字号因子）；2026-11-28 三轮定稿为
        //    **与任务卡同宽同列** —— 两侧内缩各减各的，规则单点在 `OpsCommon.panelDialogWidth`。
        //    内容由正文折行、按钮 `Flow` 折行适配。
        width: OpsCommon.panelDialogWidth(opsShell.rightPanelWidth, opsShell.width, opsShell.dialogLeftGap, opsShell.dialogRightGap)
        x: OpsCommon.panelDialogX(opsShell.rightPanelWidth, opsShell.width, opsShell.dialogLeftGap)
        // 卡片靠下时向上收，别顶出屏幕底；无锚点（交接对应的任务不在本视图列表里，或卡片滚出
        // 可视区）则垂直居中——兜底与 `actionConfirmDialog` 的 `_confirmAnchorY < 0` 那条一致。
        // ‼️ 2026-11-22：再夹 `Math.max(0, …)` —— 弹框宽度跟着窄右栏走之后正文折行更多，极小窗口
        //    （横屏手机）里高度可能超过窗口，原式会给出负 `y`，把标题和正文顶到窗口上方。
        //    ⚠️ 只保证"从上缘起可见"；比窗口还高时仍需滚动才能看完（尚未实现）。
        y: opsShell._handoverAnchorY < 0
           ? Math.max(0, (opsShell.height - height) / 2)
           : Math.max(0, Math.min(opsShell._handoverAnchorY + 6, opsShell.height - height - 12))
        modal: true
        title: qsTr("交接确认")

        ColumnLayout {
            width: parent.width
            spacing: 8
            Text {
                Layout.fillWidth: true
                // ‼️ 本条取值是本框的**三度翻转**（2026-10-08），别再翻回去：
                //    ① 原为 `#e6edf7` —— 那是**深色卡片**上的正文色，而本框那时渲染在 `Dialog` 的
                //       平台默认**浅底**（实测 `palette.window = #ffffff`）上 ⇒ 只剩 1.18:1，
                //       用户 2026-09-28 实测「看不见」；
                //    ② 改成深灰 `#1f2937`（白底 14.68:1 —— 那时是对的）；
                //    ③ 本轮本框并入**深色底**（`OpsDialog`）⇒ 深灰只剩 **1.02:1**，**又看不见了**，
                //       比第 ① 版还糟 ⇒ 改回 `#e6edf7`（深绿底上 **12.18:1**）。
                //    结论与另三个框**同一条**：**字色跟着底走**。三次翻转里没有哪一次是"色值错了"，
                //    每一次都是**底色变了、字色没跟着变**。
                color: "#e6edf7"; font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                // 正文**条目化**（用户 2026-10-08 第四轮：「站点提示签入的对话框，也要此风格」）。
                // 原为一句叙事：「%1 · %2 请求把任务「%3」移交 %4」。
                // ⚠️ 条目名与 `slotDialog` / `actionConfirmDialog` 统一（「飞行任务：」「无人机：」）。
                // ‼️ 拆行后，原来那个 `uav_no || task_no` 的**兜底合流必须拆开**：它会在无人机号
                //    缺失时拿任务号顶上同一个位置 ⇒ 条目化后「无人机：」后面会显示一个**任务号**。
                //    现在两个字段各有各的行，缺就显 `—`。
                text: {
                    var h = _confirmHandover
                    if (!h) return ""
                    return qsTr("飞行任务：%1\n无人机：%2\n提出人：%3\n移交到：%4")
                        .arg(h.task_no ? h.task_no : "—")
                        .arg(h.uav_no ? h.uav_no : "—")
                        .arg(h.proposed_by_name || h.proposed_by || "—")
                        .arg(OpsCommon.phaseToLabel(h.phase_to))
                }
            }
            Text {
                Layout.fillWidth: true
                // 常态 `#9fb3d4`（深绿底 **6.75:1**）；**超时**转 `#ff6b6b`（**5.17:1**）——
                // 两档都过 AA 4.5:1，且「亮红比蓝灰跳」这层语义区分仍然成立。
                // ⚠️ 白底时代那对 `#1565c0`(5.75) / `#c62828`(5.62) 在深绿底上只剩
                //    **2.50** / **2.55**，直接搬过来等于看不清（实算表见 `OpsDialog.qml`）。
                // ⚠️ 琥珀 `#ffc107` 在深底上其实有 8.80:1（够用），本行仍不用它 —— 它是卡片里
                //    「警示条」的专用色，而本行是"剩余时间"这类**中性信息**，用它会误导成告警。
                color: _confirmHandover && OpsCommon.isTimeout(_confirmHandover, opsShell._now) ? "#ff6b6b" : "#9fb3d4"
                font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                text: _confirmHandover ? qsTr("剩余 ") + OpsCommon.remainingSec(_confirmHandover, opsShell._now) : ""
            }
            // 操作失败提示：瞬时网络失败时保留弹框供重试（配合 _seenHandovers 去重，关框即无再确认入口）
            Text {
                Layout.fillWidth: true
                // 亮红 `#ff6b6b` —— 深绿底 `#0f2f2c` 上 **5.17:1**（过 AA 4.5:1），与卡片里的错误红同值。
                // ⚠️ 白底时代的 `#c62828` 在深绿底上只剩 **2.55:1**（实算表见 `OpsDialog.qml`）。
                color: "#ff6b6b"; font.pixelSize: Math.round(12 * ScreenTools.uiTextScaleFactor)
                wrapMode: Text.Wrap
                visible: _handoverActionError !== ""
                text: _handoverActionError
            }
            // ‼️ `Flow` 而不是 `RowLayout`（2026-11-22）：弹框宽度与右栏严格相等后，窄栏
            //    （平板/手机）放不下「132 + 96 + 8」，`RowLayout` 不折行会横向溢出。
            //    2026-12-11：两颗按钮改由 `OpsCommon.fitRowButtonWidths` 按比例压到行宽内，
            //    始终保持一行；`Flow` 只作极端窄栏的兜底（与 `OpsView` 的确认框同一口径）。
            //    ‼️ `layoutDirection: Qt.RightToLeft`：`Flow` 默认从左缘起排，按钮会停靠左缘；
            //    置 RTL 后从右缘往左排，保持「贴右缘」的观感。因此**声明顺序反转**
            //    （主按钮在前 ⇒ 先排到最右），视觉顺序仍是【拒绝】【确认接管/撤回】。
            Flow {
                id: handoverButtonRow
                Layout.fillWidth: true
                layoutDirection: Qt.RightToLeft
                // 行间距也随字号因子走，否则字号缩小时按钮行仍按 8px 排、白白多占宽度。
                spacing: Math.round(8 * ScreenTools.uiTextScaleFactor)
                // 宽度单点在 `OpsCommon.fitRowButtonWidths`（参数见该函数注释）。
                readonly property var _buttonWidths: OpsCommon.fitRowButtonWidths(
                    width, spacing,
                    [handoverPrimaryBtn.implicitWidth, handoverRejectBtn.implicitWidth])
                OpsDialogButton {
                    id: handoverPrimaryBtn
                    /// 这张单据是不是自己提的 ⇒ 主按钮是【撤回】（作废自己的申请）而不是【确认接管】。
                    readonly property bool _mine: _confirmHandover && OpsCommon.isMine(_confirmHandover, AuthController.userId)
                    text: _mine ? qsTr("撤回") : qsTr("确认接管")
                    // 2026-11-07 用户裁定：
                    //   绿 = 推荐点击且无危险 ⇒ 【确认接管】（正常业务流程）
                    //   白 = 不改变状态/作废 ⇒ 【撤回】
                    //   （旧的蓝 `#1f6fd0` 已取消：主操作统一用绿，不再引入第三种色相。）
                    kind: _mine ? "cancel" : "primary"
                    width: handoverButtonRow._buttonWidths[0]
                    onClicked: {
                        var act = _mine ? _cancelHandover : _acceptHandover
                        act(OpsCommon.handoverId(_confirmHandover), function(ok, err) {
                            if (ok) return   // 关框由 `_onHandoverActionSucceeded` 单点负责
                            _handoverActionError = err + qsTr("；仍失败请通知对方人工处理")
                        })
                    }
                }
                OpsDialogButton {
                    id: handoverRejectBtn
                    text: qsTr("拒绝")
                    // 2026-11-07 用户裁定：白 = 取消/拒绝/撤回（不改变状态的一侧）。
                    // ⚠️ 这**不是**回到"白按钮"那个老问题：那次是主操作也没有颜色；
                    //    现在【确认接管】是绿的，白只表示"这一侧是退出"。
                    kind: "cancel"
                    width: handoverButtonRow._buttonWidths[1]
                    // ‼️ 成功分支**什么都不做**（2026-10-10）：关框与清账已由
                    //    `_onHandoverActionSucceeded` 在动作函数**内部**做掉。这里再关一次
                    //    虽无害，但会让"谁负责关这个框"多出一个落点——本轮要消掉的正是这类
                    //    多落点（弹框两个按钮 + 卡片两个入口，四处各关一次必然漂移）。
                    onClicked: _rejectHandover(OpsCommon.handoverId(_confirmHandover), function(ok, err) {
                        if (ok) return
                        _handoverActionError = err + qsTr("；仍失败请通知提出方撤回重提")
                    })
                }
            }
        }
    }

    /// 「那条交接在你眼皮底下消失了」的**通知框**（2026-10-10，用户要求
    /// 「关掉这个界面后，可以弹出一个通知框（也在交接确认的位置和尺寸）」）。
    ///
    /// ‼️ 位置与尺寸**逐字同** `handoverDialog`：同一个 `_handoverAnchorY`、同一个
    ///    `rightPanelWidth`、同一条 `Math.min(..., opsShell.height - height - 12)` 收边。
    ///    它是**接替**那个框出现的——换个地方弹，监控员会以为是另一件事。
    /// ⚠️ 与 `handoverDialog` 唯一的差别是 `modal: false`：它**只是告知**，不该挡住
    ///    监控员接下来的操作（交接确认框挡住是对的，那是在等一个决定）。二者可以同时
    ///    存在（同一轮里旧框作废、新待办又到），此时非 modal 的这个不会被 `_notifyNewPending`
    ///    开的新框"卡住"。
    OpsDialog {
        id: handoverGoneDialog
        parent: opsShell
        // ‼️ 2026-11-22：宽度拴在右栏上（去掉 320 下限与字号因子）；2026-11-28 三轮定稿为
        //    **与任务卡同宽同列** —— 两侧内缩各减各的，规则单点在 `OpsCommon.panelDialogWidth`。
        //    内容由正文折行、按钮 `Flow` 折行适配。
        width: OpsCommon.panelDialogWidth(opsShell.rightPanelWidth, opsShell.width, opsShell.dialogLeftGap, opsShell.dialogRightGap)
        x: OpsCommon.panelDialogX(opsShell.rightPanelWidth, opsShell.width, opsShell.dialogLeftGap)
        // ‼️ 2026-11-22：再夹 `Math.max(0, …)` —— 弹框宽度跟着窄右栏走之后正文折行更多，极小窗口
        //    （横屏手机）里高度可能超过窗口，原式会给出负 `y`，把标题和正文顶到窗口上方。
        //    ⚠️ 只保证"从上缘起可见"；比窗口还高时仍需滚动才能看完（尚未实现）。
        y: opsShell._handoverAnchorY < 0
           ? Math.max(0, (opsShell.height - height) / 2)
           : Math.max(0, Math.min(opsShell._handoverAnchorY + 6, opsShell.height - height - 12))
        modal: false
        // ‼️ 告警档（用户 2026-10-10 第五轮）：「告警类提示框不应该与其他提示框采用
        //    相同色系」。分档判据不是"重要不重要"，是**要不要人做决定** ——
        //    `handoverDialog` 是等你选【取消】还是【回航】的**对话**，这个是**广播**
        //    （只告知、10 秒自关、不需要人做任何决定）⇒ 换色系，让人一眼看出"这条不用回"。
        //    ⚠️ 别写回"没有任何可选项"：本框底下有一颗【知道了】按钮（框内按钮行的 `Flow` 里，
        //       `onClicked: handoverGoneDialog.close()`）。"可选项"在这里指**要不要人做决定**，
        //       不是"有没有按钮" —— 关闭只算"看完就走"。
        // ⚠️ 色值一个都不在这里写：全在 `OpsDialog.qml`，这里只传开关。
        alert: true
        title: qsTr("交接已结束")

        // 用户 2026-10-10 明示「这个通知框在 5 秒后自动关闭」；同日后续一轮改为 **10 秒**。
        // ‼️ 上面那句引文里的"5 秒"**保留不改** —— 那是当时的原话，不是笔误（新要求见
        //    `handoverGoneTimer` 处，那里同时写着新的用户原话）。
        // ⚠️ 用 `restart()` 而**不是** `start()`：`start()` 在计时器已运行时是**空操作**
        //    ⇒ 连着弹两次时，第二次会继承上一次的剩余时间，表现为"第二个通知一闪而过"。
        onOpened: handoverGoneTimer.restart()

        ColumnLayout {
            width: parent.width
            spacing: 8
            // ‼️ 用户 2026-10-10 第七轮：「这个这几个对话框中，增加一个警告图标，就是三角形
            //    外框，里边有个叹号那个。位置在标题一下，警告文字的左边」。范围由用户裁定为
            //    **通知类**（「他是通知类的，警告只是更重要的通知」）—— 本框正是那一档：
            //    只告知、10 秒自关、**不需要人做任何决定**，与上面 `alert: true` **同一条判据**。
            //    ⚠️ 别写回"没有任何可选项"：本框下面有一颗【关闭】按钮，那样说与事实不符。
            //      判据是**这个框要不要人做决定**，不是"有没有按钮" —— 关闭只算"看完就走"。
            //      （真·零个 `close()` 的是 `OpsView.qml` 的 `landBlockDialog`，那边才适用那句。）
            // ⚠️ `Layout.alignment: Qt.AlignTop` 不能省：`RowLayout` 缺省把图标**垂直居中**，
            //    正文一折行，图标就飘到文字块中间，不再是"正文第一行的左边"。
            RowLayout {
                Layout.fillWidth: true
                spacing: 8
                OpsWarnIcon {
                    Layout.alignment: Qt.AlignTop
                    color: handoverGoneDialog.warnIconColor
                }
                Text {
                    Layout.fillWidth: true
                    // 字色由告警档给出（暗黄底 `#6b4e00` 上的 `#fff8e1`，7.28:1），不写死在这里 ——
                    // 与 `handoverDialog` 同一条纪律：**字色跟着底走**。用户第六轮把底压暗，
                    // 框里每个字色就都得跟着翻一遍（实算表在 `OpsDialog.qml` 文件头）。
                    color: handoverGoneDialog.bodyColor; font.pixelSize: Math.round(13 * ScreenTools.uiTextScaleFactor)
                    wrapMode: Text.Wrap
                    text: _handoverGoneText
                }
            }
            // ‼️ `Flow` + RTL（2026-11-22）：原先 `RowLayout` + 前导 `Item{fillWidth}`
            //    把按钮推到右缘；弹框与右栏严格等宽后窄栏可能放不下按钮文字，改由 RTL
            //    `Flow` 既贴右缘又能在放不下时夹到行宽（单颗按钮同样夹）。
            Flow {
                Layout.fillWidth: true
                layoutDirection: Qt.RightToLeft
                spacing: Math.round(8 * ScreenTools.uiTextScaleFactor)
                // 手动出口：对正在看别处的人，倒计时是必要的；对已经读完的人，它是白等。
                // ⚠️ 这里**刻意不写死秒数** —— 2026-10-10 倒计时由 5 秒改成 10 秒时，原句里
                //    两处写死的"5 秒"都得跟着改。**别再写回数字**，要改只改 `handoverGoneTimer`。
                OpsDialogButton {
                    text: qsTr("知道了")
                    // 2026-11-07 用户裁定：它只是"看完就走"的关闭，**不改变任何状态**
                    // ⇒ 归入取消档（白），不算"推荐执行"的绿。判据与 `alert: true` 同一条：
                    // 这个框要不要人做决定 —— 不要。
                    kind: "cancel"
                    width: Math.min(implicitWidth, parent.width)
                    onClicked: handoverGoneDialog.close()
                }
            }
        }
    }

    Timer {
        id: handoverGoneTimer
        // 用户 2026-10-10 后续一轮：「把警告框的倒计时5秒换成10秒」。
        // 原为 5000 —— 那是同一用户在前一轮定的（「这个通知框在 5 秒后自动关闭」，
        // 引文原样留在框上 `onOpened` 那条注释里，**没有改它**）。
        // ⚠️ 这里只动常量：`onOpened` 用 `restart()` 而不用 `start()` 的那条时序纪律不变。
        interval: 10000
        repeat: false
        onTriggered: handoverGoneDialog.close()
    }

    /// 「选中的那条航班」。**数据源随视图分流**，不是恒取 `_tasks`：
    ///   站点视图 → `_tasks`（`/api/snapshot/ops/overview?view=site`）；
    ///   监控员视图 → ③ 的 `_routeTasks`（`/ops/route-tasks`）。
    ///
    /// ‼️ 监控员视图**必须**换源：两个端点的入选判据**不是一套**——
    ///   · ② `overview?view=route` 看的是**任务**状态：`t.status='IN_FLIGHT'`
    ///     （或存在 PENDING 的 ROUTE 交接）；
    ///   · ③ `/ops/route-tasks` 看的是**无人机**状态：`u.status IN ('READY_TO_TAKEOFF',
    ///     'TAKEOFF','IN_FLIGHT','LANDING','RETURNING','EMERGENCY_LANDING')`（或挂未闭环异常）。
    ///   故除 `IN_FLIGHT` 外的每个阶段（`READY_TO_TAKEOFF`/`TAKEOFF`/`LANDING`/`RETURNING`/
    ///   `EMERGENCY_LANDING`）都是「② 回 0 行、③ 有这一行」。此时若仍读 `_tasks`，下面的
    ///   循环一次都不执行、回退那行又因 `length === 0` 返回 null ⇒ `_selectedTask()` 为 null。
    ///   而它的消费者是 `_selectedVehicle`（经 `OpsCommon.matchDeviceToVehicle` 按 `device_id`
    ///   匹配载具），后者直接喂底部状态栏与姿态仪/罗盘 ⇒ 症状是那一整排显示 "—"，
    ///   看着像"数据不刷新"，实则是**没选中任何载具**。
    ///   ⚠️ 其中 `TAKEOFF` 一段最要命：那正是「TAKEOFF→IN_FLIGHT 由 VTOL 转换完成驱动」
    ///      要被观察的阶段，而它整个落在 ② 的空窗里。
    ///
    /// ⚠️ 别把「监控员视图的 `_tasks` 恒 0 行」（`RomView.qml` 与 `zoomLevel` 两处注释）
    ///    当**结构保证**：那是**经验结论**，任务一旦 `IN_FLIGHT` ② 就有行。分流判据取
    ///    `routeLayersEnabled` 而不是"`_tasks` 空不空"，正是为了不依赖那件事。
    ///
    /// ⚠️ 两个端点的 task 元素都带 `device_id`（后端 `RouteTasks` 的 `opsRouteTaskItem.DeviceID`，
    ///    且其 WHERE 已用 `u.device_id > 0` 剔除未指派行），故换源后匹配成立。
    /// ⚠️ 判据沿用 `routeLayersEnabled`——与地图 marker 那处**同一个**分流条件，
    ///    不新增第二个会漂移的口径。
    ///
    /// ‼️ 兜底**不能**取 `src[0]`（2026-09-27 实测修复）：③ 是 `ORDER BY t.id DESC`，而它的
    ///    候选集里**同时**有"别的飞机"的任务——真库实测 `user_rom`(user_id=20) 的候选首条是
    ///    `91104`（`TASK-00101`，任务已 `CANCELED`，但它的飞机 `uav 9102` 状态仍是
    ///    `READY_TO_TAKEOFF` ⇒ 仍入选），而场上**只建链了一架**（`sys 152` / `device_id
    ///    10000385`，即 uav 6 那条 `91103`）。于是 `matchDeviceToVehicle` 拿 `device_id 91002`
    ///    找不到载具 ⇒ `_selectedVehicle` 为 null ⇒ 底部整排与姿态仪/罗盘显示 "—"，
    ///    而**地图箭头照常动**（L3 marker 吃 `_routeDevices`，一架飞机一个 delegate，
    ///    10000385 那个自己匹配得上）——「一个活一个死」正是两条路吃不同数组造成的。
    ///
    /// ‼️ 这条兜底同时是**对上一版修复的回退修正**：上一版只换了数据源、兜底仍是 `src[0]`，
    ///    结果是「`TAKEOFF`/`READY` 阶段没修好（仍旧取到 91104）+ `IN_FLIGHT` 阶段反而新坏」
    ///    （旧代码只吃 ② 的 `IN_FLIGHT` 子集，那时 `src[0]` 恰好就是那架在飞的）。
    ///
    /// 判据取「**其设备当前已建链**」而不是"状态更高"之类：这是客户端**唯一**的客观信号，
    /// 且与 `_routeDevices` 那侧 marker 能画出来的条件是同一个（载具已建链）。
    /// ⚠️ 读 `vehicles.count` 是**依赖注册**不是顺手读一下：`vehicles` 是 `CONSTANT` 属性，
    ///    本函数被 `_selectedVehicle` 的绑定调用，少了这一读，载具建链后那个绑定不会重估。
    function _selectedTask() {
        var src = routeLayersEnabled ? _routeTasks : _tasks
        if (!src || src.length === 0) return null
        // ① 用户显式点过的那一行，永远优先——哪怕它对应的飞机没建链（那时仪表显示 "—" 是对的，
        //    因为"选中的那架没上线"与"没选中任何架"是两回事）。
        for (var i = 0; i < src.length; i++) {
            if (src[i].task_id === _selectedTaskId) return src[i]
        }
        // ② 没点过：优先取「其设备当前已建链」的那条任务。
        //    ⚠️ `vs` 必须在**本函数内**读一次作为实参传给 `matchDeviceToVehicle`：
        //       `OpsCommon` 是 `.pragma library`，其函数体内读属性不注册依赖。
        var vs = QGroundControl.multiVehicleManager.vehicles
        if (vs && vs.count > 0) {
            for (var j = 0; j < src.length; j++) {
                if (OpsCommon.matchDeviceToVehicle(src[j], vs)) return src[j]
            }
        }
        // ③ 一架都没建链：退回第一条（保持原行为，界面显示 "—"）。
        return src[0]
    }

    //-------------------------------------------------------------------------
    // 回航选点流程（2026-11-07，站点视图与监控员视图共用）
    //-------------------------------------------------------------------------
    OpsReturnFlow {
        id: _returnFlow
        // ‼️ `OpsShell.qml` 的根 id 是 `opsShell`，**没有** `root`。写成 `root` 会在运行时报
        //    `ReferenceError: root is not defined`，且只在打开回航流程时才暴露。
        shell: opsShell
        // 取飞机与清理原航线的钩子由视图写 `returnFlow.vehicleFn` 注入 ——
        // `OpsView` / `RomView` 各有一份 `_vehicleForTask`，`OpsShell` 自己没有。
        // （曾经在 shell 上放过 `returnVehicleFn` 中转属性，但从来没人给它们赋值，
        //   是死接线；删掉以免后来人以为还能从 shell 层注入。）
        // `message` 是 Flow 对外的提示通道。不接这个处理器，写库失败 / 模式切换失败
        // 会全部静默消失——用户只看到弹窗关掉，以为回航生效了。
        onMessage: function (title, text) {
            QGroundControl.showMessageDialog(opsShell, title, text)
        }
    }
    property alias returnFlow: _returnFlow

    //-------------------------------------------------------------------------
    // 备降选点流程（2026-11-09，设计稿 §7；监控员视图）
    //-------------------------------------------------------------------------
    OpsDivertFlow {
        id: _divertFlow
        // ‼️ 同 `_returnFlow`：本文件根 id 是 `opsShell`，**没有** `root`。
        shell: opsShell
        // 取飞机的钩子由视图写 `divertFlow.vehicleFn` 注入（各视图有自己的 `_vehicleForTask`）。
        onMessage: function (title, text) {
            QGroundControl.showMessageDialog(opsShell, title, text)
        }
    }
    property alias divertFlow: _divertFlow

}
