import QtQuick
import QtQuick.Shapes

/// 启动徽标动画：透明背景的 A 徽标（白 A + 三条青弧 + 白色 squircle 外框）显示在
/// 窗口正中，高度为窗口的 1/3，停留 2 秒后直接放大，直到 A 内部的透明三角形
/// 完全覆盖整个窗口（A 的笔画、外框、弧线全部溢出屏幕），然后结束。
///
/// 用 Shape 而不是 Image/SVG：放大倍率可达 40 倍以上，位图会糊；Shape 是矢量
/// 几何，放大时仍然是清晰的直线/曲线。
///
/// 只在正常启动时播放；单元测试 / simple-boot-test 下完全不显示。
Item {
    id: root
    objectName: "startupLogoEffect"

    readonly property bool _isTestBoot: {
        const args = Qt.application.arguments
        for (let i = 0; i < args.length; ++i) {
            const a = args[i]
            if (a === "--unittest" || a.indexOf("--unittest:") === 0 || a.indexOf("--unittest=") === 0 ||
                a === "--unittest-stress" || a.indexOf("--unittest-stress:") === 0 || a.indexOf("--unittest-stress=") === 0 ||
                a === "--simple-boot-test" || a === "--list-tests")
                return true
        }
        return false
    }

    // 初始高度 = 窗口的 1/3；徽标是 1:1，宽度跟随高度。窗口过窄时按宽度封顶。
    readonly property real logoSize: Math.min(width * 0.9, height / 3)

    // A 内部透明三角形的几何参数（来自 QGCLogoWhite.svg 的 512 坐标）：
    // 内切圆半径 35.73，内切圆圆心在 y=263.28（比徽标中心低约 7.28）。
    // 放大时以这个圆心为原点，透明三角才会在屏幕正中撑开。
    readonly property real counterInradiusRatio: 35.73 / 512
    readonly property real counterCenterYRatio: 263.28 / 512
    readonly property real counterOffset: (counterCenterYRatio - 0.5) * logoSize

    // 目标倍率：让透明三角形的内切圆盖住屏幕矩形的四个角（留 8% 的余量）。
    // 再乘 1.12 的过冲：透明三角在动画结束前就把屏幕完全盖住，白色笔画提前
    // 全部溢出，避免最后一两帧才勉强盖满、看起来像“突然切到主界面”。
    readonly property real targetScale: {
        const r0 = logoSize * counterInradiusRatio
        if (r0 <= 0)
            return 1
        const halfDiagonal = Math.sqrt(width * width + height * height) / 2
        const margin = Math.max(24, logoSize * 0.08)
        return (halfDiagonal + Math.abs(counterOffset) + margin) / r0 * 1.12
    }

    property real zoomScale: 1
    property bool _finished: false

    visible: !_isTestBoot
    z: 1000000

    // 启动首屏的深色底：主界面在地图加载完成前是白屏，白 logo 会几乎看不见。
    // 深色底盖住这段加载期，并在 0.5s 后淡出，把主界面让出来；它只是屏幕
    // 过渡层，不是 logo 的背景—— logo 本身仍然是透明底的。
    Rectangle {
        id: backdrop
        anchors.fill: parent
        z: 0
        opacity: 1
        visible: !root._isTestBoot
        gradient: Gradient {
            GradientStop { position: 0.0; color: "#0B1420" }
            GradientStop { position: 1.0; color: "#161A2C" }
        }
    }

    SequentialAnimation {
        id: backdropIntro
        PauseAnimation { duration: 500 }
        NumberAnimation {
            target: backdrop
            property: "opacity"
            from: 1
            to: 0
            duration: 600
            easing.type: Easing.InOutQuad
        }
    }

    // 徽标本体：父 Item 的局部坐标固定为 512×512，所有几何都在 512 坐标系里；
    // 放大通过 Scale 变换完成，几何顶点直接变换，不会被栅格化。
    Item {
        id: logo
        objectName: "startupLogoShape"

        // 让徽标的视觉中心落在窗口正中；透明三角形的圆心只比中心低 7.28/512，
        // 放大时以它为原点，最终几乎正好在屏幕中心撑开。
        x: root.width / 2 - 256
        y: root.height / 2 - 263.28 + (263.28 - 256) * (root.logoSize / 512)
        width: 512
        height: 512
        opacity: 0
        visible: !root._finished

        transform: Scale {
            origin.x: 256
            origin.y: 263.28
            xScale: (root.logoSize / 512) * root.zoomScale
            yScale: (root.logoSize / 512) * root.zoomScale
        }

        // 白色 squircle 外框。原始路径在 215 坐标系里，这里用自身 Scale 放大到 512。
        Shape {
            width: 512
            height: 512
            ShapePath {
                strokeColor: "#FFFFFF"
                strokeWidth: 8
                fillColor: "transparent"
                PathSvg {
                    path: "M211.5 151.5c0 33-27 60-60 60h-88c-33 0-60-27-60-60v-88c0-33 27-60 60-60h88c33 0 60 27 60 60z"
                }
            }
            transform: Scale {
                origin.x: 0
                origin.y: 0
                xScale: 2.3814
                yScale: 2.3814
            }
        }

        // 三条青弧（与徽标 SVG 完全一致的 512 坐标）。
        Shape {
            width: 512
            height: 512
            ShapePath {
                strokeColor: "#5ECBF1"
                strokeWidth: 15
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                PathSvg { path: "M130 180 A50 50 0 0 1 180 130" }
            }
            ShapePath {
                strokeColor: "#5ECBF1"
                strokeWidth: 15
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                PathSvg { path: "M95 180 A85 85 0 0 1 180 95" }
            }
            ShapePath {
                strokeColor: "#5ECBF1"
                strokeWidth: 15
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                PathSvg { path: "M60 180 A120 120 0 0 1 180 60" }
            }
        }

        // 白 A：两条腿 + 横杠。A 内部不填色，透明三角形保持透明。
        Shape {
            width: 512
            height: 512
            ShapePath {
                strokeColor: "#FFFFFF"
                strokeWidth: 57.6
                fillColor: "transparent"
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: "M118 395 L256 119 L394 395" }
            }
            ShapePath {
                strokeColor: "#FFFFFF"
                strokeWidth: 48
                fillColor: "transparent"
                capStyle: ShapePath.FlatCap
                PathSvg { path: "M172 323 H340" }
            }
        }

        ParallelAnimation {
            id: logoEntry
            NumberAnimation { target: logo; property: "opacity"; from: 0; to: 1; duration: 260; easing.type: Easing.OutCubic }
            onFinished: {
                if (!root._isTestBoot && !root._finished)
                    holdTimer.start()
            }
        }
    }

    // 停留 2 秒后，直接放大到透明三角形盖满屏幕。
    Timer {
        id: holdTimer
        interval: 2000
        onTriggered: zoomAnimation.start()
    }

    NumberAnimation {
        id: zoomAnimation
        target: root
        property: "zoomScale"
        from: 1
        to: root.targetScale
        duration: 1500
        easing.type: Easing.InQuad
        onFinished: {
            if (!root._isTestBoot && !root._finished)
                endHold.start()
        }
    }

    // 到达目标倍率后再停 220ms：此时屏幕已经被透明三角完全盖住、白笔画全部
    // 溢出，留一小段空画面，确保“盖满再结束”这一帧真的被看到。
    Timer {
        id: endHold
        interval: 220
        onTriggered: root.finish()
    }

    // 点击任意位置可直接结束。
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton
        onClicked: root.finish()
    }

    Component.onCompleted: {
        if (root._isTestBoot)
            return
        logoEntry.start()
        backdropIntro.start()
    }

    function finish() {
        if (root._finished)
            return

        root._finished = true
        root.zoomScale = 0
        holdTimer.stop()
        zoomAnimation.stop()
        endHold.stop()
        root.visible = false
    }
}
