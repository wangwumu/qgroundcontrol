import QtQuick

import QGroundControl
import QGroundControl.Controls
import QGroundControl.Toolbar

Item {
    id:            root
    objectName:    "flyViewToolBarIndicators"
    implicitWidth: mainLayout.width + _widthMargin

    /// 指示器查询弹框（005/006/008）贴的宿主 OpsShell；FlyView 下为 null。
    /// 由 FlyViewToolBar 转发（再往上由 OpsShell.qml 注入）。宣告该属性的指示器
    /// 才会收到它——`onLoaded` 里按「属性存在」判定，不认识的指示器不受影响。
    property var dialogShell: null

    /// 指示器要描述的载具（注入到指示器的 `vehicle`）。**undefined ⇒ 不注入**，
    /// 指示器保持自身缺省绑定（`activeVehicle`，FlyView 口径）；**null ⇒ 空态**，
    /// OpsShell 恒注入 `_selectedVehicle`——未选中任务 / 选中机未建链时为 null，
    /// 指示器应什么都不显示，而不是回退到「最先建链的那架」。两个值必须区分开。
    property var selectedVehicle: undefined

    /// 是否显示多机选择器。它切的是 `activeVehicle`，与上面由任务决定的
    /// `selectedVehicle` 是两个口径；OpsShell 注入 false（FlyView 缺省 true）。
    property bool allowVehicleSelector: true

    property var  _activeVehicle:           QGroundControl.multiVehicleManager.activeVehicle
    property real _toolIndicatorMargins:    ScreenTools.defaultFontPixelHeight * 0.66
    property real _widthMargin:             _toolIndicatorMargins * 2

    /// 把宿主侧的输入注入给**声明了对应属性**的指示器（GPS/电池/电调）；未声明的
    /// 跳过——不能盲赋值（QML 对象对不存在的属性赋值会抛 TypeError）。
    function _injectInto(indic) {
        if (!indic) {
            return
        }
        if (indic.dialogShell !== undefined) {
            indic.dialogShell = Qt.binding(function() { return root.dialogShell })
        }
        // ‼️ 判据用 `!== undefined`：`selectedVehicle === null` 是**有效输入**（空态）。
        if (indic.vehicle !== undefined && root.selectedVehicle !== undefined) {
            indic.vehicle = Qt.binding(function() { return root.selectedVehicle })
        }
        if (indic.vehicleSelectorEnabled !== undefined) {
            indic.vehicleSelectorEnabled = Qt.binding(function() { return root.allowVehicleSelector })
        }
    }

    Row {
        id:                 mainLayout
        anchors.margins:    _toolIndicatorMargins
        anchors.left:       parent.left
        anchors.top:        parent.top
        anchors.bottom:     parent.bottom
        spacing:            ScreenTools.defaultFontPixelWidth * 1.75

        Repeater {
            id:     appRepeater
            model:  QGroundControl.corePlugin.toolBarIndicators
            Loader {
                anchors.top:        parent.top
                anchors.bottom:     parent.bottom
                source:             modelData
                visible:            item.showIndicator

                // 只给**声明了**对应属性的指示器（GPS/电池/电调）注入；其余指示器
                // 读这些属性得到 undefined，跳过即可，不盲赋值（见 `_injectInto`）。
                onLoaded: root._injectInto(item)
            }
        }

        Repeater {
            id:     toolIndicatorsRepeater
            model:  _activeVehicle ? _activeVehicle.toolIndicators : []

            Loader {
                anchors.top:        parent.top
                anchors.bottom:     parent.bottom
                source:             modelData
                visible:            item.showIndicator

                // 同 appRepeater：按「属性存在」判定。
                onLoaded: root._injectInto(item)
            }
        }
    }
}
