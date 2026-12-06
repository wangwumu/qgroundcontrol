pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// 交接班第二步：输入**接收人**用户名与密码。
/// 后台校验通过后返回接收人的会话，QGC 用它整体替换当前登录身份。
///
/// 请求在途期间禁用「确定/取消」与 Esc/点外关闭，并启动超时（15s）：
/// 后台崩溃或网络异常时不能把 QGC 永久卡在这个对话框里。
/// ‼️ 超时不能只关框了事——交接是「换掉整台设备的登录身份」，后台可能已经受理、
///    只是回包丢了。超时后：
///      1. `cancelHandover()` 放弃在途请求，迟到的回包**不得**再 _applySession；
///      2. 本端保持原登录用户不变；
///      3. 明确提示用户退出并重启 QGC 后重新登录（后台实际状态不确定）。
QGCPopupDialog {
    id:                     receiverDialog
    title:                  qsTr("交接班 — 接收人")
    buttons:                Dialog.Ok | Dialog.Cancel
    acceptButtonEnabled:    usernameField.text !== "" && passwordField.text !== ""
                            && !_busy && !_restartRequired
    rejectButtonEnabled:    !_busy

    property bool _busy: false
    /// 超时后为 true：交接结果未知，禁止重试，只允许关闭并按提示重启。
    property bool _restartRequired: false

    readonly property int _timeoutMs: 15000

    function _finishBusy() {
        _busy = false
        timeoutTimer.stop()
        closePolicy = Popup.NoAutoClose | Popup.CloseOnEscape
    }

    onAccepted: {
        receiverDialog.preventClose = true   // 等后台交接结果，不立即关闭
        errorLabel.text = ""
        _busy = true
        closePolicy = Popup.NoAutoClose      // 忙态期间 Esc / 点背景都不许关闭
        timeoutTimer.start()
        AuthController.handover(usernameField.text, passwordField.text)
    }

    // 任何路径关闭对话框（父对象销毁等）都放弃在途请求：
    // 用户已经离开，迟到的回包不得再把值守身份换掉。
    onClosed: {
        if (_busy) {
            timeoutTimer.stop()
            _busy = false
            AuthController.cancelHandover()
        }
    }

    // 对话框被销毁时不一定走 onClosed（工厂销毁/窗口关闭）：同样要放弃在途请求，
    // 迟到的回包绝不能把值守身份换掉。
    Component.onDestruction: {
        if (receiverDialog._busy) {
            AuthController.cancelHandover()
        }
    }

    Timer {
        id:         timeoutTimer
        interval:   receiverDialog._timeoutMs
        repeat:     false
        onTriggered: {
            AuthController.cancelHandover()   // 迟到的回包必须作废
            receiverDialog._finishBusy()
            receiverDialog._restartRequired = true
            usernameField.enabled = false
            passwordField.enabled = false
            buttons = Dialog.Close            // 只留「关闭」；重试已无意义
            errorLabel.text = qsTr("交接班失败：后台长时间无响应。当前登录身份保持不变，但后台的交接状态可能已改变，请退出并重启 QGC 后重新登录。")
        }
    }

    Connections {
        target: AuthController
        function onHandoverCompleted(receiver) {
            receiverDialog._finishBusy()
            receiverDialog.close()
        }
        function onHandoverFailed(error) {
            receiverDialog._finishBusy()
            errorLabel.text = qsTr("交接失败：%1").arg(error)
        }
    }

    ColumnLayout {
        spacing: ScreenTools.defaultFontPixelHeight / 2

        QGCLabel {
            text:               qsTr("交班人：%1").arg(AuthController.currentUser)
            Layout.fillWidth:   true
        }

        // 值守范围提示（2026-12-04）：后台按交班人角色判定，前端只负责提前说清楚，
        // 判据与文案以后端为准（`handlers/auth.go` 的 Handover）。
        QGCLabel {
            Layout.fillWidth:   true
            wrapMode:           Text.WordWrap
            font.pointSize:     ScreenTools.smallFontPointSize
            color:              QGroundControl.globalPalette.warningText
            visible:            text !== ""
            text: {
                if (AuthController.roles.indexOf("SITE_ATC") >= 0)
                    return qsTr("仅可交接给场地与当前操作员完全相同的场地操作员。")
                if (AuthController.roles.indexOf("ROUTE_MONITOR") >= 0)
                    return qsTr("仅可交接给隶属同一航线组（持有相同航线包授权）的航线监控员。")
                return ""
            }
        }

        QGCLabel { text: qsTr("接收人用户名") }
        QGCTextField {
            id:                     usernameField
            Layout.fillWidth:       true
            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 30
            placeholderText:        qsTr("输入接收人用户名")
            inputMethodHints:       Qt.ImhNoPredictiveText
            enabled:                !receiverDialog._busy && !receiverDialog._restartRequired
        }

        QGCLabel { text: qsTr("接收人密码") }
        QGCTextField {
            id:                     passwordField
            Layout.fillWidth:       true
            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 30
            placeholderText:        qsTr("输入接收人密码")
            echoMode:               TextInput.Password
            inputMethodHints:       Qt.ImhNoPredictiveText
            enabled:                !receiverDialog._busy && !receiverDialog._restartRequired
            onAccepted:             receiverDialog._accept()
        }

        QGCLabel {
            id:                 errorLabel
            visible:            text !== ""
            Layout.fillWidth:   true
            color:              QGroundControl.globalPalette.warningText
            font.pointSize:     ScreenTools.smallFontPointSize
            wrapMode:           Text.WordWrap
        }
    }
}
