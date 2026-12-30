import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: root
    required property string appVersion
    signal instructionsRequested()
    signal closeRequested()

    implicitWidth: 520
    implicitHeight: 390
    SystemPalette { id: applicationPalette }
    color: applicationPalette.window
    focus: true
    Keys.onEscapePressed: closeRequested()

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 10

        Label {
            objectName: "aboutVersion"
            text: "AnyKeep " + root.appVersion
            font.bold: true
            font.italic: true
            font.pointSize: 15
        }

        TabBar {
            id: tabs
            Layout.fillWidth: true
            TabButton { text: qsTranslate("AboutDlg", "About") }
            TabButton { text: qsTranslate("AboutDlg", "Translations") }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabs.currentIndex

            ScrollView {
                id: aboutScroll
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                ColumnLayout {
                    width: aboutScroll.availableWidth
                    spacing: 12

                    Label {
                        Layout.fillWidth: true
                        text: qsTranslate("AboutDlg", "Simple and usable note taking application")
                        wrapMode: Text.WordWrap
                        font.bold: true
                        font.italic: true
                    }

                    GridLayout {
                        columns: 2
                        columnSpacing: 12
                        rowSpacing: 6

                        Label { text: qsTranslate("AboutDlg", "License:") }
                        Label { text: "GPL-3" }
                        Label { text: qsTranslate("AboutDlg", "Author:") }
                        Label { text: qsTranslate("AboutDlg", "Sergei Ilinykh") }
                        Label { text: "E-Mail:" }
                        Label { text: "rion4ik@gmail.com" }
                        Label { text: "WWW:" }
                        Label {
                            text: '<a href="https://anykeep.net">anykeep.net</a>'
                            textFormat: Text.RichText
                            onLinkActivated: link => Qt.openUrlExternally(link)
                        }
                    }
                }
            }

            ScrollView {
                id: translationsScroll
                clip: true
                contentWidth: availableWidth
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                Label {
                    width: translationsScroll.availableWidth
                    wrapMode: Text.WordWrap
                    textFormat: Text.RichText
                    text: qsTranslate("AboutDlg", "Translations are maintained by various contributors. <br /><br /><span style=\" font-weight:700;\">Special thanks to:</span>\n<ul>\n<li>Eduardo Delmoral</li>\n<li>Heimen Stoffels</li>\n<li>Peter Jespersen</li>\n<li>Phan Anh</li>\n<li>st.michael c</li>\n<li>Vitaly Tonkacheyev </li></ul>\nand to other contributors whose names have been lost or not yet added.\n")
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Button {
                objectName: "aboutInstructionsButton"
                text: qsTranslate("AboutDlg", "Show Instructions")
                onClicked: root.instructionsRequested()
            }
            Item { Layout.fillWidth: true }
            Button {
                objectName: "aboutCloseButton"
                text: qsTr("OK")
                onClicked: root.closeRequested()
            }
        }
    }
}
