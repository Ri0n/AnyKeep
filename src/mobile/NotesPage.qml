pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Page {
    id: root

    readonly property bool shareMode: mobileApp.sharePending
    readonly property bool canHandleBack: shareMode || manager.searchExpanded
    property string shareComment: ""

    function handleBack() {
        if (mobileApp.sharePending) {
            if (!mobileApp.shareBusy)
                mobileApp.cancelPendingShare()
            return true
        }
        if (!manager.searchExpanded)
            return false
        manager.closeSearch()
        Qt.inputMethod.hide()
        return true
    }

    function createNote() {
        if (mobileApp.sharePending)
            return mobileApp.attachPendingShareToNewNote(root.shareComment.trim())
        return mobileApp.createNote()
    }

    function activateNote(item) {
        if (!mobileApp.sharePending)
            return false
        if (!mobileApp.shareBusy)
            mobileApp.attachPendingShareToExistingNote(item.storageId, item.noteId,
                                                       root.shareComment.trim())
        return true
    }

    Connections {
        target: mobileApp
        function onSharePendingChanged() {
            if (mobileApp.sharePending) {
                root.shareComment = String(mobileApp.sharePendingText || "")
                        .replace(/\s*\n+\s*/g, " ")
                shareCommentField.text = root.shareComment
            } else {
                root.shareComment = ""
                shareCommentField.text = ""
                Qt.inputMethod.hide()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            id: shareBanner
            objectName: "shareTargetBanner"
            visible: root.shareMode
            Layout.fillWidth: true
            Layout.preferredHeight: visible ? shareBannerColumn.implicitHeight + 20 : 0
            color: palette.alternateBase

            ColumnLayout {
                id: shareBannerColumn
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                anchors.topMargin: 10
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    ThemedIcon {
                        Layout.preferredWidth: 20
                        Layout.preferredHeight: 20
                        themeName: "__bundled__"
                        fallbackName: "attachment-symbolic.svg"
                        recolorFallback: true
                        fallbackTintMode: String(shareBanner.palette.text)
                        pixelSize: 20
                    }

                    Label {
                        objectName: "shareTargetSummary"
                        Layout.fillWidth: true
                        font.bold: true
                        elide: Text.ElideMiddle
                        text: {
                            const files = mobileApp.sharePendingFiles || []
                            if (files.length === 1)
                                return qsTr("Attach “%1”").arg(files[0].name || qsTr("file"))
                            return qsTr("Attach %1 files").arg(files.length)
                        }
                    }

                    BusyIndicator {
                        Layout.preferredWidth: 22
                        Layout.preferredHeight: 22
                        running: mobileApp.shareBusy
                        visible: running
                    }
                }

                TextField {
                    id: shareCommentField
                    objectName: "shareCommentField"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Comment (optional)")
                    enabled: !mobileApp.shareBusy
                    selectByMouse: true
                    onTextEdited: root.shareComment = text
                }

                Label {
                    Layout.fillWidth: true
                    visible: !mobileApp.shareBusy
                    wrapMode: Text.WordWrap
                    opacity: 0.7
                    font.pixelSize: 12
                    text: qsTr("Tap a note to attach, or + to create a new one. Back cancels.")
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: shareBanner.palette.mid
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            NotesManagerPage {
                id: manager
                anchors.fill: parent
                anchors.bottomMargin: 0
                workspace: mobileApp.workspace
                platformBackend: mobileApp.editorPlatformBackend
                embeddedEditor: false
                showCreateButton: false
                confirmDelete: mobileApp.askBeforeDelete
                viewMode: recentMode
                touchActions: true
                shareTargetMode: mobileApp.sharePending
                enabled: !mobileApp.shareBusy
                noteActivateOverride: function(item) {
                    return root.activateNote(item)
                }
            }

            RoundButton {
                id: addButton
                objectName: "addNoteButton"
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.rightMargin: 20
                anchors.bottomMargin: 20
                width: 58
                height: 58
                z: 20
                visible: !manager.selectionMode && !mobileApp.shareBusy
                enabled: visible
                text: qsTr("+")
                font.pixelSize: 30
                Accessible.name: mobileApp.sharePending ? qsTr("Create note and attach")
                                                       : qsTr("Add note")
                onClicked: root.createNote()
            }
        }
    }
}
