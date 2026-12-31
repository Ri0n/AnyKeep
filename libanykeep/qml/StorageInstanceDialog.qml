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
    readonly property bool reconnecting: !!selectedType && !!selectedType.reconnect
    readonly property bool needsDirectory: !disconnecting && !editing && Qt.platform.os !== "android"
                                           && !!selectedType && !!selectedType.local
    property url directory: ""
    property var setup: null
    property string editingId: ""
    readonly property bool editing: editingId.length > 0
    readonly property var selectedType: typeBox.currentIndex >= 0 ? typeBox.model[typeBox.currentIndex] : null

    onSelectedTypeChanged: {
        if (visible && !editing && !disconnecting)
            selectType()
    }

    function selectType() {
        directory = ""
        nameField.clear()
        error.text = ""
        setup = null
        if (selectedType && !selectedType.local && !selectedType.reconnect)
            setup = storageModel.beginSetup(selectedType.id)
        else
            storageModel.cancelSetup()
    }

    function configurePending(id) {
        const controller = storageModel.pendingSetup(id)
        if (!controller)
            return false
        editingId = id
        detachId = ""
        error.text = ""
        setup = controller
        open()
        return true
    }

    onClosed: {
        if (setup && editing)
            setup.reset()
        setup = null
        editingId = ""
        if (storageModel)
            storageModel.cancelSetup()
    }

    modal: true
    anchors.centerIn: parent
    width: Math.min(setup ? 540 : 420, parent.width - 24)
    height: Math.min(implicitHeight, parent.height - 24)
    title: editing ? qsTr("Storage settings") : disconnecting ? qsTr("Remove storage from list") : qsTr("Add storage")

    function add() {
        detachId = ""
        typeBox.model = storageModel.storageTypes()
        typeBox.currentIndex = typeBox.count ? 0 : -1
        selectType()
        open()
    }

    function detach(id, name) {
        detachId = id
        detachName = name
        error.text = ""
        open()
    }

    function submit() {
        if (editing) {
            if (setup.apply())
                close()
            else
                error.text = setup.errorString
            return
        }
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
            text: qsTr("Remove “%1” from the list? Notes, files and account settings will be kept. You can reconnect from Add storage.").arg(dialog.detachName)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
        }
        ComboBox {
            id: typeBox
            model: []
            objectName: "storageType"
            visible: !dialog.disconnecting && !dialog.editing
            Layout.fillWidth: true
            textRole: "name"
            contentItem: RowLayout {
                spacing: 8
                Image {
                    objectName: "selectedStorageIcon"
                    source: dialog.selectedType ? dialog.selectedType.iconSource || "" : ""
                    sourceSize: Qt.size(22, 22)
                    Layout.preferredWidth: 22
                    Layout.preferredHeight: 22
                    fillMode: Image.PreserveAspectFit
                }
                Label {
                    Layout.fillWidth: true
                    text: typeBox.displayText
                    textFormat: Text.PlainText
                    elide: Text.ElideRight
                    color: typeBox.palette.buttonText
                }
            }
            delegate: ItemDelegate {
                required property int index
                required property var modelData
                width: typeBox.width
                text: modelData.name
                icon.source: modelData.iconSource || ""
                icon.color: "transparent"
                icon.width: 22
                icon.height: 22
                highlighted: typeBox.highlightedIndex === index
            }
            Accessible.name: qsTr("Storage type")
        }
        TextField {
            id: nameField
            objectName: "storageName"
            visible: !dialog.disconnecting && !dialog.editing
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
        Loader {
            id: accountForm
            objectName: "storageAccountForm"
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.preferredHeight: item ? Math.min(420, item.contentHeight) : 0
            visible: !!dialog.setup
            property var formController: dialog.setup
            onFormControllerChanged: {
                source = ""
                if (formController)
                    setSource("qrc:/qml/SettingsForm.qml", { controller: formController })
            }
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
            objectName: "submitStorage"
            text: dialog.editing ? qsTr("Save") : dialog.disconnecting ? qsTr("Remove from list")
                                 : dialog.reconnecting ? qsTr("Reconnect") : qsTr("Add")
            enabled: dialog.editing || dialog.disconnecting || dialog.reconnecting || (typeBox.currentIndex >= 0
                     && (!dialog.setup || accountForm.status === Loader.Ready)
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
