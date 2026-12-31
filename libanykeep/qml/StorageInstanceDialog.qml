pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as QuickDialogs

Dialog {
    id: dialog

    required property var storageModel
    property bool immediate: false
    property string detachId: ""
    property string detachName: ""
    readonly property bool disconnecting: detachId.length > 0
    readonly property bool reconnecting: typeBox.currentIndex >= 0 && Boolean(typeBox.model[typeBox.currentIndex].reconnect)
    readonly property bool needsDirectory: !disconnecting && Qt.platform.os !== "android"
                                           && typeBox.currentIndex >= 0 && typeBox.model[typeBox.currentIndex].local
    property url directory: ""

    modal: true
    anchors.centerIn: parent
    width: Math.min(420, parent.width - 24)
    title: disconnecting ? qsTr("Disconnect storage") : qsTr("Add storage")

    function add() {
        detachId = ""
        nameField.clear()
        directory = ""
        error.text = ""
        typeBox.model = storageModel.storageTypes()
        typeBox.currentIndex = 0
        open()
    }

    function detach(id, name) {
        detachId = id
        detachName = name
        error.text = ""
        open()
    }

    function submit() {
        error.text = disconnecting
                ? storageModel.detachInstance(detachId, immediate)
                : storageModel.addInstance(typeBox.model[typeBox.currentIndex].id, nameField.text, directory, immediate)
        if (!error.text)
            close()
    }

    contentItem: ColumnLayout {
        spacing: 8
        Label {
            Layout.fillWidth: true
            visible: dialog.disconnecting
            text: qsTr("Disconnect “%1”? Notes, files and account settings will be kept. You can reconnect from Add storage.").arg(dialog.detachName)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        ComboBox {
            id: typeBox
            model: []
            objectName: "storageType"
            visible: !dialog.disconnecting
            Layout.fillWidth: true
            textRole: "name"
            Accessible.name: qsTr("Storage type")
            onActivated: { dialog.directory = ""; nameField.clear() }
        }
        TextField {
            id: nameField
            objectName: "storageName"
            visible: !dialog.disconnecting
            Layout.fillWidth: true
            placeholderText: dialog.reconnecting ? qsTr("Name (optional)")
                             : dialog.needsDirectory ? qsTr("Name (defaults to folder name)") : qsTr("Storage name")
            maximumLength: 100
        }
        Button {
            Layout.fillWidth: true
            visible: dialog.needsDirectory
            text: qsTr("Choose folder…")
            onClicked: picker.open()
        }
        Label {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            visible: dialog.needsDirectory && dialog.directory.toString().length > 0
            text: decodeURIComponent(dialog.directory.toString())
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
        }
        Label {
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            visible: !dialog.disconnecting && typeBox.currentIndex >= 0 && !dialog.reconnecting && !typeBox.model[typeBox.currentIndex].local
            text: dialog.immediate ? qsTr("Tap the new storage to configure the account.")
                                   : qsTr("Save settings, then configure the account using the new storage’s settings button.")
            wrapMode: Text.WordWrap
        }
        Label {
            id: error
            Layout.fillWidth: true
            Layout.preferredWidth: 0
            visible: text.length > 0
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
    }
    footer: DialogButtonBox {
        Button {
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        Button {
            text: dialog.disconnecting ? qsTr("Disconnect") : dialog.reconnecting ? qsTr("Reconnect") : qsTr("Add")
            enabled: dialog.disconnecting || dialog.reconnecting || (typeBox.currentIndex >= 0
                     && (dialog.needsDirectory ? dialog.directory.toString().length > 0 : nameField.text.trim().length > 0))
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: dialog.submit()
        }
    }
    QuickDialogs.FolderDialog {
        id: picker
        onAccepted: dialog.directory = selectedFolder
    }
}
