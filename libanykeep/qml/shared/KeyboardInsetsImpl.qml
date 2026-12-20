import QtQuick

QtObject {
    // Android reports QInputMethod.keyboardRectangle in physical pixels while
    // the QML scene and item geometry use device-independent pixels. Other
    // platforms already report the rectangle in scene units.
    function keyboardScale(platform, devicePixelRatio) {
        return platform === "android" ? Math.max(1, Number(devicePixelRatio) || 1) : 1
    }

    function windowKeyboardRectangle(rectangle, platform, devicePixelRatio) {
        const scale = keyboardScale(platform, devicePixelRatio)
        return Qt.rect(rectangle.x / scale, rectangle.y / scale,
                       rectangle.width / scale, rectangle.height / scale)
    }

    function keyboardTopFromWindow(area, top) {
        if (!area || top < 0)
            return area ? area.height : 0
        const y = area.mapFromItem(null, 0, top).y
        return y > 0 ? Math.min(area.height, y) : area.height
    }

    function keyboardTop(area, rectangle, visible, platform, devicePixelRatio) {
        if (!area || !visible)
            return area ? area.height : 0
        const keyboard = windowKeyboardRectangle(rectangle, platform, devicePixelRatio)
        if (keyboard.height <= 0)
            return area.height
        return keyboardTopFromWindow(area, keyboard.y)
    }
}
