import QtQuick
import AnyKeep.Editor 1.0
import QtQuick.Controls
import QtQuick.Layouts
import "../shared" as Shared

ToolBar {
    id: root

    // Keep the command surface visually separate from the document (Base)
    // and aligned with the surrounding window chrome.
    background: Rectangle {
        color: root.palette.window
    }

    required property var editorBackend
    required property var blockEditor
    property var platformBackend: null
    property var folderWorkspace: null
    property bool compact: false
    property bool showBackButton: false
    property bool showDeleteButton: false
    property bool showMobileActions: false
    property bool showDesktopActions: false
    property bool microphoneVisible: false
    property bool microphoneBusy: false
    property bool microphoneRecording: false
    property bool microphoneHoldToRecord: false
    property bool microphoneModeSwitchVisible: false
    property int microphoneMode: 0
    property bool shortcutVisible: false
    property bool pinActionsVisible: false
    property bool pinVisible: false
    property bool alwaysOnTop: false

    signal backRequested()
    signal deleteRequested()
    signal findRequested()
    signal shareRequested()
    signal exportRequested()
    signal printRequested()
    signal pinRequested()
    signal alwaysOnTopRequested(bool enabled)
    signal microphoneRequested()
    signal microphoneReleased()
    signal microphoneModeRequested(int mode)
    signal addToHomeScreenRequested()


    EditorActionControllerImpl {
        id: actions
        editorBackend: root.editorBackend
        blockEditor: root.blockEditor
        platformBackend: root.platformBackend
    }

    Dialog {
        id: shortcutHelp
        title: qsTr("Keyboard shortcuts")
        modal: true
        standardButtons: Dialog.Close
        anchors.centerIn: Overlay.overlay
        width: Math.min(560, Overlay.overlay ? Overlay.overlay.width - 32 : 560)
        height: Math.min(620, Overlay.overlay ? Overlay.overlay.height - 32 : 620)

        contentItem: ScrollView {
            id: shortcutHelpScroll
            clip: true
            leftPadding: 16
            rightPadding: 16
            topPadding: 12
            bottomPadding: 12

            ColumnLayout {
                width: shortcutHelpScroll.availableWidth
                spacing: 6

                Label { text: qsTr("Editing"); font.bold: true; font.pointSize: root.font.pointSize + 1 }
                Label { text: qsTr("Undo") + "    Ctrl+Z" }
                Label { text: qsTr("Redo") + "    Ctrl+Shift+Z / Ctrl+Y" }
                Label { text: qsTr("Find in note") + "    Ctrl+F" }
                Label { text: qsTr("Select all") + "    Ctrl+A" }
                Label { text: qsTr("Copy / Cut / Paste") + "    Ctrl+C / Ctrl+X / Ctrl+V" }

                Item { Layout.preferredHeight: 6 }
                Label { text: qsTr("Inline formatting"); font.bold: true; font.pointSize: root.font.pointSize + 1 }
                Label { text: qsTr("Bold") + "    Ctrl+B" }
                Label { text: qsTr("Italic") + "    Ctrl+I" }
                Label { text: qsTr("Underline") + "    Ctrl+U" }
                Label { text: qsTr("Strikethrough") + "    Ctrl+Shift+S" }
                Label { text: qsTr("Inline code") + "    Ctrl+`" }
                Label { text: qsTr("Link") + "    Ctrl+K" }

                Item { Layout.preferredHeight: 6 }
                Label { text: qsTr("Paragraphs and blocks"); font.bold: true; font.pointSize: root.font.pointSize + 1 }
                Label { text: qsTr("Normal paragraph") + "    Ctrl+0" }
                Label { text: qsTr("Heading 1…6") + "    Ctrl+1…6" }

                Item { Layout.preferredHeight: 6 }
                Label { text: qsTr("Lists"); font.bold: true; font.pointSize: root.font.pointSize + 1 }
                Label { text: qsTr("Numbered list") + "    Ctrl+Shift+7" }
                Label { text: qsTr("Bullet list") + "    Ctrl+Shift+8" }
                Label { text: qsTr("Task list") + "    Ctrl+Shift+9" }
                Label { text: qsTr("Indent / outdent list item") + "    Tab / Shift+Tab" }

                Item { Layout.preferredHeight: 6 }
                Label { text: qsTr("Code blocks"); font.bold: true; font.pointSize: root.font.pointSize + 1 }
                Label { text: qsTr("Indent / outdent") + "    Tab / Shift+Tab" }
            }
        }
    }

    readonly property int bulletListType: NoteBlockType.BulletList
    readonly property int taskListType: NoteBlockType.CheckList
    readonly property int numberedListType: NoteBlockType.NumberedList

    function runMarkdownCommand(kind, command) { return actions.runMarkdownCommand(kind, command) }
    function insertList(type) { return actions.insertList(type) }
    property var listCommandTarget: null
    property bool listCommandTargetPrepared: false

    function captureListCommandTarget() {
        listCommandTarget = root.blockEditor ? root.blockEditor.captureListConversionTarget() : null
        listCommandTargetPrepared = true
    }

    function insertCapturedList(type) {
        listCommandTargetPrepared = false
        return actions.insertListAtTarget(type, listCommandTarget)
    }
    function insertCodeBlock() { return actions.insertCodeBlock() }
    function insertTable() { return actions.insertTable() }
    function insertBlockQuote() { return actions.insertBlockQuote() }
    function insertMedia() { return actions.insertMedia() }
    function copyDocument() { return actions.copyDocument() }
    function checkSpellingInNote() {
        if (!root.platformBackend
                || typeof root.platformBackend.checkSpellingInAllDocuments !== "function")
            return
        root.platformBackend.checkSpellingInAllDocuments()
    }

    function assignCurrentNoteFolder(folderId) {
        if (!root.folderWorkspace || !root.editorBackend || !root.blockEditor)
            return false
        // A pending TextArea edit is not necessarily reflected in the C++
        // backend yet.  Flush it before the workspace decides whether the
        // assignment is metadata-only or needs to travel with a dirty draft.
        root.blockEditor.flushPendingEditorChanges()
        return root.folderWorkspace.assignCurrentNoteFolder(folderId)
    }

    function setMarkdownMode(markdown) { actions.setMarkdownMode(markdown) }
    function toggleMarkdownMode() { actions.toggleMarkdownMode() }

    function activeHeadingLevel() {
        if (!root.blockEditor || !root.blockEditor.activeEditor)
            return 0
        const editor = root.blockEditor.activeEditor
        if (!editor.block || editor.block.headingLevel === undefined)
            return 0
        const level = Number(editor.block.headingLevel)
        return level >= 1 && level <= 6 ? level : 0
    }

    function activeBlockStyleLabel() {
        if (root.blockEditor && root.blockEditor.activeEditor
                && root.blockEditor.activeEditor.editorField === "blockquote")
            return "\u201c"
        const level = activeHeadingLevel()
        return level > 0 ? qsTr("H%1").arg(level) : qsTr("P")
    }

    readonly property bool multiListItemSelection: {
        if (!root.blockEditor)
            return false
        root.blockEditor.selectionRevision
        return root.blockEditor.hasMultiListItemSelection()
    }

    function formatSelection(style) {
        return root.blockEditor && root.blockEditor.applyInlineFormattingStyle(
                    style, root.blockEditor.activeEditor)
    }

    function activeInlineStyleEnabled(style) {
        return root.blockEditor && typeof root.blockEditor.activeInlineStyleEnabled === "function"
                && root.blockEditor.activeInlineStyleEnabled(style)
    }

    readonly property int controlSize: 36
    readonly property int iconSize: 24
    readonly property string fallbackIconTintMode: showMobileActions ? "light" : "auto"
    readonly property bool folderPickerAvailable: root.folderWorkspace !== null
                                               && root.folderWorkspace !== undefined
                                               && root.folderWorkspace.folderCatalogAvailable
    readonly property bool favoriteAvailable: root.editorBackend !== null
                                               && root.editorBackend !== undefined
                                               && Boolean(root.editorBackend.favoriteSupported)
    readonly property int microphoneSelectorWidth: microphoneVisible && microphoneModeSwitchVisible ? 14 : 0
    readonly property bool mediaSyncVisible: root.editorBackend && root.editorBackend.mediaSync
                                             && root.editorBackend.mediaSync.hasMedia
    readonly property int mandatoryButtonCount: 3 + (mediaSyncVisible ? 1 : 0)
                                                + (showBackButton ? 1 : 0)
                                                + (microphoneVisible ? 1 : 0)
                                                + (folderPickerAvailable ? 1 : 0)
                                                + (favoriteAvailable ? 1 : 0)
                                                + (showDeleteButton ? 1 : 0)
    readonly property real optionalWidth: width - 16 - microphoneSelectorWidth
                                          - mandatoryButtonCount * controlSize
                                          - Math.max(0, mandatoryButtonCount - 1) * 2
    readonly property int optionalSlotCount: Math.max(0, Math.floor(optionalWidth / (controlSize + 2)))
    readonly property int styleSlot: platformBackend !== null ? 4 : 3
    implicitHeight: controlSize + 10

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 4
        anchors.rightMargin: 4
        anchors.topMargin: 2
        anchors.bottomMargin: 8
        spacing: 2

        ToolButton {
            visible: root.showBackButton
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            text: qsTr("‹")
            font.pixelSize: 27
            padding: 0
            Accessible.name: qsTr("Back")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.backRequested()
        }

        MediaSyncIndicator {
            objectName: "noteMediaSyncDesktop"
            visible: root.mediaSyncVisible
            Layout.preferredWidth: visible ? root.controlSize : 0
            Layout.preferredHeight: root.controlSize
            progress: root.editorBackend && root.editorBackend.mediaSync
                      ? root.editorBackend.mediaSync.progress : 0
            syncState: root.editorBackend && root.editorBackend.mediaSync
                       ? root.editorBackend.mediaSync.state : 0
            noteWide: true
        }

        Item {
            id: microphoneControl
            visible: root.microphoneVisible
            Layout.preferredWidth: root.controlSize + root.microphoneSelectorWidth
            Layout.preferredHeight: root.controlSize

            ToolButton {
                id: microphoneButton
                anchors.left: parent.left
                anchors.top: parent.top
                width: root.controlSize
                height: root.controlSize
                padding: 0
                // A hold-to-record press must retain its pointer grab while
                // initialization is busy, otherwise disabling the button can
                // swallow onReleased and leave the pending recording running.
                enabled: !root.microphoneBusy || root.microphoneHoldToRecord
                focusPolicy: Qt.NoFocus
                display: AbstractButton.IconOnly
                contentItem: Item {
                    implicitWidth: root.iconSize
                    implicitHeight: root.iconSize

                    Shared.ThemedIconImpl {
                        anchors.centerIn: parent
                        visible: !root.microphoneBusy
                        themeName: "__bundled__"
                        fallbackName: "microphone.svg"
                        recolorFallback: true
                        fallbackTintMode: root.fallbackIconTintMode
                        pixelSize: 22
                    }

                    Rectangle {
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        width: 7
                        height: width
                        radius: width / 2
                        visible: !root.microphoneBusy && root.microphoneRecording
                        color: "#d32f2f"
                        border.width: 1
                        border.color: root.palette.base
                    }

                    BusyIndicator {
                        anchors.centerIn: parent
                        width: root.iconSize
                        height: root.iconSize
                        visible: root.microphoneBusy
                        running: visible
                    }
                }
                Accessible.name: root.microphoneMode === 1
                                 ? (root.microphoneRecording ? qsTr("Stop audio recording")
                                                              : (root.microphoneHoldToRecord
                                                                 ? qsTr("Hold to record audio")
                                                                 : qsTr("Record audio")))
                                 : (root.microphoneHoldToRecord ? qsTr("Hold to dictate text")
                                                                : qsTr("Voice input"))
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                onPressed: {
                    if (root.microphoneHoldToRecord)
                        root.microphoneRequested()
                }
                onReleased: {
                    if (root.microphoneHoldToRecord)
                        root.microphoneReleased()
                }
                onClicked: {
                    if (!root.microphoneHoldToRecord)
                        root.microphoneRequested()
                }
            }

            ToolButton {
                id: microphoneSelector
                visible: root.microphoneModeSwitchVisible
                anchors.left: microphoneButton.right
                anchors.top: parent.top
                width: root.microphoneSelectorWidth
                height: root.controlSize
                padding: 0
                text: "▾"
                font.pixelSize: 10
                enabled: !root.microphoneBusy && !root.microphoneRecording
                Accessible.name: qsTr("Microphone mode")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                onClicked: microphoneMenu.open()

                Shared.AdaptiveMenuImpl {
                    id: microphoneMenu
                    y: microphoneSelector.height

                    MenuItem {
                        text: qsTr("Speech to text")
                        checkable: true
                        autoExclusive: true
                        checked: root.microphoneMode === 0
                        onTriggered: root.microphoneModeRequested(0)
                    }
                    MenuItem {
                        text: qsTr("Audio recording")
                        checkable: true
                        autoExclusive: true
                        checked: root.microphoneMode === 1
                        onTriggered: root.microphoneModeRequested(1)
                    }
                }
            }
        }

        ToolButton {
            id: modeButton
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            padding: 0
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: root.editorBackend && root.editorBackend.markdown ? "markdown.svg" : "txt.svg"
                pixelSize: 22
            }
            Accessible.name: root.editorBackend && root.editorBackend.markdown
                             ? qsTr("Switch to plain text") : qsTr("Switch to Markdown")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.toggleMarkdownMode()
        }

        ToolButton {
            id: listButton
            objectName: "editorInsertListButton"
            focusPolicy: Qt.NoFocus
            onPressed: root.captureListCommandTarget()
            visible: root.optionalSlotCount >= 1
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "format-list-unordered-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            enabled: root.editorBackend !== null
            Accessible.name: qsTr("Insert list")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: listMenu.open()

            Shared.AdaptiveMenuImpl {
                id: listMenu
                objectName: "editorListMenu"
                onAboutToShow: if (!root.listCommandTargetPrepared) root.captureListCommandTarget()
                onClosed: root.listCommandTargetPrepared = false
                MenuItem { objectName: "editorBulletListAction"; text: qsTr("Bullet list"); onTriggered: root.insertCapturedList(root.bulletListType) }
                MenuItem { objectName: "editorNumberedListAction"; text: qsTr("Numbered list"); onTriggered: root.insertCapturedList(root.numberedListType) }
                MenuItem { objectName: "editorTaskListAction"; text: qsTr("Task list"); onTriggered: root.insertCapturedList(root.taskListType) }
            }
        }

        ToolButton {
            visible: root.optionalSlotCount >= 2
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "table-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            enabled: root.editorBackend !== null
            Accessible.name: qsTr("Insert table")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.insertTable()
        }

        ToolButton {
            visible: root.platformBackend !== null && root.optionalSlotCount >= 3
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "insert-image-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            enabled: root.platformBackend && root.editorBackend && root.editorBackend.canInsertMedia
            Accessible.name: qsTr("Insert media")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.insertMedia()
        }

        ToolButton {
            id: styleButton
            focusPolicy: Qt.NoFocus
            visible: !root.compact && root.optionalSlotCount >= root.styleSlot
            Layout.preferredWidth: 42
            Layout.preferredHeight: root.controlSize
            text: root.activeBlockStyleLabel() + qsTr(" ▾")
            font.bold: root.activeHeadingLevel() > 0
            enabled: root.editorBackend && root.editorBackend.markdown && !root.multiListItemSelection
            Accessible.name: qsTr("Paragraph style")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: headingMenu.open()

            Shared.AdaptiveMenuImpl {
                id: headingMenu
                MenuItem { text: qsTr("Normal paragraph"); enabled: !root.multiListItemSelection; onTriggered: root.blockEditor.convertActiveToHeading(0) }
                MenuItem { text: qsTr("Heading 1"); onTriggered: root.blockEditor.convertActiveToHeading(1) }
                MenuItem { text: qsTr("Heading 2"); onTriggered: root.blockEditor.convertActiveToHeading(2) }
                MenuItem { text: qsTr("Heading 3"); onTriggered: root.blockEditor.convertActiveToHeading(3) }
                MenuItem { text: qsTr("Heading 4"); onTriggered: root.blockEditor.convertActiveToHeading(4) }
                MenuItem { text: qsTr("Block quote"); onTriggered: root.blockEditor.convertActiveToQuote(true) }
            }
        }

        ToolButton {
            visible: !root.compact && root.optionalSlotCount >= root.styleSlot + 1
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            text: qsTr("B")
            font.pixelSize: 18
            font.bold: true
            checkable: true
            checked: root.activeInlineStyleEnabled("bold")
            padding: 0
            focusPolicy: Qt.NoFocus
            enabled: root.editorBackend && root.editorBackend.markdown
            Accessible.name: qsTr("Bold")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.formatSelection("bold")
        }
        ToolButton {
            visible: !root.compact && root.optionalSlotCount >= root.styleSlot + 2
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            text: qsTr("I")
            font.pixelSize: 18
            font.italic: true
            checkable: true
            checked: root.activeInlineStyleEnabled("italic")
            padding: 0
            focusPolicy: Qt.NoFocus
            enabled: root.editorBackend && root.editorBackend.markdown
            Accessible.name: qsTr("Italic")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.formatSelection("italic")
        }
        ToolButton {
            visible: !root.compact && root.optionalSlotCount >= root.styleSlot + 3
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            text: qsTr("S")
            font.pixelSize: 18
            font.strikeout: true
            checkable: true
            checked: root.activeInlineStyleEnabled("strike")
            padding: 0
            focusPolicy: Qt.NoFocus
            enabled: root.editorBackend && root.editorBackend.markdown
            Accessible.name: qsTr("Strikethrough")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.formatSelection("strike")
        }
        ToolButton {
            visible: !root.compact && root.optionalSlotCount >= root.styleSlot + 4
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            padding: 0
            display: AbstractButton.IconOnly
            focusPolicy: Qt.NoFocus
            enabled: root.editorBackend && root.editorBackend.markdown && !root.multiListItemSelection
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "code-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            Accessible.name: qsTr("Code")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.formatSelection("code")
        }
        ToolButton {
            visible: !root.compact && root.optionalSlotCount >= root.styleSlot + 5
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            padding: 0
            display: AbstractButton.IconOnly
            focusPolicy: Qt.NoFocus
            enabled: root.editorBackend && root.editorBackend.markdown && !root.multiListItemSelection
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "insert-link-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            Accessible.name: qsTr("Edit link")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.formatSelection("link")
        }

        Item {
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            Layout.preferredWidth: 0
            Layout.fillHeight: true
        }

        ToolButton {
            id: folderPickerButton
            objectName: "editorFolderPickerButton"
            visible: root.folderPickerAvailable
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "folder-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            Accessible.name: qsTr("Move to folder")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: folderPicker.open()

            Shared.FolderPickerMenuImpl {
                id: folderPicker
                objectName: "editorFolderPicker"
                workspace: root.folderWorkspace
                currentFolderId: root.folderWorkspace
                                 ? String(root.folderWorkspace.currentFolderId || "") : ""
                onFolderSelected: function(folderId) { root.assignCurrentNoteFolder(folderId) }
            }
        }

        ToolButton {
            id: favoriteButton
            objectName: "editorFavoriteButton"
            visible: root.favoriteAvailable
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            padding: 0
            checkable: true
            checked: root.editorBackend && Boolean(root.editorBackend.favorite)
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "emblem-favorite-symbolic"
                fallbackName: "emblem-favorite-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            Accessible.name: checked ? qsTr("Remove from favorites") : qsTr("Add to favorites")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: {
                if (root.editorBackend)
                    root.editorBackend.favorite = checked
            }
        }

        ToolButton {
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "edit-find-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: root.iconSize
            }
            Accessible.name: qsTr("Find in note")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.findRequested()
        }

        ToolButton {
            visible: root.showDeleteButton
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "user-trash-full-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: root.fallbackIconTintMode
                pixelSize: 22
            }
            Accessible.name: qsTr("Delete note")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.deleteRequested()
        }

        ToolButton {
            id: overflowButton
            Layout.preferredWidth: root.controlSize
            Layout.preferredHeight: root.controlSize
            text: qsTr("⋮")
            font.pixelSize: 23
            padding: 0
            focusPolicy: Qt.NoFocus
            onPressed: root.captureListCommandTarget()
            Accessible.name: qsTr("More actions")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: {
                if (root.showMobileActions)
                    mobileOverflowMenu.open()
                else
                    desktopOverflowMenu.open()
            }

            Shared.AdaptiveMenuImpl {
                id: desktopOverflowMenu
                onAboutToShow: if (!root.listCommandTargetPrepared) root.captureListCommandTarget()
                onClosed: root.listCommandTargetPrepared = false

                MenuItem {
                    text: root.editorBackend && root.editorBackend.undoText.length > 0
                          ? qsTr("Undo %1").arg(root.editorBackend.undoText) : qsTr("Undo")
                    enabled: root.editorBackend && root.editorBackend.canUndo
                    onTriggered: root.editorBackend.undo()
                }
                MenuItem {
                    text: root.editorBackend && root.editorBackend.redoText.length > 0
                          ? qsTr("Redo %1").arg(root.editorBackend.redoText) : qsTr("Redo")
                    enabled: root.editorBackend && root.editorBackend.canRedo
                    onTriggered: root.editorBackend.redo()
                }
                MenuItem { text: qsTr("Copy note"); onTriggered: root.copyDocument() }
                MenuItem { text: qsTr("Find in note"); onTriggered: root.findRequested() }
                MenuItem { text: qsTr("Keyboard shortcuts"); onTriggered: shortcutHelp.open() }
                MenuItem {
                    text: qsTr("Check spelling in note")
                    enabled: root.platformBackend && root.platformBackend.spellCheckEnabled
                    onTriggered: root.checkSpellingInNote()
                }
                MenuItem {
                    text: root.editorBackend && root.editorBackend.markdown
                          ? qsTr("Switch to plain text") : qsTr("Switch to Markdown")
                    onTriggered: root.toggleMarkdownMode()
                }

                Shared.AdaptiveMenuImpl {
                    title: qsTr("Insert")
                    MenuItem { text: qsTr("Bullet list"); onTriggered: root.insertCapturedList(root.bulletListType) }
                    MenuItem { text: qsTr("Numbered list"); onTriggered: root.insertCapturedList(root.numberedListType) }
                    MenuItem { text: qsTr("Task list"); onTriggered: root.insertCapturedList(root.taskListType) }
                    MenuItem { text: qsTr("Block quote"); onTriggered: root.insertBlockQuote() }
                    MenuItem { text: qsTr("Code block"); onTriggered: root.insertCodeBlock() }
                    MenuItem { text: qsTr("Table"); onTriggered: root.insertTable() }
                    MenuItem {
                        text: qsTr("Media")
                        enabled: root.platformBackend && root.editorBackend && root.editorBackend.canInsertMedia
                        onTriggered: root.insertMedia()
                    }
                }
                Shared.AdaptiveMenuImpl {
                    title: qsTr("Paragraph style")
                    enabled: root.editorBackend && root.editorBackend.markdown && !root.multiListItemSelection
                    MenuItem { text: qsTr("Normal paragraph"); enabled: !root.multiListItemSelection; onTriggered: root.blockEditor.convertActiveToHeading(0) }
                    MenuItem { text: qsTr("Heading 1"); onTriggered: root.blockEditor.convertActiveToHeading(1) }
                    MenuItem { text: qsTr("Heading 2"); onTriggered: root.blockEditor.convertActiveToHeading(2) }
                    MenuItem { text: qsTr("Heading 3"); onTriggered: root.blockEditor.convertActiveToHeading(3) }
                    MenuItem { text: qsTr("Heading 4"); onTriggered: root.blockEditor.convertActiveToHeading(4) }
                    MenuItem { text: qsTr("Block quote"); onTriggered: root.blockEditor.convertActiveToQuote(true) }
                }
                Shared.AdaptiveMenuImpl {
                    title: qsTr("Formatting")
                    enabled: root.editorBackend && root.editorBackend.markdown
                    MenuItem { text: qsTr("Bold"); onTriggered: root.formatSelection("bold") }
                    MenuItem { text: qsTr("Italic"); onTriggered: root.formatSelection("italic") }
                    MenuItem { text: qsTr("Strikethrough"); onTriggered: root.formatSelection("strike") }
                    MenuItem { text: qsTr("Code"); enabled: !root.multiListItemSelection; onTriggered: root.formatSelection("code") }
                    MenuItem { text: qsTr("Edit link"); enabled: !root.multiListItemSelection; onTriggered: root.formatSelection("link") }
                }

                MenuSeparator { visible: root.showDesktopActions }
                MenuItem {
                    visible: root.showDesktopActions
                    text: qsTr("Print")
                    onTriggered: root.printRequested()
                }
                MenuItem {
                    visible: root.showDesktopActions
                    text: qsTr("Export")
                    onTriggered: root.exportRequested()
                }
                Shared.AdaptiveMenuImpl {
                    enabled: root.pinActionsVisible
                    //: Pin the note to the desktop or keep its window above other windows.
                    title: qsTr("Pin")
                    MenuItem {
                        text: qsTr("Pin to desktop")
                        enabled: root.pinVisible
                        onTriggered: root.pinRequested()
                    }
                    MenuItem {
                        text: qsTr("Keep on top")
                        checkable: true
                        checked: root.alwaysOnTop
                        onTriggered: root.alwaysOnTopRequested(!root.alwaysOnTop)
                    }
                }

                MenuSeparator { visible: root.showDeleteButton }
                MenuItem {
                    visible: root.showDeleteButton
                    text: qsTr("Delete")
                    onTriggered: root.deleteRequested()
                }
            }

            Shared.AdaptiveMenuImpl {
                id: mobileOverflowMenu
                onAboutToShow: if (!root.listCommandTargetPrepared) root.captureListCommandTarget()
                onClosed: root.listCommandTargetPrepared = false

                MenuItem {
                    text: root.editorBackend && root.editorBackend.undoText.length > 0
                          ? qsTr("Undo %1").arg(root.editorBackend.undoText) : qsTr("Undo")
                    enabled: root.editorBackend && root.editorBackend.canUndo
                    onTriggered: root.editorBackend.undo()
                }
                MenuItem {
                    text: root.editorBackend && root.editorBackend.redoText.length > 0
                          ? qsTr("Redo %1").arg(root.editorBackend.redoText) : qsTr("Redo")
                    enabled: root.editorBackend && root.editorBackend.canRedo
                    onTriggered: root.editorBackend.redo()
                }
                MenuItem { text: qsTr("Copy note"); onTriggered: root.copyDocument() }
                MenuItem { text: qsTr("Find in note"); onTriggered: root.findRequested() }
                MenuItem {
                    text: qsTr("Check spelling in note")
                    enabled: root.platformBackend && root.platformBackend.spellCheckEnabled
                    onTriggered: root.checkSpellingInNote()
                }
                MenuItem {
                    text: root.editorBackend && root.editorBackend.markdown
                          ? qsTr("Switch to plain text") : qsTr("Switch to Markdown")
                    onTriggered: root.toggleMarkdownMode()
                }

                Shared.AdaptiveMenuImpl {
                    title: qsTr("Insert")
                    MenuItem { text: qsTr("Bullet list"); onTriggered: root.insertCapturedList(root.bulletListType) }
                    MenuItem { text: qsTr("Numbered list"); onTriggered: root.insertCapturedList(root.numberedListType) }
                    MenuItem { text: qsTr("Task list"); onTriggered: root.insertCapturedList(root.taskListType) }
                    MenuItem { text: qsTr("Block quote"); onTriggered: root.insertBlockQuote() }
                    MenuItem { text: qsTr("Code block"); onTriggered: root.insertCodeBlock() }
                    MenuItem { text: qsTr("Table"); onTriggered: root.insertTable() }
                    MenuItem {
                        text: qsTr("Media")
                        enabled: root.platformBackend && root.editorBackend && root.editorBackend.canInsertMedia
                        onTriggered: root.insertMedia()
                    }
                }
                Shared.AdaptiveMenuImpl {
                    title: qsTr("Paragraph style")
                    enabled: root.editorBackend && root.editorBackend.markdown && !root.multiListItemSelection
                    MenuItem { text: qsTr("Normal paragraph"); enabled: !root.multiListItemSelection; onTriggered: root.blockEditor.convertActiveToHeading(0) }
                    MenuItem { text: qsTr("Heading 1"); onTriggered: root.blockEditor.convertActiveToHeading(1) }
                    MenuItem { text: qsTr("Heading 2"); onTriggered: root.blockEditor.convertActiveToHeading(2) }
                    MenuItem { text: qsTr("Heading 3"); onTriggered: root.blockEditor.convertActiveToHeading(3) }
                    MenuItem { text: qsTr("Heading 4"); onTriggered: root.blockEditor.convertActiveToHeading(4) }
                    MenuItem { text: qsTr("Block quote"); onTriggered: root.blockEditor.convertActiveToQuote(true) }
                }
                Shared.AdaptiveMenuImpl {
                    title: qsTr("Formatting")
                    enabled: root.editorBackend && root.editorBackend.markdown
                    MenuItem { text: qsTr("Bold"); onTriggered: root.formatSelection("bold") }
                    MenuItem { text: qsTr("Italic"); onTriggered: root.formatSelection("italic") }
                    MenuItem { text: qsTr("Strikethrough"); onTriggered: root.formatSelection("strike") }
                    MenuItem { text: qsTr("Code"); enabled: !root.multiListItemSelection; onTriggered: root.formatSelection("code") }
                    MenuItem { text: qsTr("Edit link"); enabled: !root.multiListItemSelection; onTriggered: root.formatSelection("link") }
                }

                MenuSeparator { }
                MenuItem { text: qsTr("Share"); onTriggered: root.shareRequested() }
                MenuItem {
                    visible: root.shortcutVisible
                    height: visible ? implicitHeight : 0
                    text: qsTr("Add to Home screen")
                    onTriggered: root.addToHomeScreenRequested()
                }
                MenuSeparator { visible: root.showDeleteButton }
                MenuItem {
                    visible: root.showDeleteButton
                    text: qsTr("Delete")
                    onTriggered: root.deleteRequested()
                }
            }
        }
    }
}
