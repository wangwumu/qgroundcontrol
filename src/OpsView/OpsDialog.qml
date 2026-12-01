import QtQuick
import QtQuick.Controls

import QGroundControl.Controls

/*!
    \qmltype OpsDialog
    \brief OpsView / OpsShell 家族动作弹框的**共用皮肤**（用户 2026-10-08 第四轮）。

    「与任务卡片同族」的那一组色，原先是**各弹框各写一份**。用户第四轮要求
    「选择完机位后，进入确认界面的风格也要与此相同。包括航线签出，站点提示签入的
    对话框，也要此风格」⇒ 改为**单点定义**：改配色只改这里一处，
    不会再出现"改了三个、还剩一个浅底混在里面"。

    ‼️ 覆写的是两件**必须成对**的东西，缺一都会留下看不见的字：

      · `background` —— 深色卡底。不换它，深色家族的文字落在平台默认的**白底**
        `Dialog` 上（`OpsShell.qml` 实测未覆写时 `palette.window = #ffffff`）。
      · `header`    —— `Dialog.title` 是交给**缺省 header**（一个 `Label`）渲染的，
        而 `Label` 缺省字色是**深色**。只换 `background` 的话标题直接压在深底上。

    这两条是同一个病的两面 —— "只改背景"这个漏项在本仓已经踩过一次
    （`slotDialog` 2026-10-08 第三轮）。

    ⚠️‼️ 底色一换，**框内所有字色都要跟着换**，不是只换标题。
    浅底那套色搬到深绿底 `#0f2f2c` 上的**实算**对比度（WCAG 相对亮度公式，
    本机 python 一行可复现）：

        `#1565c0` 深蓝 → **2.50:1**（白底上 5.75:1）
        `#c62828` 深红 → **2.55:1**（白底上 5.62:1）
        `#1f2937` 深灰 → **1.02:1**（白底上 14.68:1 —— 即"看不见"）

    ⇒ 一律改用深底家族（括号内为在 `#0f2f2c` 上的实算值，全部过 AA 4.5:1）：

        正文 `#e6edf7`(12.18) · 次要 `#9fb3d4`(6.75) · 警示 `#ffc107`(8.80) · 错误 `#ff6b6b`(5.17)

    结论与 `slotDialog` 2026-10-08 那条**同源**：**字色跟着底走**。
    两个值都不"错"，错的是把某个底上量过的色搬到另一个底上。

    \note 使用者只需给 `id` / `parent` / `width` / `x` / `y` / `title` 和正文；
    `background` 与 `header` **不要再在本组件实例里覆写**（同一处有两个定义会打架）。
    要换色系**不覆写**，改传下面那个 `alert` 开关。
    **通知类**的框另在正文左边摆一个 `OpsWarnIcon`（见文件末那一段）。

    ---- 告警档（用户 2026-10-10 第五轮；第六轮把底压暗）----

    用户原话（第五轮）：「告警类提示款不应该与其他提示框采用相同色系；……背景和边框
    改为黄色系颜色，背景为淡黄色。文字使用与背景反差较大的颜色」。
    第六轮订正：「提示框的背景已经接近白色了，需要在深一些。我刚才说错了，背景的黄色
    应该比边框暗一些，采用暗黄色」。

    ⇒ 这里多一个 `alert` 开关，**只换色系、不换结构**。判据不是"重要不重要"，是
    **这个框要不要人做决定**：要（确认/拒绝/接管）＝深绿卡；只是**告知**一件事、
    看完就走（「交接已结束」通知，10 秒自关）＝暗黄告警卡。前者是对话，后者是广播。

    ‼️ 换的不止边框：**底、边、标题、正文四处一起换**。第六轮把底压暗之后这一条更
    要紧 —— 底一动，框里每个字色都得跟着翻。暗黄底 `#6b4e00` 上的实算值（同一套
    WCAG 公式，本机 python 可复现）：

        正文 `#fff8e1` 米白   → **7.28:1**
        标题 `#ffe082` 浅琥珀 → **5.98:1**（14px bold 属小文本，过 AA 4.5:1）
        边框 `#ffca28` 亮琥珀 → **5.06:1**（非文字，AA 门槛 3:1）

    ‼️ 用户第六轮的判据是**底要暗于边框**（第五轮恰好相反：浅底配深边）。两条都成立，
    方向却相反 —— 动这一档的色值时，第一件事是复核 `L(底) < L(边)` 还成不成立，
    实算表就在上面（`#6b4e00` L=0.0857 < `#ffca28` L=0.6365）。

    ⚠️ 第六轮之后，**上一版那条反面教材不再成立，别照抄**：「深底家族的 `#e6edf7`
    搬到这一档等于看不见」是浅黄底 `#fff8e1` 上的事（那里 1.11:1）；暗黄底宽容得多，
    `#e6edf7` 在这里是 **6.56:1，过 AA**。现在选 `#fff8e1` 是**为了黄色系一致**，
    不是因为别的色看不见。

    深绿档的四个原值**一个都没动**（正文 12.18 / 边框 4.79，同一脚本可复核）。

    ---- 通知类标记图标（用户 2026-10-10 第七轮）----

    用户原话：「这个这几个对话框中，增加一个警告图标，就是三角形外框，里边有个叹号
    那个。位置在标题一下，警告文字的左边」；范围由用户裁定：「你自己判断，这个不是
    功能类的，比如选择机位肯定不在范围你。他是通知类的，警告只是更重要的通知」。

    ⇒ **与 `alert` 是同一把尺子**：这个框要不要人做决定。要（确认 / 拒绝 / 接管）＝
      不加；只告知、看完就走＝加。所以两个加图标的框与告警档大体同域，但**不是同一个
      开关** —— 图标由实例自己摆（皮肤管不到实例的正文布局），线色仍只在本文件定义。
*/
Dialog {
    id: opsDialogRoot

    /// 告警档开关（用户 2026-10-10）。`false`（缺省）＝深绿卡片家族，动作弹框用；
    /// `true` ＝淡黄告警卡片，**只告知、不需决定**的提示用。
    /// ‼️ 实例**只传这个开关**，不传色值 —— 色值全部留在本文件，见上面那段纪律。
    property bool alert: false

    // 四个色值仍**只在本文件定义一处**。改配色改这里，不会漏改某一个实例。
    /// ‼️ 告警档是「暗底 + 亮边」，深绿档也是「暗底 + 亮边」—— 两档都满足用户
    ///    第六轮那条「底要暗于边框」，但**色相相反**（绿 vs 黄）。别把任一档的
    ///    底/边明暗关系套到另一档上，实算表在文件头。
    readonly property color cardColor:   alert ? "#6b4e00" : "#0f2f2c"
    /// 深绿档的边色与 `TaskListPanel.qml` 的**进站任务卡片**
    /// （`inboundCardColor` / `inboundCardBorderColor`）**同值** ——
    /// 降落站点的任务卡就是进站卡，用户说的"跟降落卡片风格相同"= 这一组。
    /// 改深绿档配色时 `TaskListPanel.qml` 与这里要**一起看**；告警档与之无关。
    readonly property color borderColor: alert ? "#ffca28" : "#26a69a"
    readonly property color titleColor:  alert ? "#ffe082" : "#e6edf7"
    /// 正文字色，**跟着底走**（见文件头那张实算表）。
    readonly property color bodyColor:   alert ? "#fff8e1" : "#e6edf7"

    /// **通知类标记图标**（`OpsWarnIcon`）的线色 —— 用户 2026-10-10 第七轮。
    /// 图标的位置由实例自己摆，**色值只在这里**：实例写 `color: <id>.warnIconColor`，
    /// 不写死 hex。两个值都是上面两张表里**已经有、量过**的色，没有新引入：
    ///     深绿底 `#0f2f2c` 上 `#ffc107` → **8.80:1**
    ///     暗黄底 `#6b4e00` 上 `#ffe082` → **5.98:1**
    /// 图标是非文字图形（AA 门槛 3:1）⇒ 两档都过；且都取自本档已有的"警示 / 标题"色，
    /// 与框内其它字色同源，不会引入第三个色相。
    readonly property color warnIconColor: alert ? "#ffe082" : "#ffc107"

    /// 内容留白：Basic 风格 `Dialog` 的 padding 默认是**固定 12**
    /// （Qt 6.11.1 `Basic/Dialog.qml` 的 `padding: 12`）。不缩放的话，字号 0.2×
    /// 时弹框宽约 64，两侧 24 的内边距占去 38%，剩下能用 40（占内容区 60%）。
    /// ‼️ 2026-11-22：弹框宽度改为**拴在右边栏上**（`OpsCommon.panelDialogWidth`）后，
    ///    留白不能再**只**跟字号因子走 —— 字号 4×（UI 200% × 字体 200%，两项设置的上限）
    ///    时 12×4=48，会占去 205 宽右栏的 47%，内容区只剩 109，正文退化成两三字一行。
    ///    ⇒ 再按**宽度**封顶：留白最多占宽度的 1/12。100% 时 320 宽 ⇒ 上限 26，不生效；
    ///    只有窄栏 + 大字号同时出现时才由它接管。
    /// ‼️ 2026-11-28（三轮定稿）：**弹框与任务卡同宽同列** ——
    ///    宽度 = 右栏宽 − 左侧内缩 − 右侧内缩，x = 右栏左缘 + 左侧内缩；
    ///    两个内缩量由调用点传 `<view>.dialogLeftGap` / `<view>.dialogRightGap`，
    ///    即任务卡自己的那两条留白（OpsView/OpsShell 10/20，RomView 8/8）。
    ///    第一轮症状：右栏右缘压在窗口内容区右缘上，弹框与右栏等宽 ⇒ 1 px 边框落在窗口
    ///    最后一列，最大化时就是屏幕边缘（PC 上肉眼即"右侧边线出界"；Android 全屏无此差）。
    ///    第二轮用户裁定：「右侧与任务卡片有边界对齐」—— 减的是卡片那段留白，
    ///    不是一个手调常数。第三轮：「干脆左边缘也与任务卡片左边缘对齐」⇒ 左侧同理。
    ///    ⇒ 上面 2026-11-22 那句「与右边栏」应读作**与任务卡同宽同列**。
    /// ⚠️ 本组件的实例（当前 13 处，分布在 7 个文件）**都显式给 `width`**，所以
    ///    `padding ← width` 不会与 `width ← implicitWidth ← padding` 形成环；
    ///    新增实例必须同样显式给宽度。
    padding: Math.round(Math.min(12 * ScreenTools.uiTextScaleFactor, width / 12))

    background: Rectangle {
        color: opsDialogRoot.cardColor
        radius: 4
        border.width: 1
        border.color: opsDialogRoot.borderColor
    }

    // ‼️ `text: opsDialogRoot.title` 而不是裸写 `title`：`header` 的求值作用域在派生
    //    组件内部，裸写要靠 unqualified access 的兜底查找。加根 id 把它钉死。
    header: Item {
        implicitHeight: opsDialogTitle.implicitHeight + Math.round(20 * ScreenTools.uiTextScaleFactor)
        Text {
            id: opsDialogTitle
            anchors { left: parent.left; right: parent.right; top: parent.top
                      margins: Math.round(10 * ScreenTools.uiTextScaleFactor) }
            text: opsDialogRoot.title
            color: opsDialogRoot.titleColor; font.pixelSize: Math.round(14 * ScreenTools.uiTextScaleFactor); font.bold: true
            elide: Text.ElideRight
        }
    }
}
