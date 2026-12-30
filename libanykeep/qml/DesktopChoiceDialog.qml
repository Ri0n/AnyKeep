import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

Window {
    id: root
    objectName: "desktopChoiceDialog"
    required property string message
    required property var choices
    property int defaultChoice: -1
    flags: Qt.Dialog
    color: systemPalette.window
    SystemPalette { id: systemPalette }
    width: Math.min(540, Screen.desktopAvailableWidth - 40)
    height: Math.min(content.implicitHeight + 32, Screen.desktopAvailableHeight - 40)
    minimumWidth: Math.min(320, width)
    onClosing: desktopDialogRequest.completeChoice(-1)

    ColumnLayout {
        id: content
        anchors.fill: parent
        anchors.margins: 16
        spacing: 16
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.preferredHeight: messageLabel.implicitHeight
            clip: true
            contentWidth: availableWidth
            Label {
                id: messageLabel
                width: parent.width
                text: root.message
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
            }
        }
        ColumnLayout {
            Layout.fillWidth: true
            Repeater {
                model: root.choices
                Button {
                    objectName: "desktopChoiceButton-" + index
                    Layout.fillWidth: true
                    text: modelData
                    focus: index === root.defaultChoice
                    onClicked: desktopDialogRequest.completeChoice(index)
                    Keys.onReturnPressed: desktopDialogRequest.completeChoice(index)
                    Keys.onEscapePressed: desktopDialogRequest.completeChoice(-1)
                }
            }
        }
    }
    Shortcut {
        sequence: "Escape"
        onActivated: desktopDialogRequest.completeChoice(-1)
    }
}
