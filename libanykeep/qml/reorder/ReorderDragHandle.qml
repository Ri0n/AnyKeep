import QtQuick

Item {
    id: root
    property bool dragEnabled: true
    // Touch grips inside a scrollable editor must not claim a moving
    // finger until the platform's ordinary long-press gesture succeeds.
    property bool holdBeforeTouchDrag: false
    property var touchScrollItem: null
    property bool touchDragging: false
    property bool touchMoved: false
    property point touchOrigin: Qt.point(0, 0)
    property int hoverCursorShape: Qt.OpenHandCursor
    property int dragCursorShape: Qt.ClosedHandCursor
    property bool overrideCursorApplied: false
    readonly property bool dragging: dragHandler.active || touchDragging
    readonly property bool hovered: cursorArea.containsMouse
    readonly property point pressScenePosition: touchDragging ? touchOrigin : dragHandler.centroid.scenePressPosition
    signal dragStarted()
    signal dragMoved(real dx, real dy)
    signal dragFinished()
    signal dragCanceled()
    signal tapped()

    function hasCursorController() {
        return typeof anykeepCursor !== "undefined" && anykeepCursor
    }

    function applyDragCursor() {
        cursorArea.cursorShape = root.dragCursorShape
        dragHandler.cursorShape = root.dragCursorShape
        if (hasCursorController()) {
            anykeepCursor.setOverrideCursor(root.dragCursorShape)
            root.overrideCursorApplied = true
        }
    }

    function restoreDragCursorOverride() {
        if (hasCursorController() && root.overrideCursorApplied) {
            anykeepCursor.restoreOverrideCursor()
            root.overrideCursorApplied = false
        }
    }

    function releaseDragCursor() {
        restoreDragCursorOverride()
        cursorArea.cursorShape = root.hoverCursorShape
        dragHandler.cursorShape = root.hoverCursorShape
    }

    onHoverCursorShapeChanged: {
        if (!dragging)
            releaseDragCursor()
    }

    onDragCursorShapeChanged: {
        if (dragging)
            applyDragCursor()
    }

    Component.onDestruction: restoreDragCursorOverride()

    function moveTouchDrag(position) {
        if (!touchDragging)
            return
        const dx = position.x - touchOrigin.x
        const dy = position.y - touchOrigin.y
        if (Math.sqrt(dx * dx + dy * dy) >= tapHandler.dragThreshold)
            touchMoved = true
        dragMoved(dx, dy)
    }

    function endTouchDrag(commit) {
        if (!touchDragging)
            return
        const moved = touchMoved
        touchDragging = false
        if (commit && moved)
            dragFinished()
        else
            dragCanceled()
    }

    // Keep any prior interactive binding intact. The Flickable is free to
    // scroll during the initial press, and owns its scrolling again after
    // the held pointer finishes or is cancelled.
    Binding {
        target: root.touchScrollItem
        property: "interactive"
        value: false
        when: root.touchDragging && Boolean(root.touchScrollItem)
        restoreMode: Binding.RestoreBindingOrValue
    }

    onDragEnabledChanged: {
        if (!dragEnabled && touchDragging)
            endTouchDrag(false)
    }

    onVisibleChanged: {
        if (!visible && touchDragging)
            endTouchDrag(false)
    }

    PointHandler {
        id: touchPointer
        enabled: root.holdBeforeTouchDrag && root.visible
        acceptedDevices: PointerDevice.TouchScreen | PointerDevice.Stylus
        acceptedButtons: Qt.NoButton
        target: null
        onEnabledChanged: {
            if (!enabled)
                root.endTouchDrag(false)
        }
        onPointChanged: {
            if (active)
                root.moveTouchDrag(point.scenePosition)
        }
        onGrabChanged: function(transition, eventPoint) {
            if (!root.touchDragging)
                return
            if (transition === PointerDevice.CancelGrabPassive) {
                root.endTouchDrag(false)
            } else if (transition === PointerDevice.UngrabPassive) {
                root.moveTouchDrag(eventPoint.scenePosition)
                root.endTouchDrag(true)
            }
        }
    }

    MouseArea {
        id: cursorArea

        anchors.fill: parent
        acceptedButtons: Qt.NoButton
        hoverEnabled: true
        cursorShape: root.dragging ? root.dragCursorShape : root.hoverCursorShape
    }

    TapHandler {
        id: tapHandler
        property bool startedWhileScrolling: false
        acceptedButtons: Qt.LeftButton
        gesturePolicy: TapHandler.DragThreshold
        onPressedChanged: {
            if (pressed)
                startedWhileScrolling = root.holdBeforeTouchDrag && Boolean(root.touchScrollItem)
                                        && root.touchScrollItem.moving
        }
        onTapped: {
            if (!startedWhileScrolling)
                root.tapped()
        }
        onLongPressed: {
            if (!root.holdBeforeTouchDrag || !root.dragEnabled || startedWhileScrolling
                    || !touchPointer.active || touchPointer.point.id !== point.id
                    || (root.touchScrollItem && root.touchScrollItem.moving))
                return
            root.touchOrigin = point.scenePosition
            root.touchMoved = false
            root.touchDragging = true
            root.dragStarted()
            if (typeof mobileApp !== "undefined"
                    && typeof mobileApp.performLongPressHaptic === "function")
                mobileApp.performLongPressHaptic()
        }
    }

    DragHandler {
        id: dragHandler
        target: null
        enabled: root.dragEnabled && !root.touchDragging
        acceptedDevices: root.holdBeforeTouchDrag
                         ? PointerDevice.Mouse | PointerDevice.TouchPad
                         : PointerDevice.AllDevices
        cursorShape: active ? root.dragCursorShape : root.hoverCursorShape
        onActiveTranslationChanged: {
            if (active)
                root.dragMoved(activeTranslation.x, activeTranslation.y)
        }
        onActiveChanged: {
            if (active) {
                root.applyDragCursor()
                root.dragStarted()
            } else {
                root.releaseDragCursor()
                root.dragFinished()
            }
        }
    }
}
