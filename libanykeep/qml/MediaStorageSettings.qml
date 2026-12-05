import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property var cleanup: typeof mediaCleanupController !== "undefined" ? mediaCleanupController : null
    property var scheduler: typeof mediaDownloadScheduler !== "undefined" ? mediaDownloadScheduler : null
    property bool logVisible: false

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 12

        Label { text: qsTr("Downloads"); font.bold: true }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: qsTr("Download rate limit (bytes/s). Zero means unlimited. Applies to new scheduled transfers, not active streams.")
        }
        RowLayout {
            Layout.fillWidth: true
            TextField {
                id: rate
                objectName: "mediaDownloadLimit"
                Layout.fillWidth: true
                text: root.scheduler ? String(root.scheduler.bandwidthLimitBytesPerSecond) : "0"
                inputMethodHints: Qt.ImhDigitsOnly
                validator: RegularExpressionValidator { regularExpression: /[0-9]{1,15}/ }
            }
            Button {
                text: qsTr("Apply")
                enabled: root.scheduler !== null && rate.acceptableInput
                onClicked: root.scheduler.saveBandwidthLimit(Number(rate.text))
            }
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            opacity: 0.7
            text: qsTr("Download settings are saved immediately.")
        }

        Label { text: qsTr("Local media cleanup"); font.bold: true }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            text: qsTr("Unused local media is checked automatically. Files younger than 24 hours are retained.")
        }
        Button {
            objectName: "cleanMediaButton"
            Layout.fillWidth: true
            text: qsTr("Clean up unused media")
            enabled: root.cleanup !== null && !root.cleanup.busy
            onClicked: root.cleanup.clean()
        }
        ProgressBar {
            Layout.fillWidth: true
            visible: root.cleanup !== null && root.cleanup.busy
            indeterminate: true
        }
        Label {
            Layout.fillWidth: true
            text: root.cleanup ? root.cleanup.status : ""
            visible: text.length > 0
            wrapMode: Text.WrapAnywhere
            maximumLineCount: 3
            elide: Text.ElideRight
        }
        Button {
            objectName: "viewMediaCleanupLog"
            Layout.fillWidth: true
            text: root.logVisible ? qsTr("Hide cleanup log") : qsTr("View cleanup log")
            enabled: root.cleanup !== null
            onClicked: root.logVisible = !root.logVisible
        }
        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.logVisible
            clip: true
            contentWidth: availableWidth
            TextArea {
                objectName: "mediaCleanupLog"
                readOnly: true
                selectByMouse: true
                textFormat: TextEdit.PlainText
                wrapMode: TextEdit.WrapAnywhere
                text: root.cleanup ? root.cleanup.activityLog : ""
                onTextChanged: if (!selectedText.length) cursorPosition = length
            }
        }
        Item { Layout.fillHeight: true; visible: !root.logVisible }
    }
}
