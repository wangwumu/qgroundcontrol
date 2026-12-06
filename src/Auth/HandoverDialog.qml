pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

import QGroundControl
import QGroundControl.Controls

/// 交接班第一步：验证**当前操作员**密码。
/// 通过后关闭本框，由 mainWindow 打开接收人凭据对话框（HandoverReceiverDialog）。
///
/// 请求在途期间禁用「确定/取消」与 Esc/点外关闭，并启动超时（15s）：
/// 后台崩溃或网络异常时不能把 QGC 永久卡在这个对话框里。
/// 超时后放弃在途请求（`cancelVerifyCurrentPassword`），迟到的回包不得再生效；
/// 本步只验证口令、不改会话，因此超时保持原登录身份并允许重试。
QGCPopupDialog {
    id:                     handoverDialog
    title:                  qsTr("交接班")
    buttons:                Dialog.Ok | Dialog.Cancel
    acceptButtonEnabled:    passwordField.text !== "" && !_busy
    rejectButtonEnabled:    !_busy

    property bool _busy: false

    readonly property int _timeoutMs: 15000

    function _finishBusy() {
        _busy = false
        timeoutTimer.stop()
        closePolicy = Popup.NoAutoClose | Popup.CloseOnEscape
    }

    onAccepted: {
        handoverDialog.preventClose = true   // 等后台验证结果，不立即关闭
        errorLabel.text = ""
        _busy = true
        // 忙态期间 Esc / 点背景都不许关闭（setupDialogButtons 打开时给了 CloseOnEscape）。
        closePolicy = Popup.NoAutoClose
        timeoutTimer.start()
        AuthController.verifyCurrentPassword(passwordField.text)
    }

    // 任何路径关闭对话框（父对象销毁等）都要放弃在途请求，避免迟到的成功回包
    // 在用户已经离开这个框之后又打开接收人对话框。
    onClosed: {
        if (_busy) {
            timeoutTimer.stop()
            _busy = false
            AuthController.cancelVerifyCurrentPassword()
        }
    }

    // 对话框被销毁时不一定走 onClosed（工厂销毁/窗口关闭）：同样要放弃在途请求。
    Component.onDestruction: {
        if (handoverDialog._busy) {
            AuthController.cancelVerifyCurrentPassword()
        }
    }

    Timer {
        id:         timeoutTimer
        interval:   handoverDialog._timeoutMs
        repeat:     false
        onTriggered: {
            AuthController.cancelVerifyCurrentPassword()
            handoverDialog._finishBusy()
            errorLabel.text = qsTr("验证超时：后台长时间无响应。当前登录身份未改变，请检查网络后重试。")
        }
    }

    Connections {
        target: AuthController
        function onCurrentPasswordVerified() {
            handoverDialog._finishBusy()
            handoverDialog.close()
            mainWindow.openHandoverReceiverDialog()
        }
        function onCurrentPasswordVerifyFailed(error) {
            handoverDialog._finishBusy()
            errorLabel.text = qsTr("验证失败：%1").arg(error)
        }
    }

    ColumnLayout {
        spacing: ScreenTools.defaultFontPixelHeight / 2

        QGCLabel {
            text:               qsTr("当前用户：%1").arg(AuthController.currentUser)
            Layout.fillWidth:   true
        }

        QGCLabel { text: qsTr("请输入当前操作员密码") }
        QGCTextField {
            id:                     passwordField
            Layout.fillWidth:       true
            Layout.preferredWidth:  ScreenTools.defaultFontPixelWidth * 30
            placeholderText:        qsTr("当前操作员密码")
            echoMode:               TextInput.Password
            inputMethodHints:       Qt.ImhNoPredictiveText
            enabled:                !handoverDialog._busy
            onAccepted:             handoverDialog._accept()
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
