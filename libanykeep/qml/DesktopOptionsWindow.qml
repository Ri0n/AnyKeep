import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Dialogs as QuickDialogs

ApplicationWindow {
    id: window

    required property var controller
    readonly property bool recoveryMode: controller.recoveryMessage.length > 0

    objectName: "desktopOptionsWindow"
    title: recoveryMode ? qsTranslate("AnyKeep::Main", "Initialization Error")
                        : qsTranslate("OptionsDlg", "AnyKeep Options")
    readonly property int contentMargin: 12
    minimumWidth: Math.ceil((contentLoader.item ? contentLoader.item.Layout.minimumWidth : 0)
                            + 2 * contentMargin)
    minimumHeight: Math.ceil((contentLoader.item ? contentLoader.item.Layout.minimumHeight : 0)
                             + 2 * contentMargin)
    // Prefer the natural size of the largest page, but keep the preferred
    // geometry within the desktop work area when the minimum size fits.
    readonly property int preferredWidth: Math.ceil((contentLoader.item ? contentLoader.item.implicitWidth : 0)
                                                     + 2 * contentMargin)
    readonly property int preferredHeight: Math.ceil((contentLoader.item ? contentLoader.item.implicitHeight : 0)
                                                      + 2 * contentMargin)
    width: Math.max(minimumWidth, Screen.desktopAvailableWidth > 0
                   ? Math.min(preferredWidth, Screen.desktopAvailableWidth) : preferredWidth)
    height: Math.max(minimumHeight, Screen.desktopAvailableHeight > 0
                    ? Math.min(preferredHeight, Screen.desktopAvailableHeight) : preferredHeight)
    onClosing: controller.cancel()

    Loader {
        id: contentLoader
        anchors.fill: parent
        anchors.margins: window.contentMargin
        sourceComponent: window.recoveryMode ? recoveryContent : optionsContent
    }

    Component {
        id: pluginPage

        ColumnLayout {
            spacing: 8

            AnimatedSettingsList {
                objectName: "animatedPluginsView"
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: implicitWidth
                Layout.minimumHeight: 2 * rowHeight
                pluginMode: true
                reorderModel: window.controller.pluginModel
                pluginIconProviderPrefix: "image://anykeep-plugin-icon/"
                onConfigureRequested: itemId => window.controller.configurePlugin(itemId)
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: implicitWidth
                Layout.minimumHeight: implicitHeight
                spacing: 8
                Label {
                    text: qsTranslate("OptionsPlugins", "Legend:")
                }
                Repeater {
                    model: [
                        { label: qsTranslate("OptionsPlugins", "Enabled"), state: Qt.Checked },
                        { label: qsTranslate("OptionsPlugins", "Disabled"), state: Qt.Unchecked },
                        { label: qsTranslate("OptionsPlugins", "Auto"), state: Qt.PartiallyChecked }
                    ]
                    delegate: CheckBox {
                        required property var modelData
                        checkState: modelData.state
                        text: modelData.label
                        focusPolicy: Qt.NoFocus
                        // A legend, not interactive controls.
                        nextCheckState: function() { return checkState }
                        tristate: true
                    }
                }
                Item { Layout.fillWidth: true }
            }
        }
    }

    Component {
        id: recoveryContent

        ColumnLayout {
            Label {
                Layout.fillWidth: true
                text: window.controller.recoveryMessage
                Layout.minimumHeight: implicitHeight
                Layout.preferredWidth: 0
                wrapMode: Text.WordWrap
            }
            Loader {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumWidth: item ? item.Layout.minimumWidth : 0
                Layout.minimumHeight: item ? item.Layout.minimumHeight : 0
                sourceComponent: pluginPage
            }
            Button {
                Layout.alignment: Qt.AlignRight
                Layout.minimumHeight: implicitHeight
                text: qsTr("Close")
                onClicked: window.close()
            }
        }
    }

    Component {
        id: optionsContent

        ColumnLayout {
            spacing: 10

            function acceptOptions() {
                if (!rulesPage.saveCurrent()) {
                    tabs.currentIndex = tabs.count - 1
                    return
                }
                const failed = window.controller.apply()
                if (failed === "storage-priority") {
                    tabs.currentIndex = 3
                    return
                }
                if (failed.length > 0) {
                    tabs.currentIndex = 1
                    for (let i = 0; i < shortcutFields.count; ++i) {
                        const field = shortcutFields.itemAt(i)
                        if (field.modelData.option === failed) {
                            field.focusRecorder()
                            break
                        }
                    }
                    return
                }
                window.close()
            }

            id: options
            objectName: "desktopOptionsContent"

            TabBar {
                id: tabs
                objectName: "optionsTabs"
                Layout.fillWidth: true
                Layout.minimumWidth: implicitWidth
                Layout.minimumHeight: implicitHeight
                TabButton { text: qsTranslate("OptionsDlg", "General") }
                TabButton { text: qsTranslate("OptionsDlg", "Shortcuts") }
                TabButton { text: qsTranslate("OptionsDlg", "Plugins") }
                TabButton { text: qsTranslate("OptionsDlg", "Storage Priority") }
                TabButton { text: qsTranslate("AnyKeep::OptionsDlg", "Media storage") }
                TabButton { text: qsTranslate("AnyKeep::OptionsDlg", "Rules") }
            }

            StackLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                currentIndex: tabs.currentIndex

                ColumnLayout {
                    objectName: "generalOptionsPage"
                    Layout.minimumWidth: implicitWidth
                    Layout.minimumHeight: implicitHeight
                    spacing: 10

                    CheckBox {
                        text: qsTranslate("OptionsDlg", "Confirm permanent deletion")
                        checked: window.controller.askOnDelete
                        onToggled: window.controller.askOnDelete = checked
                    }
                    CheckBox {
                        visible: window.controller.showAutostart
                        text: qsTranslate("OptionsDlg", "Start with system")
                        checked: window.controller.autostart
                        onToggled: window.controller.autostart = checked
                    }

                    GridLayout {
                        Layout.fillWidth: true
                        columns: 2
                        columnSpacing: 12
                        rowSpacing: 8

                        Label { text: qsTranslate("OptionsDlg", "Title highlight color") }
                        Button {
                            id: titleColorButton
                            objectName: "titleColorButton"
                            text: qsTr("Choose color")
                            Accessible.name: qsTranslate("OptionsDlg", "Title highlight color")
                            contentItem: RowLayout {
                                Rectangle {
                                    Layout.preferredWidth: 24
                                    Layout.preferredHeight: 18
                                    color: titleColorButton.palette.text
                                    border.color: titleColorButton.palette.mid
                                    Rectangle {
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        color: window.controller.titleColor
                                    }
                                }
                                Label { text: titleColorButton.text }
                            }
                            onClicked: {
                                colorDialog.selectedColor = window.controller.titleColor
                                colorDialog.open()
                            }
                        }

                        Label { text: qsTranslate("OptionsDlg", "Visible note rows in the tray menu") }
                        SpinBox {
                            objectName: "menuNotesAmount"
                            from: 0
                            to: 99
                            editable: true
                            value: window.controller.menuNotesAmount
                            onValueModified: window.controller.menuNotesAmount = value
                        }

                        Label { text: qsTranslate("OptionsDlg", "Default font") }
                        RowLayout {
                            Layout.fillWidth: true
                            ComboBox {
                                objectName: "editorFontFamily"
                                Layout.fillWidth: true
                                Layout.minimumWidth: 100
                                Layout.preferredWidth: 12 * font.pixelSize
                                model: window.controller.fontFamilies
                                currentIndex: find(window.controller.editorFont.family)
                                displayText: window.controller.editorFont.family
                                onActivated: window.controller.setFontFamily(currentText)
                            }
                            Button {
                                text: qsTr("Advanced…")
                                onClicked: {
                                    fontDialog.selectedFont = window.controller.editorFont
                                    fontDialog.open()
                                }
                            }
                        }

                        Label { text: qsTranslate("OptionsDlg", "Size") }
                        RowLayout {
                            Layout.fillWidth: true
                            SpinBox {
                                id: fontSize
                                objectName: "editorFontSize"
                                readonly property bool pixels: window.controller.editorFont.pixelSize > 0
                                readonly property int factor: pixels ? 1 : 10
                                readonly property real sizeValue: pixels ? window.controller.editorFont.pixelSize
                                                                        : window.controller.editorFont.pointSize
                                from: factor
                                to: Math.max(99 * factor, Math.round(sizeValue * factor))
                                value: Math.round(sizeValue * factor)
                                editable: true
                                stepSize: factor
                                textFromValue: function(value, locale) {
                                    return Number(value / factor).toLocaleString(locale, "f", pixels ? 0 : 1)
                                }
                                valueFromText: function(text, locale) {
                                    return Math.round(Number.fromLocaleString(locale, text) * factor)
                                }
                                validator: DoubleValidator {
                                    bottom: fontSize.from / fontSize.factor
                                    top: fontSize.to / fontSize.factor
                                    decimals: fontSize.pixels ? 0 : 1
                                    notation: DoubleValidator.StandardNotation
                                }
                                onValueModified: window.controller.setFontSize(value / factor)
                            }
                            Label { text: fontSize.pixels ? "px" : "pt" }
                            Slider {
                                Layout.fillWidth: true
                                from: 8
                                to: 30
                                stepSize: fontSize.pixels ? 1 : 0.5
                                value: fontSize.sizeValue
                                onMoved: window.controller.setFontSize(value)
                                Accessible.name: qsTranslate("OptionsDlg", "Size")
                            }
                        }
                    }

                    GroupBox {
                        Layout.fillWidth: true
                        title: qsTranslate("OptionsDlg", "Updates")
                        visible: window.controller.showUpdates

                        ColumnLayout {
                            anchors.fill: parent
                            CheckBox {
                                text: qsTranslate("OptionsDlg", "Automatically check for updates")
                                enabled: !!window.controller.updates && window.controller.updates.supported
                                checked: window.controller.automaticUpdates
                                onToggled: window.controller.automaticUpdates = checked
                            }
                            Button {
                                text: qsTranslate("OptionsDlg", "Check for updates")
                                enabled: !!window.controller.updates && window.controller.updates.supported
                                         && !window.controller.updates.busy && !window.controller.updates.updateReady
                                onClicked: window.controller.checkForUpdates()
                            }
                            Label {
                                Layout.fillWidth: true
                                Layout.preferredWidth: 0
                                text: window.controller.updates ? window.controller.updates.statusText : ""
                                visible: text.length > 0
                                wrapMode: Text.WordWrap
                            }
                        }
                    }

                    Item { Layout.fillHeight: true }
                }

                ScrollView {
                    id: shortcutsScroll
                    objectName: "shortcutsOptionsPage"
                    Layout.minimumWidth: shortcutContent.implicitWidth + shortcutsBar.implicitWidth
                    Layout.preferredWidth: Layout.minimumWidth
                    Layout.minimumHeight: 3 * tabs.implicitHeight
                    Layout.preferredHeight: 6 * tabs.implicitHeight
                    clip: true
                    contentWidth: availableWidth
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
                    ScrollBar.vertical: ScrollBar { id: shortcutsBar }

                    ColumnLayout {
                        id: shortcutContent
                        width: shortcutsScroll.availableWidth
                        Repeater {
                            id: shortcutFields
                            model: window.controller.shortcuts
                            delegate: ColumnLayout {
                                id: field
                                required property var modelData
                                Layout.fillWidth: true

                                function focusRecorder() {
                                    recorder.forceActiveFocus()
                                    modelData.setCapturing(recorder.captureActive)
                                }

                                Label { text: field.modelData.name }
                                TextField {
                                    id: recorder
                                    objectName: "shortcut-" + field.modelData.option
                                    Layout.fillWidth: true
                                    readonly property bool captureActive: activeFocus && visible && window.active
                                    text: field.modelData.text
                                    placeholderText: qsTr("Press a key combination")
                                    readOnly: true
                                    selectByMouse: false
                                    Accessible.name: field.modelData.name
                                    onCaptureActiveChanged: field.modelData.setCapturing(captureActive)
                                    Keys.priority: Keys.BeforeItem
                                    Keys.onShortcutOverride: event => {
                                        event.accepted = event.key !== Qt.Key_Tab && event.key !== Qt.Key_Backtab
                                    }
                                    Keys.onPressed: event => {
                                        if (captureActive)
                                            event.accepted = field.modelData.recordKey(event.key, event.modifiers)
                                    }
                                }

                                Label {
                                    objectName: "shortcut-error-" + field.modelData.option
                                    Layout.fillWidth: true
                                    text: field.modelData.error
                                    visible: text.length > 0
                                    font.bold: true
                                    Layout.preferredWidth: 0
                                    wrapMode: Text.WordWrap
                                }
                            }
                        }
                    }
                }

                Loader {
                    Layout.minimumWidth: item ? item.Layout.minimumWidth : 0
                    Layout.minimumHeight: item ? item.Layout.minimumHeight : 0
                    sourceComponent: pluginPage
                }

                ColumnLayout {
                    Layout.minimumWidth: implicitWidth
                    Layout.minimumHeight: storageList.Layout.minimumHeight + spacing + addStorage.implicitHeight
                    AnimatedSettingsList {
                        id: storageList
                        objectName: "animatedStoragePriorityView"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        Layout.minimumWidth: implicitWidth
                        Layout.minimumHeight: 2 * rowHeight
                        reorderModel: window.controller.priorityModel
                        pluginMode: false
                        onConfigureRequested: itemId => {
                            if (!instanceDialog.configurePending(itemId))
                                window.controller.configureStorage(itemId)
                        }
                        onDetachRequested: (itemId, name) => instanceDialog.detach(itemId, name)
                    }
                    Button {
                        id: addStorage
                        objectName: "addStorage"
                        text: qsTr("Add storage…")
                        onClicked: instanceDialog.add()
                    }
                }

                MediaStorageSettings {
                    objectName: "mediaStorageSettings"
                    Layout.minimumWidth: implicitWidth
                    Layout.minimumHeight: implicitHeight
                    cleanup: window.controller.mediaCleanup
                    scheduler: window.controller.mediaScheduler
                    workspace: window.controller.mediaWorkspace
                    fileActions: window.controller.mediaFileActions
                    onOpenOwnerNoteRequested: (storageId, noteId) => window.controller.openOwnerNote(storageId, noteId)
                }

                RulesPage {
                    id: rulesPage
                    objectName: "rulesView"
                    ruleModel: window.controller.rulesModel
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: implicitWidth
                Layout.minimumHeight: implicitHeight
                Item { Layout.fillWidth: true }
                Button {
                    objectName: "cancelOptionsButton"
                    text: qsTr("Cancel")
                    onClicked: window.close()
                }
                Button {
                    objectName: "acceptOptionsButton"
                    text: qsTr("OK")
                    onClicked: options.acceptOptions()
                }
            }
        }
    }

    StorageInstanceDialog {
        id: instanceDialog
        storageModel: window.recoveryMode ? null : window.controller.priorityModel
    }

    QuickDialogs.FontDialog {
        id: fontDialog
        onAccepted: window.controller.editorFont = selectedFont
    }

    QuickDialogs.ColorDialog {
        id: colorDialog
        options: QuickDialogs.ColorDialog.ShowAlphaChannel
        onAccepted: window.controller.titleColor = selectedColor
    }

    Dialog {
        id: errorDialog
        anchors.centerIn: parent
        width: Math.min(window.width - 24, 440)
        modal: true
        title: qsTr("Error")
        standardButtons: Dialog.Ok
        contentItem: Label {
            id: errorMessage
            wrapMode: Text.WordWrap
        }
    }

    Connections {
        target: window.controller
        function onOperationFailed(message) {
            errorMessage.text = message
            errorDialog.open()
        }
    }
}
