import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: root
    property string logText: ""
    property alias textObjectName: logArea.objectName
    property alias logFont: logArea.font
    property string clearedThrough: ""
    readonly property string remainingText: {
        const lines = logText.split("\n")
        const index = clearedThrough.length ? lines.lastIndexOf(clearedThrough) : -1
        return lines.slice(index + 1).join("\n")
    }
    readonly property string displayedText: {
        if (!filter.checked || !query.text.length)
            return remainingText
        const needle = query.text.toLowerCase()
        return remainingText.split("\n").filter(line => line.toLowerCase().includes(needle)).join("\n")
    }
    spacing: 4

    function clearView() {
        const lines = logText.split("\n")
        clearedThrough = lines[lines.length - 1]
    }

    function findNext() {
        if (!query.text.length)
            return
        const needle = query.text.toLowerCase()
        const haystack = logArea.text.toLowerCase()
        let position = haystack.indexOf(needle, logArea.selectionEnd)
        if (position < 0)
            position = haystack.indexOf(needle)
        if (position >= 0) {
            logArea.forceActiveFocus()
            logArea.select(position, position + needle.length)
            const rect = logArea.positionToRectangle(position)
            const view = viewport
            if (rect.y < view.contentY || rect.y + rect.height > view.contentY + view.height)
                view.contentY = Math.max(view.originY, Math.min(rect.y, view.originY + view.contentHeight - view.height))
        }
    }

    RowLayout {
        Layout.fillWidth: true
        spacing: 4
        ToolButton {
            text: qsTr("Clear")
            enabled: root.remainingText.length > 0
            onClicked: root.clearView()
            ToolTip.visible: hovered
            ToolTip.text: qsTr("Clear displayed log")
        }
        TextField {
            id: query
            objectName: "activityLogSearch"
            Layout.fillWidth: true
            Layout.minimumWidth: 40
            placeholderText: qsTr("Search")
            onAccepted: root.findNext()
        }
        ToolButton {
            text: "↓"
            enabled: query.text.length > 0
            Accessible.name: qsTr("Find next")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: root.findNext()
        }
        CheckBox {
            id: filter
            objectName: "activityLogFilter"
            text: qsTr("Filter")
        }
    }

    Item {
        id: logFrame
        Layout.fillWidth: true
        Layout.fillHeight: true
        Layout.preferredHeight: 120

        Flickable {
            id: viewport
            objectName: "activityLogViewport"
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.rightMargin: logScrollBar.width
            property real previousContentHeight: 0
            clip: true
            flickableDirection: Flickable.VerticalFlick
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {
                id: logScrollBar
                objectName: "activityLogScrollBar"
                parent: logFrame
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
            }

            TextArea.flickable: TextArea {
                id: logArea
                text: root.displayedText
                readOnly: true
                selectByMouse: true
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.Wrap
            }

            onContentHeightChanged: {
                const wasAtEnd = contentY + height >= originY + previousContentHeight - 2
                previousContentHeight = contentHeight
                if (wasAtEnd && !logArea.selectedText.length)
                    contentY = Math.max(originY, originY + contentHeight - height)
            }
        }
    }
}
