import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "editor" as EditorComponents

ToolBar {
    id: root

    required property var editorBackend
    required property var actions
    property bool shortcutVisible: false

    signal backRequested()
    signal shareRequested()
    signal exportRequested()
    signal findRequested()
    signal deleteRequested()
    signal addToHomeScreenRequested()

    function openNoteMenu(button) {
        if (!Overlay.overlay) {
            noteMenu.open()
            return
        }
        const point = button.mapToItem(Overlay.overlay, button.width, button.height)
        const inset = 8
        const menuWidth = Math.max(1, noteMenu.width)
        const menuHeight = Math.max(1, noteMenu.height)
        const edgeInset = Math.max(inset, noteMenu.topMargin)
        const x = Math.max(edgeInset, Math.min(Overlay.overlay.width - menuWidth - edgeInset,
                                              point.x - menuWidth))
        const y = Math.max(edgeInset, Math.min(Overlay.overlay.height - menuHeight - edgeInset,
                                              point.y + 6))
        noteMenu.popup(Overlay.overlay, x, y)
    }

    implicitHeight: 52
    background: Rectangle {
        color: root.palette.window
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 4
        anchors.rightMargin: 4
        spacing: 2

        ToolButton {
            Layout.preferredWidth: 44
            Layout.preferredHeight: 44
            padding: 0
            display: AbstractButton.IconOnly
            Accessible.name: qsTr("Back")
            contentItem: ThemedIcon {
                themeName: "__bundled__"
                fallbackName: "go-next-symbolic.svg"
                recolorFallback: true
                pixelSize: 22
                rotation: 180
            }
            onClicked: root.backRequested()
        }

        Item { Layout.fillWidth: true }

        EditorComponents.MediaSyncIndicator {
            objectName: "noteMediaSyncMobile"
            visible: root.editorBackend && root.editorBackend.mediaSync
                     && root.editorBackend.mediaSync.hasMedia
            Layout.preferredWidth: visible ? 36 : 0
            Layout.preferredHeight: 36
            progress: root.editorBackend && root.editorBackend.mediaSync
                      ? root.editorBackend.mediaSync.progress : 0
            syncState: root.editorBackend && root.editorBackend.mediaSync
                       ? root.editorBackend.mediaSync.state : 0
            noteWide: true
        }

        ToolButton {
            Layout.preferredWidth: 44
            Layout.preferredHeight: 44
            display: AbstractButton.IconOnly
            Accessible.name: qsTr("Share")
            contentItem: ThemedIcon {
                themeName: "document-share-symbolic"
                fallbackName: "document-share-symbolic.svg"
                recolorFallback: true
                pixelSize: 22
            }
            onClicked: root.shareRequested()
        }

        ToolButton {
            Layout.preferredWidth: 44
            Layout.preferredHeight: 44
            padding: 0
            display: AbstractButton.IconOnly
            enabled: root.editorBackend && root.editorBackend.canUndo
            Accessible.name: root.editorBackend && root.editorBackend.undoText.length > 0
                             ? qsTr("Undo %1").arg(root.editorBackend.undoText) : qsTr("Undo")
            contentItem: ThemedIcon {
                themeName: "__bundled__"
                fallbackName: "edit-undo-symbolic.svg"
                recolorFallback: true
                pixelSize: 22
            }
            onClicked: root.editorBackend.undo()
        }

        ToolButton {
            Layout.preferredWidth: 44
            Layout.preferredHeight: 44
            padding: 0
            display: AbstractButton.IconOnly
            enabled: root.editorBackend && root.editorBackend.canRedo
            Accessible.name: root.editorBackend && root.editorBackend.redoText.length > 0
                             ? qsTr("Redo %1").arg(root.editorBackend.redoText) : qsTr("Redo")
            contentItem: ThemedIcon {
                themeName: "__bundled__"
                fallbackName: "edit-redo-symbolic.svg"
                recolorFallback: true
                pixelSize: 22
            }
            onClicked: root.editorBackend.redo()
        }

        ToolButton {
            Layout.preferredWidth: 44
            Layout.preferredHeight: 44
            padding: 0
            display: AbstractButton.IconOnly
            Accessible.name: qsTr("More note actions")
            contentItem: ThemedIcon {
                themeName: "__bundled__"
                fallbackName: "view-more-vertical-symbolic.svg"
                recolorFallback: true
                pixelSize: 22
            }
            onClicked: root.openNoteMenu(this)

            AdaptiveMenu {
                id: noteMenu
                parent: Overlay.overlay

                MenuItem { text: qsTr("Find in note"); onTriggered: root.findRequested() }
                MenuItem { text: qsTr("Copy note"); onTriggered: root.actions.copyDocument() }
                MenuItem { text: qsTr("Export"); onTriggered: root.exportRequested() }
                MenuItem {
                    visible: root.shortcutVisible
                    height: visible ? implicitHeight : 0
                    text: qsTr("Add to Home screen")
                    onTriggered: root.addToHomeScreenRequested()
                }
                MenuItem {
                    text: root.editorBackend && root.editorBackend.markdown
                          ? qsTr("Switch to plain text") : qsTr("Switch to Markdown")
                    onTriggered: root.actions.toggleMarkdownMode()
                }
                MenuSeparator { }
                MenuItem {
                    text: qsTr("Delete note")
                    onTriggered: root.deleteRequested()
                }
            }
        }
    }
}
