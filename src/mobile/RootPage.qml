import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Page {
    id: root

    signal openSettings()

    readonly property int headerButtonSize: 44
    readonly property bool shareMode: mobileApp.sharePending
    readonly property bool canHandleBack: notesPage.canHandleBack

    function handleBack() {
        return notesPage.handleBack()
    }

    header: ToolBar {
        background: Rectangle { color: palette.window }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 14
            anchors.rightMargin: 14
            spacing: 0

            ToolButton {
                id: shareBackButton
                objectName: "shareCancelButton"
                Layout.preferredWidth: root.headerButtonSize
                Layout.preferredHeight: root.headerButtonSize
                visible: root.shareMode
                enabled: visible && mobileApp.shareCanCancel
                padding: 0
                text: qsTr("‹")
                font.pixelSize: 27
                Accessible.name: qsTr("Cancel sharing")
                onClicked: {
                    if (mobileApp.shareCanCancel)
                        mobileApp.cancelPendingShare()
                }
            }

            Item {
                visible: !root.shareMode
                Layout.preferredWidth: root.headerButtonSize
            }

            Label {
                Layout.fillWidth: true
                text: root.shareMode ? qsTr("Attach to note") : qsTr("Notes")
                horizontalAlignment: Text.AlignHCenter
                font.pixelSize: 20
                font.bold: true
            }

            ToolButton {
                id: settingsButton
                objectName: "androidSettingsButton"
                visible: !root.shareMode
                Layout.preferredWidth: root.headerButtonSize
                Layout.preferredHeight: root.headerButtonSize
                padding: 0
                display: AbstractButton.IconOnly
                contentItem: ThemedIcon {
                    themeName: "__bundled__"
                    fallbackName: "preferences-system-symbolic.svg"
                    recolorFallback: true
                    fallbackTintMode: String(settingsButton.palette.buttonText)
                    pixelSize: 22
                }
                Accessible.name: qsTr("Settings")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                onClicked: root.openSettings()
            }

            Item {
                visible: root.shareMode
                Layout.preferredWidth: root.headerButtonSize
            }
        }
    }

    NotesPage {
        id: notesPage
        anchors.fill: parent
    }
}
