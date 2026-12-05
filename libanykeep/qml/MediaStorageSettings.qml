import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Item {
    id: root
    property var cleanup: typeof mediaCleanupController !== "undefined" ? mediaCleanupController : null
    property var scheduler: typeof mediaDownloadScheduler !== "undefined" ? mediaDownloadScheduler : null
    property bool logVisible: false
    property bool ownersVisible: false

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
            onClicked: {
                root.logVisible = !root.logVisible
                if (root.logVisible)
                    root.ownersVisible = false
            }
        }
        Button {
            Layout.fillWidth: true
            text: root.ownersVisible ? qsTr("Hide media owners") : qsTr("View media owners")
            enabled: root.cleanup !== null
            onClicked: {
                root.ownersVisible = !root.ownersVisible
                if (root.ownersVisible) {
                    root.logVisible = false
                    if (!root.cleanup.busy && !root.cleanup.ownershipStatus.length)
                        root.cleanup.inspectOwnership()
                }
            }
        }
        RowLayout {
            visible: root.ownersVisible
            Layout.fillWidth: true
            Label {
                Layout.fillWidth: true
                wrapMode: Text.WordWrap
                text: root.cleanup ? root.cleanup.ownershipStatus : ""
            }
            Button {
                text: qsTr("Refresh")
                enabled: root.cleanup !== null && !root.cleanup.busy
                onClicked: root.cleanup.inspectOwnership()
            }
        }
        ListView {
            visible: root.ownersVisible
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.ownersVisible && root.cleanup ? root.cleanup.ownership : []
            spacing: 4
            delegate: ItemDelegate {
                required property var modelData
                width: ListView.view.width
                contentItem: ColumnLayout {
                    spacing: 2
                    Label {
                        Layout.fillWidth: true
                        font.bold: true
                        wrapMode: Text.WrapAnywhere
                        textFormat: Text.PlainText
                        text: {
                            const source = modelData.source
                            switch (source) {
                            case "live": return qsTr("Live media reference")
                            case "draft": return qsTr("Draft")
                            case "recovered-draft": return qsTr("Recovery draft")
                            case "ptf": return qsTr("PTF note")
                            case "jingle": return qsTr("Jingle publication")
                            case "locator": return qsTr("External attachment locator")
                            case "external": return qsTr("Protected external file")
                            case "remote": return qsTr("Unknown remote media source")
                            default: return source
                            }
                        }
                    }
                    Label {
                        Layout.fillWidth: true
                        visible: text.length > 0
                        wrapMode: Text.WrapAnywhere
                        textFormat: Text.PlainText
                        text: [modelData.title, modelData.note, modelData.name].filter(value => value.length).join("\n")
                    }
                    TextArea {
                        Layout.fillWidth: true
                        readOnly: true
                        selectByMouse: true
                        textFormat: TextEdit.PlainText
                        wrapMode: TextEdit.WrapAnywhere
                        background: null
                        padding: 0
                        text: modelData.kind + ": " + modelData.identity
                    }
                }
            }
            ScrollBar.vertical: ScrollBar {}
        }
        ActivityLogView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            visible: root.logVisible
            textObjectName: "mediaCleanupLog"
            logText: root.cleanup ? root.cleanup.activityLog : ""
        }
        Item { Layout.fillHeight: true; visible: !root.logVisible && !root.ownersVisible }
    }
}
