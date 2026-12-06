import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs

import QGroundControl
import QGroundControl.Controls
import QGroundControl.FlyView

Item {
    required property var guidedValueSlider

    /// 是否显示「飞行模式」按钮（含点开的模式下拉抽屉）。
    /// FlyView 用默认值 true；OpsView/RomView 传 false —— 这两个视图的模式变更
    /// 一律走各自的业务流（起飞/回航/降落/终止），不允许从工具条直接切模式。
    property bool showFlightModeIndicator: true

    /// 右侧载具遥测指示器区（电池/卫星/RSSI 等）的实际占宽。宿主视图可据此把自绘
    /// 控件让开这块区域——OpsView/RomView 的命令条扩展区就是这么避让的（见 OpsShell.qml）。
    /// 随指示器显隐动态变化：无载具时仅剩两侧边距，建链后为整排图标宽。
    readonly property real indicatorsWidth: flyViewIndicators.width

    /// 指示器查询弹框（005 GPS / 006 电池 / 008 电调）要对齐的宿主 OpsShell，
    /// 由 OpsShell.qml 注入；FlyView 没有右栏 ⇒ 保持 null，弹框按窗口居中。
    /// 不在这里读 rightPanelWidth 再传数值：弹框自己需要 shell 的五个属性
    /// （含 `height` 与两个 gap），传对象才只有一个口径来源。
    property var dialogShell: null

    /// 指示器要描述的载具；**undefined ⇒ 不注入**，指示器保持缺省（activeVehicle，
    /// FlyView 口径）；OpsShell 注入 `_selectedVehicle`（可能为 null ⇒ 空态）。
    /// 口径与右栏设备状态条一致：多机同屏时指示器必须描述"选中任务那架"。
    property var selectedVehicle: undefined

    /// 是否显示多机选择器。它切 `activeVehicle`，与 OpsShell 的「选中任务」冲突；
    /// OpsShell 注入 false（FlyView 缺省 true）。
    property bool allowVehicleSelector: true

    /// 左侧原生控件（Q 图标 / 主状态 / 飞行模式）的**实际占宽**。命令条上的自绘扩展区
    /// 靠右停放，必须知道左边占到哪，才能算出"还剩多少可放"（`OpsShell.qml` 用它）。
    /// ⚠️ 建链后飞行模式指示器会冒出来，这个宽度**会变**——别把它当常量缓存。
    readonly property real leftPanelWidth: leftPanelLayout.width

    id:     control
    width:  parent.width
    height: ScreenTools.toolbarHeight

    property var    _activeVehicle:     QGroundControl.multiVehicleManager.activeVehicle
    property bool   _communicationLost: _activeVehicle ? _activeVehicle.vehicleLinkManager.communicationLost : false
    property color  _mainStatusBGColor: qgcPal.brandingPurple
    property real   _leftRightMargin:   ScreenTools.defaultFontPixelWidth * 0.75
    property var    _guidedController:  globals.guidedControllerFlyView

    function dropMainStatusIndicatorTool() {
        mainStatusIndicator.dropMainStatusIndicator();
    }

    QGCPalette { id: qgcPal }

    QGCFlickable {
        anchors.fill:       parent
        contentWidth:       toolBarLayout.width
        flickableDirection: Flickable.HorizontalFlick

        Row {
            id:         toolBarLayout
            height:     parent.height
            spacing:    0

            Item {
                id:     leftPanel
                width:  leftPanelLayout.implicitWidth
                height: parent.height

                // Gradient background behind Q button and main status indicator
                Rectangle {
                    id:         gradientBackground
                    height:     parent.height
                    width:      mainStatusLayout.width
                    opacity:    qgcPal.windowTransparent.a

                    gradient: Gradient {
                        orientation: Gradient.Horizontal
                        GradientStop { position: 0; color: _mainStatusBGColor }
                        //GradientStop { position: qgcButton.x + qgcButton.width; color: _mainStatusBGColor }
                        GradientStop { position: 1; color: qgcPal.window }
                    }
                }

                // Standard toolbar background to the right of the gradient
                Rectangle {
                    anchors.left:   gradientBackground.right
                    anchors.right:  parent.right
                    height:         parent.height
                    color:          qgcPal.windowTransparent
                }

                RowLayout {
                    id:         leftPanelLayout
                    height:     parent.height
                    spacing:    ScreenTools.defaultFontPixelWidth * 2

                    RowLayout {
                        id:         mainStatusLayout
                        height:     parent.height
                        spacing:    0

                        QGCToolBarButton {
                            id:                 qgcButton
                            objectName:         "toolbar_qgcLogo"
                            Layout.fillHeight:  true
                            icon.source:        "/res/QGCLogoWhite.svg"
                            logo:               true
                            onClicked:          mainWindow.showToolSelectDialog()
                        }

                        MainStatusIndicator {
                            id:                 mainStatusIndicator
                            objectName:         "toolbar_mainStatusIndicator"
                            Layout.fillHeight:  true
                        }
                    }

                    QGCButton {
                        id:         disconnectButton
                        text:       qsTr("Disconnect")
                        onClicked:  _activeVehicle.closeVehicle()
                        visible:    _activeVehicle && _communicationLost
                    }

                    FlightModeIndicator {
                        objectName:         "toolbar_flightModeIndicator"
                        Layout.fillHeight:  true
                        visible:            control.showFlightModeIndicator && _activeVehicle
                    }
                }
            }
            Item {
                id:     centerPanel
                // center panel takes up all remaining space in toolbar between left and right panels
                width:  Math.max(guidedActionConfirm.visible ? guidedActionConfirm.width : 0, control.width - (leftPanel.width + rightPanel.width))
                height: parent.height

                Rectangle {
                    anchors.fill:   parent
                    color:          qgcPal.windowTransparent
                }

                GuidedActionConfirm {
                    id:                         guidedActionConfirm
                    height:                     parent.height
                    anchors.horizontalCenter:   parent.horizontalCenter
                    guidedController:           control._guidedController
                    guidedValueSlider:          control.guidedValueSlider
                    messageDisplay:             guidedActionMessageDisplay
                }
            }

            Item {
                id:     rightPanel
                width:  flyViewIndicators.width
                height: parent.height

                Rectangle {
                    anchors.fill:   parent
                    color:          qgcPal.windowTransparent
                }

                FlyViewToolBarIndicators {
                    id:     flyViewIndicators
                    height: parent.height
                    dialogShell:          control.dialogShell
                    selectedVehicle:      control.selectedVehicle
                    allowVehicleSelector: control.allowVehicleSelector
                }
            }
        }
    }

    // The guided action message display is outside of the GuidedActionConfirm control so that it doesn't end up as
    // part of the Flickable
    Rectangle {
        id:                         guidedActionMessageDisplay
        anchors.top:                control.bottom
        anchors.topMargin:          _margins
        x:                          control.mapFromItem(guidedActionConfirm.parent, guidedActionConfirm.x, 0).x + (guidedActionConfirm.width - guidedActionMessageDisplay.width) / 2
        width:                      messageLabel.contentWidth + (_margins * 2)
        height:                     messageLabel.contentHeight + (_margins * 2)
        color:                      qgcPal.windowTransparent
        radius:                     ScreenTools.defaultBorderRadius
        visible:                    guidedActionConfirm.visible

        QGCLabel {
            id:         messageLabel
            x:          _margins
            y:          _margins
            width:      ScreenTools.defaultFontPixelWidth * 30
            wrapMode:   Text.WordWrap
            text:       guidedActionConfirm.message
        }

        PropertyAnimation {
            id:         messageOpacityAnimation
            target:     guidedActionMessageDisplay
            property:   "opacity"
            from:       1
            to:         0
            duration:   500
        }

        Timer {
            id:             messageFadeTimer
            interval:       4000
            onTriggered:    messageOpacityAnimation.start()
        }
    }

    ParameterDownloadProgress {
        anchors.fill: parent
    }
}
