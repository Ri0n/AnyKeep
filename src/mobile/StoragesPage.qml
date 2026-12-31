pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "reorder" as Reorder

Page {
    id: page

    property var storageModel: typeof mobileApp !== "undefined" ? mobileApp.storagesModel : null
    readonly property bool dragging: reorderController.dragging

    signal openSettings(string storageId, string storageName)
    signal backRequested()

    header: ToolBar {
        RowLayout {
            anchors.fill: parent
            ToolButton { text: qsTr("‹"); font.pixelSize: 27; onClicked: page.backRequested() }
            Label { Layout.fillWidth: true; text: qsTr("Storages"); font.pixelSize: 20; font.bold: true; horizontalAlignment: Text.AlignHCenter }
            ToolButton {
                objectName: "addStorage"
                text: "+"
                Accessible.name: qsTr("Add storage")
                onClicked: instanceDialog.add()
            }
        }
    }

    StorageInstanceDialog {
        id: instanceDialog
        storageModel: page.storageModel
        immediate: true
    }

    Reorder.FlatListReorderController {
        id: reorderController

        anchors.fill: storagesView
        z: 1
        clip: true
        geometryItem: storagesView
        listView: storagesView
        model: page.storageModel
        edgeScrollEnabled: true
        previewObjectName: "mobileStorageDragPreview"
        keyProvider: function(item) { return item.storageId }
        payloadProvider: function(item) {
            return { sourceRow: item.index, storageId: item.storageId }
        }
        commitHandler: function(payload, destination) {
            return page.storageModel.moveStorageToRow(payload.storageId, destination)
        }
    }

    ListView {
        id: storagesView
        objectName: "mobileStoragesList"
        anchors.fill: parent
        anchors.margins: 12
        clip: true
        model: page.storageModel
        boundsBehavior: Flickable.StopAtBounds
        // Keep the held source delegate alive during an edge-scroll.
        cacheBuffer: Math.max(1000, count * 128)

        move: Transition {
            enabled: !reorderController.committingDrop
            NumberAnimation { properties: "y"; duration: 140; easing.type: Easing.OutCubic }
        }

        delegate: ItemDelegate {
            id: storageDelegate

            required property int index
            required property var model
            required property string storageId
            required property string name
            required property bool accessible
            required property int connectivityState
            required property string connectivityText
            required property bool configurable
            required property string tooltip
            required property string iconSource

            property bool internalDragActive: false
            readonly property bool sourceActive: reorderController.sourceActive(storageDelegate)
            readonly property real reorderOffset: displacement.displacement
            readonly property bool targetBefore: reorderController.targetBefore(storageDelegate)
            readonly property bool targetAfter: reorderController.targetAfter(storageDelegate)

            objectName: "mobileStorageRow-" + storageId
            width: storagesView.width
            implicitHeight: Math.max(64, contentItem.implicitHeight + topPadding + bottomPadding)
            // Accessibility describes whether notes can currently be read or
            // written. It must not disable priority controls or settings for an
            // unconfigured/offline storage.
            enabled: true
            rightPadding: menuButton.visible ? menuButton.width + 12 : 12
            opacity: sourceActive ? 0 : 1
            hoverEnabled: !page.dragging
            transform: Translate { y: storageDelegate.reorderOffset }

            function activate() {
                if (configurable && !page.dragging && !storagesView.moving)
                    page.openSettings(storageId, name)
            }

            Accessible.name: name
            Accessible.onPressAction: activate()
            Keys.onReturnPressed: activate()
            Keys.onSpacePressed: activate()

            onInternalDragActiveChanged: {
                if (!internalDragActive && rowGesture.touchDragging)
                    rowGesture.endTouchDrag(false)
            }

            Reorder.ReorderDisplacement {
                id: displacement
                animationEnabled: page.dragging && !reorderController.committingDrop
                sourceActive: storageDelegate.sourceActive
                targetBefore: storageDelegate.targetBefore
                targetAfter: storageDelegate.targetAfter
                naturalExtent: storageDelegate.height
                draggedExtent: reorderController.draggedExtent
                displacement: reorderController.rowTranslation(storageDelegate)
            }

            Reorder.ReorderDragHandle {
                id: rowGesture
                anchors.left: parent.left
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: menuButton.visible ? menuButton.left : parent.right
                holdBeforeTouchDrag: true
                touchScrollItem: storagesView
                dragEnabled: storagesView.count > 1 && (!page.dragging || dragging)
                hoverCursorShape: Qt.PointingHandCursor
                onTapped: storageDelegate.activate()
                onDragStarted: {
                    if (!reorderController.beginDrag(storageDelegate, pressScenePosition))
                        endTouchDrag(false)
                }
                onDragMoved: function(dx, dy) {
                    reorderController.moveDrag(storageDelegate, dx, dy)
                }
                onDragFinished: reorderController.finishDrag(storageDelegate)
                onDragCanceled: {
                    if (storageDelegate.internalDragActive)
                        reorderController.cancelDrag()
                }
            }

            contentItem: RowLayout {
                spacing: 10

                Item {
                    Layout.preferredWidth: 28
                    Layout.preferredHeight: 28
                    Layout.alignment: Qt.AlignVCenter

                    Image {
                        id: storageIcon
                        anchors.fill: parent
                        source: storageDelegate.iconSource
                        sourceSize.width: 28
                        sourceSize.height: 28
                        fillMode: Image.PreserveAspectFit
                    }

                    Label {
                        anchors.centerIn: parent
                        visible: storageIcon.status !== Image.Ready
                        text: "▣"
                        font.pixelSize: 20
                    }

                    Rectangle {
                        objectName: "storageConnectivityBadge-" + storageDelegate.storageId
                        visible: storageDelegate.connectivityState !== 0
                        width: 12
                        height: 12
                        radius: width / 2
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        border.width: 1
                        border.color: storageDelegate.palette.window
                        color: storageDelegate.connectivityState === 3 ? "#2c995a"
                             : storageDelegate.connectivityState === 2 ? "#b98a32"
                             : storageDelegate.connectivityState === 4 ? "#c44a4a" : "#858b95"
                    }
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.alignment: Qt.AlignVCenter
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        text: storageDelegate.name
                        elide: Text.ElideRight
                    }

                    Label {
                        objectName: "storageConnectivityText-" + storageDelegate.storageId
                        Layout.fillWidth: true
                        text: storageDelegate.connectivityText
                        visible: text.length > 0
                        color: storageDelegate.palette.placeholderText
                        font.pixelSize: 13
                    }

                    Label {
                        Layout.fillWidth: true
                        text: storageDelegate.tooltip.length > 0
                              ? storageDelegate.tooltip
                              : (storageDelegate.accessible ? "" : qsTr("Not accessible"))
                        visible: text.length > 0
                        elide: Text.ElideRight
                        color: storageDelegate.palette.placeholderText
                        font.pixelSize: 13
                    }
                }
            }

            Item {
                id: menuButton

                objectName: "mobileStorageMenuButton-" + storageDelegate.storageId
                visible: storagesView.count > 1
                enabled: visible && !page.dragging
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                width: 44
                height: parent.height
                activeFocusOnTab: enabled
                Accessible.role: Accessible.Button
                Accessible.name: qsTranslate("EditorToolbarImpl", "More actions")
                Accessible.onPressAction: openMenu()
                Keys.onReturnPressed: openMenu()
                Keys.onSpacePressed: openMenu()

                function openMenu() {
                    if (enabled && !storagesView.moving)
                        priorityMenu.popupBelow(menuButton)
                }

                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 2
                    radius: 4
                    color: storageDelegate.palette.button
                    opacity: menuTap.pressed || menuButton.activeFocus ? 0.65 : 0
                }

                ThemedIcon {
                    anchors.centerIn: parent
                    themeName: "view-more-vertical-symbolic"
                    fallbackName: "view-more-vertical-symbolic.svg"
                    recolorFallback: true
                    fallbackTintMode: String(storageDelegate.palette.text)
                    pixelSize: 20
                }

                TapHandler {
                    id: menuTap
                    property bool startedWhileScrolling: false
                    gesturePolicy: TapHandler.DragThreshold
                    onPressedChanged: {
                        if (pressed)
                            startedWhileScrolling = storagesView.moving
                    }
                    onTapped: {
                        if (!startedWhileScrolling)
                            menuButton.openMenu()
                    }
                }

                AdaptiveMenu {
                    id: priorityMenu
                    objectName: "mobileStoragePriorityMenu-" + storageDelegate.storageId
                    modal: true
                    dim: false

                    MenuItem {
                        visible: Boolean(storageDelegate.model.extraInstance)
                        height: visible ? implicitHeight : 0
                        text: qsTr("Remove storage from list")
                        onTriggered: instanceDialog.detach(storageDelegate.storageId, storageDelegate.name)
                    }
                    MenuItem {
                        objectName: "mobileStorageMoveUp-" + storageDelegate.storageId
                        text: qsTr("Move %1 up").arg(storageDelegate.name)
                        enabled: storageDelegate.index > 0
                        onTriggered: page.storageModel.moveStorageToRow(
                                         storageDelegate.storageId, storageDelegate.index - 1)
                    }

                    MenuItem {
                        objectName: "mobileStorageMoveDown-" + storageDelegate.storageId
                        text: qsTr("Move %1 down").arg(storageDelegate.name)
                        enabled: storageDelegate.index + 1 < storagesView.count
                        onTriggered: page.storageModel.moveStorageToRow(
                                         storageDelegate.storageId, storageDelegate.index + 1)
                    }
                }
            }

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                y: storageDelegate.targetAfter ? parent.height - height : 0
                height: 3
                visible: storageDelegate.targetBefore || storageDelegate.targetAfter
                color: storageDelegate.palette.highlight
            }
        }

        Label {
            anchors.centerIn: parent
            width: Math.min(parent.width - 32, 340)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            visible: storagesView.count === 0
            text: qsTr("No note storages are available.")
            color: palette.mid
        }
    }
}
