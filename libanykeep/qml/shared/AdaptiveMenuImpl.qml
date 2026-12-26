import QtQuick
import QtQuick.Controls

Menu {
    id: control

    readonly property real viewportWidth: {
        if (Overlay.overlay && Overlay.overlay.width > 0)
            return Overlay.overlay.width
        if (control.parent && control.parent.width > 0)
            return control.parent.width
        return 360
    }
    readonly property real viewportHeight: {
        if (Overlay.overlay && Overlay.overlay.height > 0)
            return Overlay.overlay.height
        if (control.parent && control.parent.height > 0)
            return control.parent.height
        return 640
    }
    readonly property bool compactViewport: viewportWidth <= 600
    // Leave room for the Android status bar and navigation area even when the
    // window itself is drawn edge-to-edge behind the system bars.
    readonly property real safeEdgeInset: compactViewport ? 48 : 12
    readonly property real adaptiveAvailableWidth:
        Math.max(160, viewportWidth - 2 * (compactViewport ? 24 : 12))
    readonly property real adaptiveAvailableHeight:
        Math.max(120, viewportHeight - 2 * safeEdgeInset)
    // On phones the default menu background is only 200 px wide, which is too
    // narrow for translated labels. Give menus a comfortable minimum width
    // relative to the viewport, then let content expand them up to the edges.
    readonly property real preferredMinimumWidth:
        compactViewport ? Math.min(340, Math.max(220, viewportWidth * 0.72)) : 200

    topMargin: safeEdgeInset
    bottomMargin: safeEdgeInset
    leftMargin: compactViewport ? 24 : 12
    rightMargin: compactViewport ? 24 : 12
    // Native style menu items measure themselves; expose their content width
    // so the adaptive width can expand for long translated labels.
    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset,
                            (contentItem ? contentItem.contentWidth : 0)
                            + leftPadding + rightPadding)
    width: Math.min(adaptiveAvailableWidth, Math.max(preferredMinimumWidth, implicitWidth))
    height: Math.min(implicitHeight, adaptiveAvailableHeight)

    // One placement policy for overflow menus opened from a button.
    function popupBelow(anchor) {
        if (!anchor) {
            open()
            return
        }
        popupBelowPoint(anchor, Qt.point(anchor.width, anchor.height))
    }

    // Row overflow actions supply a point in their owning page. Map it into
    // the overlay before clamping the entire menu inside the safe viewport.
    function popupBelowPoint(anchor, position) {
        const overlay = Overlay.overlay
        if (!overlay || !anchor) {
            open()
            return
        }
        const point = anchor.mapToItem(overlay, position.x, position.y)
        const edgeInset = Math.max(8, topMargin)
        const x = Math.max(edgeInset, Math.min(overlay.width - Math.max(1, width) - edgeInset,
                                                point.x - width))
        const y = Math.max(edgeInset, Math.min(overlay.height - Math.max(1, height) - edgeInset, point.y + 6))
        popup(overlay, x, y)
    }

    Binding {
        target: control.contentItem
        property: "spacing"
        value: 0
        when: control.contentItem !== null
    }
}
