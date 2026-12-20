import QtQuick
import QtQuick.Controls
import "../components" as Editor
import "../../shared" as Shared

Rectangle {
    id: codeRoot
    objectName: "codeBlock"
    required property var editorView
    required property var linkEditorPopup
    required property var block
    property alias blockIndex: codeCell.blockIndex
    property alias optionsMenu: codeOptionsMenu
    property bool lineWrapEnabled: false
    readonly property bool touchMode: codeRoot.editorView.touchMode
    readonly property real controlHeight: Math.max(24, codeRoot.editorView.editorFontMetricsHeight + 8)
    width: block.width
    implicitHeight: Math.max(codeCell.implicitHeight + 12, codeRoot.editorView.editorFontMetricsHeight * 2)
    radius: 4
    clip: true
    readonly property real baseLuminance: 0.2126 * activePalette.base.r
                                          + 0.7152 * activePalette.base.g
                                          + 0.0722 * activePalette.base.b
    readonly property real textLuminance: 0.2126 * activePalette.text.r
                                          + 0.7152 * activePalette.text.g
                                          + 0.0722 * activePalette.text.b
    readonly property real surfaceMix: baseLuminance < textLuminance ? 0.07 : 0.045
    color: Qt.rgba(
        activePalette.base.r * (1.0 - surfaceMix) + activePalette.text.r * surfaceMix,
        activePalette.base.g * (1.0 - surfaceMix) + activePalette.text.g * surfaceMix,
        activePalette.base.b * (1.0 - surfaceMix) + activePalette.text.b * surfaceMix,
        1.0)
    border.width: 1
    readonly property color codeTextColor: activePalette.text
    readonly property color codeBorderColor: Qt.rgba(codeTextColor.r, codeTextColor.g,
                                                     codeTextColor.b, 0.28)
    // Keep the overlay controls on the document surface rather than the code
    // surface, so their boundary remains clear even on subtle themes.
    readonly property color controlSurface: activePalette.base
    readonly property color controlHoverSurface: Qt.rgba(
        activePalette.base.r * 0.86 + activePalette.text.r * 0.14,
        activePalette.base.g * 0.86 + activePalette.text.g * 0.14,
        activePalette.base.b * 0.86 + activePalette.text.b * 0.14,
        1.0)
    border.color: codeBorderColor

    // Do not inherit the Windows inactive control palette for document UI.
    SystemPalette {
        id: activePalette
        colorGroup: SystemPalette.Active
    }

    HoverHandler {
        id: codeHoverHandler
    }

    function forceActiveFocus() { codeCell.forceActiveFocus() }

    Editor.NoteBlockTextArea {
        editorView: codeRoot.editorView
        linkPopup: codeRoot.linkEditorPopup
        id: codeCell
        property var block: codeRoot.block
        anchors.fill: parent
        anchors.margins: 6
        blockIndex: block.index
        editorField: "code"
        codeDocument: true
        syntaxLanguage: block.codeLanguage
        sourceText: block.blockText
        textFormat: TextEdit.PlainText
        wrapMode: codeRoot.lineWrapEnabled ? TextEdit.Wrap : TextEdit.NoWrap
        font.family: Qt.platform.os === "windows" ? "Consolas" : "monospace"
        font.pointSize: codeRoot.editorView.editorPointSize
        commitText: function() { codeRoot.editorView.blockModel.setBlockText(block.index, text) }
        onTextChanged: commitChangedText(activeFocus)
    }

    Item {
        id: codeOverlay
        anchors.top: parent.top
        anchors.right: parent.right
        width: copyCodeButton.width + (codeRoot.touchMode ? codeMenuButton.width : codeActions.width)
        height: codeRoot.controlHeight
        z: 2

        Editor.HoverActionStrip {
            id: codeActions
            anchors.right: copyCodeButton.left
            anchors.top: parent.top
            height: codeRoot.controlHeight
            triggerHovered: !codeRoot.touchMode
                            && (codeHoverHandler.hovered || languageSelector.popupVisible)
            fadeDuration: 480
            gapAfter: 6

            ToolButton {
                id: wrapCodeButton
                objectName: "wrapCodeButton"
                width: codeRoot.controlHeight
                height: codeRoot.controlHeight
                padding: 3
                checkable: true
                checked: codeRoot.lineWrapEnabled
                display: AbstractButton.IconOnly
                contentItem: Shared.ThemedIconImpl {
                    // Do not let a desktop theme substitute a low-resolution
                    // bitmap for the bundled symbolic SVG.
                    themeName: "__bundled__"
                    fallbackName: "text-wrap-symbolic.svg"
                    recolorFallback: true
                    fallbackTintMode: String(wrapCodeButton.palette.buttonText)
                    pixelSize: Math.max(14, Math.round(wrapCodeButton.height * 0.58))
                }
                Accessible.name: qsTr("Wrap lines")
                ToolTip.visible: hovered
                ToolTip.text: Accessible.name
                onToggled: codeRoot.lineWrapEnabled = checked

                background: Rectangle {
                    radius: codeRoot.radius
                    color: wrapCodeButton.checked || wrapCodeButton.pressed
                           ? codeRoot.controlHoverSurface : codeRoot.controlSurface
                    border.width: 1
                    border.color: codeRoot.codeBorderColor
                }
            }

            Editor.CompactPopupSelector {
                id: languageSelector
                objectName: "codeLanguageSelector"
                height: codeRoot.controlHeight
                model: codeRoot.editorView.platformBackend ? codeRoot.editorView.platformBackend.codeLanguages : []
                textRole: "name"
                valueRole: "id"
                implicitHeight: codeRoot.controlHeight
                minimumControlWidth: 48
                minimumPopupWidth: 180
                backgroundColor: codeRoot.controlSurface
                popupBackgroundColor: codeRoot.controlSurface
                hoverColor: codeRoot.controlHoverSurface
                borderColor: codeRoot.codeBorderColor

                function synchronizeLanguage() {
                    const language = codeRoot.editorView.platformBackend
                            ? codeRoot.editorView.platformBackend.canonicalCodeLanguage(codeRoot.block.codeLanguage)
                            : codeRoot.block.codeLanguage
                    currentIndex = Math.max(0, indexOfValue(language))
                }

                Component.onCompleted: synchronizeLanguage()
                onModelChanged: synchronizeLanguage()
                onActivated: function(index, value) {
                    codeRoot.editorView.blockModel.setCodeLanguage(codeRoot.block.index, value || "")
                }

                Connections {
                    target: codeRoot.block
                    ignoreUnknownSignals: true
                    function onCodeLanguageChanged() { languageSelector.synchronizeLanguage() }
                }
            }
        }

        ToolButton {
            id: codeMenuButton
            objectName: "codeMenuButton"
            visible: codeRoot.touchMode
            anchors.right: copyCodeButton.left
            anchors.top: parent.top
            width: codeRoot.controlHeight
            height: codeRoot.controlHeight
            padding: 3
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "view-more-vertical-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: String(codeMenuButton.palette.buttonText)
                pixelSize: Math.max(14, Math.round(codeMenuButton.height * 0.58))
            }
            Accessible.name: qsTr("Code block actions")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: codeRoot.openOptionsMenu()

            background: Rectangle {
                radius: codeRoot.radius
                color: codeMenuButton.pressed ? codeRoot.controlHoverSurface : codeRoot.controlSurface
                border.width: 1
                border.color: codeRoot.codeBorderColor
            }
        }

        // Copy is the primary code-block action and stays reachable without
        // hover, including on touch devices.
        ToolButton {
            id: copyCodeButton
            objectName: "copyCodeButton"
            anchors.right: parent.right
            anchors.top: parent.top
            width: codeRoot.controlHeight
            height: codeRoot.controlHeight
            padding: 3
            display: AbstractButton.IconOnly
            contentItem: Shared.ThemedIconImpl {
                themeName: "__bundled__"
                fallbackName: "edit-copy-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: String(copyCodeButton.palette.buttonText)
                pixelSize: Math.max(14, Math.round(copyCodeButton.height * 0.58))
            }
            Accessible.name: qsTr("Copy code")
            ToolTip.visible: hovered
            ToolTip.text: Accessible.name
            onClicked: {
                if (codeRoot.editorView.editorBackend)
                    codeRoot.editorView.editorBackend.copyToClipboard(codeCell.text)
            }

            background: Rectangle {
                radius: codeRoot.radius
                color: copyCodeButton.pressed ? codeRoot.controlHoverSurface
                                              : codeRoot.controlSurface
                border.width: 1
                border.color: codeRoot.codeBorderColor
            }
        }
    }

    function openOptionsMenu() {
        codeOptionsMenu.rebuild()
        const overlay = Overlay.overlay
        if (!overlay) {
            codeOptionsMenu.open()
            return
        }
        const point = codeMenuButton.mapToItem(overlay, codeMenuButton.width, codeMenuButton.height)
        const inset = 8
        const menuWidth = Math.max(1, codeOptionsMenu.width)
        const menuHeight = Math.max(1, codeOptionsMenu.height)
        const edgeInset = Math.max(inset, codeOptionsMenu.topMargin)
        const x = Math.max(edgeInset, Math.min(overlay.width - menuWidth - edgeInset, point.x - menuWidth))
        const y = Math.max(edgeInset, Math.min(overlay.height - menuHeight - edgeInset, point.y + 6))
        codeOptionsMenu.popup(overlay, x, y)
    }

    Shared.AdaptiveMenuImpl {
        id: codeOptionsMenu
        objectName: "codeOptionsMenu"

        function rebuild() {
            wrapItem.checked = codeRoot.lineWrapEnabled
            languageMenu.rebuild()
        }

        MenuItem {
            id: wrapItem
            objectName: "codeWrapMenuItem"
            checkable: true
            text: qsTr("Wrap lines")
            onTriggered: codeRoot.lineWrapEnabled = checked
        }

        Shared.AdaptiveMenuImpl {
            id: languageMenu
            objectName: "codeLanguageMenu"
            title: qsTr("Language")

            function rebuild() {
                while (count > 0) {
                    const old = takeItem(0)
                    old.destroy()
                }
                const backend = codeRoot.editorView.platformBackend
                const languages = backend ? backend.codeLanguages : []
                const current = backend
                        ? backend.canonicalCodeLanguage(codeRoot.block.codeLanguage)
                        : codeRoot.block.codeLanguage
                for (let index = 0; index < languages.length; ++index) {
                    const language = languages[index]
                    addItem(languageItemFactory.createObject(codeRoot, {
                        objectName: "codeLanguageMenuItem-" + (language.id || ""),
                        text: language.name || language.id || "",
                        languageId: language.id || "",
                        checked: (language.id || "") === current
                    }))
                }
            }
        }
    }

    Component {
        id: languageItemFactory
        MenuItem {
            property string languageId
            checkable: true
            onTriggered: codeRoot.editorView.blockModel.setCodeLanguage(codeRoot.block.index, languageId)
        }
    }
}
