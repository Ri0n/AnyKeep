import QtQuick
import QtQuick.Controls

ScrollView {
    id: root
    property string logText: ""
    property alias textObjectName: logArea.objectName
    property alias logFont: logArea.font
    property real previousContentHeight: 0

    clip: true
    contentWidth: availableWidth
    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

    TextArea {
        id: logArea
        text: root.logText
        readOnly: true
        selectByMouse: true
        textFormat: TextEdit.PlainText
        wrapMode: TextEdit.Wrap
    }

    Connections {
        target: root.contentItem
        function onContentHeightChanged() {
            const view = root.contentItem
            const wasAtEnd = view.contentY + view.height >= view.originY + root.previousContentHeight - 2
            root.previousContentHeight = view.contentHeight
            // Follow the live tail only if the reader was already there.
            if (wasAtEnd && !logArea.selectedText.length)
                view.contentY = Math.max(view.originY, view.originY + view.contentHeight - view.height)
        }
    }
}
