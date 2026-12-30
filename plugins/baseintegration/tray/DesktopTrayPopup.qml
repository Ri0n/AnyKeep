import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

Rectangle {
    id: root
    SystemPalette { id: systemPalette }
    color: systemPalette.window
    border.color: systemPalette.mid
    implicitWidth: 320
    implicitHeight: trayContextOnly ? actions.implicitHeight + 16
                                    : Math.min(Screen.desktopAvailableHeight - 20,
                                               Math.max(1, Math.min(trayVisibleRows, notes.count)) * rowHeight + 108)
    width: implicitWidth
    height: implicitHeight
    property int rowHeight: Math.max(32, Math.ceil(fontMetrics.height + 12))
    FontMetrics { id: fontMetrics }

    function trigger(action) {
        trayPopup.close()
        action.trigger()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 4
        visible: !trayContextOnly

        TextField {
            id: filter
            objectName: "traySearchField"
            Layout.fillWidth: true
            placeholderText: qsTr("Search notes")
            text: trayNotesModel.query
            onTextEdited: trayNotesModel.query = text
            rightPadding: clearButton.visible ? clearButton.width + 4 : leftPadding
            ToolButton {
                id: clearButton
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                visible: filter.text.length > 0
                text: "×"
                Accessible.name: qsTr("Clear search")
                onClicked: {
                    trayNotesModel.query = ""
                    filter.forceActiveFocus()
                }
            }
            Component.onCompleted: forceActiveFocus()
            Keys.onReturnPressed: trayNotesModel.openNote(notes.currentIndex)
            Keys.onDownPressed: {
                notes.forceActiveFocus()
                notes.currentIndex = Math.max(0, notes.currentIndex)
            }
        }

        CheckBox {
            Layout.fillWidth: true
            objectName: "traySearchInText"
            visible: filter.text.trim().length !== 0
            text: qsTr("Search in text")
            checked: trayNotesModel.searchInText
            onToggled: trayNotesModel.searchInText = checked
        }

        ListView {
            id: notes
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: trayNotesModel
            onCountChanged: if (currentIndex < 0 && count > 0) currentIndex = 0
            keyNavigationEnabled: true
            ScrollBar.vertical: ScrollBar {}
            delegate: ItemDelegate {
                required property int index
                required property string title
                required property bool pendingDraft
                required property string iconSource
                width: ListView.view.width
                height: root.rowHeight
                highlighted: ListView.isCurrentItem
                text: title
                icon.source: iconSource
                icon.width: 20
                icon.height: 20
                icon.color: "transparent"
                palette.buttonText: pendingDraft ? systemPalette.mid : systemPalette.buttonText
                onClicked: trayNotesModel.openNote(index)
                Keys.onReturnPressed: trayNotesModel.openNote(index)
            }
            Keys.onReturnPressed: trayNotesModel.openNote(currentIndex)
        }
        Label {
            Layout.fillWidth: true
            visible: notes.count === 0
            text: filter.text.trim().length ? qsTr("No notes match the search") : qsTr("No notes yet")
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
        }
        Button {
            Layout.fillWidth: true
            text: qsTr("New")
            onClicked: root.trigger(trayNewAction)
        }
    }

    ColumnLayout {
        id: actions
        anchors.fill: parent
        anchors.margins: 8
        visible: trayContextOnly
        Label {
            Layout.fillWidth: true
            visible: trayStatusAction.visible
            text: trayStatusAction.text
            wrapMode: Text.WordWrap
            enabled: false
        }
        Repeater {
            model: [trayNewAction, trayManagerAction, trayOptionsAction, trayAboutAction, trayQuitAction]
            Button {
                required property var modelData
                Layout.fillWidth: true
                text: modelData.text
                onClicked: root.trigger(modelData)
            }
        }
    }

    Shortcut {
        sequence: "Escape"
        onActivated: trayPopup.close()
    }
}
