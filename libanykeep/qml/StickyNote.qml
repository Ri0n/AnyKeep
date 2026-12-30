import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    required property var stickyWindow

    implicitWidth: 300
    implicitHeight: 220
    color: "#fff2a8"
    radius: 7
    border.width: 1
    border.color: "#8c7650"

    readonly property color ink: "#3d361f"
    readonly property int gripSize: 18

    MouseArea {
        id: windowMouseArea
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton
        readonly property bool overGrip: mouseX >= width - root.gripSize && mouseY >= height - root.gripSize
        cursorShape: overGrip ? Qt.SizeFDiagCursor : Qt.ArrowCursor

        onPressed: mouse => root.stickyWindow.beginGesture(mapToGlobal(mouse.x, mouse.y), overGrip)
        onPositionChanged: mouse => {
            if (pressed)
                root.stickyWindow.updateGesture(mapToGlobal(mouse.x, mouse.y))
        }
        onReleased: root.stickyWindow.endGesture()
        onCanceled: root.stickyWindow.endGesture()
        onDoubleClicked: root.stickyWindow.openNote()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.topMargin: 12
        anchors.bottomMargin: 24
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            spacing: 6

            Label {
                objectName: "stickyTitle"
                Layout.fillWidth: true
                text: root.stickyWindow.noteTitle
                textFormat: Text.PlainText
                color: root.ink
                font.bold: true
                elide: Text.ElideRight
            }

            ToolButton {
                id: unpinButton
                objectName: "stickyUnpinButton"
                Layout.preferredWidth: 24
                Layout.preferredHeight: 24
                text: "✕"
                Accessible.name: qsTranslate("AnyKeep::StickyNoteWindow", "Unpin")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                background: Rectangle {
                    radius: 12
                    color: unpinButton.hovered || unpinButton.down ? "#26805020" : "transparent"
                }
                contentItem: Label {
                    text: unpinButton.text
                    color: root.ink
                    font.bold: true
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                }
                onClicked: root.stickyWindow.unpinNote()
            }
        }

        Text {
            objectName: "stickyBody"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            color: root.ink
            text: root.stickyWindow.noteBody
            textFormat: root.stickyWindow.noteIsHtml ? Text.RichText : Text.PlainText
            wrapMode: Text.Wrap
            verticalAlignment: Text.AlignTop
        }
    }

    Canvas {
        width: root.gripSize
        height: root.gripSize
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        onPaint: {
            const ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            ctx.strokeStyle = "#8c7650"
            ctx.lineWidth = 1.5
            for (let length of [4, 8, 12]) {
                ctx.beginPath()
                ctx.moveTo(width - 3 - length, height - 3)
                ctx.lineTo(width - 3, height - 3 - length)
                ctx.stroke()
            }
        }
    }
}
