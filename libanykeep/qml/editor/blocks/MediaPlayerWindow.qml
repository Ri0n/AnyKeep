import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window
import "../../shared" as Shared

Window {
    id: playerWindow
    required property var viewer
    readonly property var playback: viewer.playback
    readonly property string sourceUri: viewer.sourceUri
    readonly property string mediaTitle: viewer.mediaTitle
    readonly property url previewUrl: viewer.previewUrl
    readonly property string mediaType: viewer.mediaType
    readonly property bool hasPrevious: viewer.currentIndex > 0
    readonly property bool hasNext: viewer.currentIndex + 1 < viewer.model.count
    readonly property bool image: mediaType.startsWith("image/")
    readonly property bool audio: mediaType.startsWith("audio/")
    readonly property bool video: !image && !audio
    property real imageZoom: 1.0
    property point imagePan: Qt.point(0, 0)
    objectName: "detachedMediaWindow"
    title: mediaTitle.length > 0 ? mediaTitle : qsTr("Video")
    width: 800
    height: 500
    minimumWidth: 400
    minimumHeight: 260
    color: colors.window
    SystemPalette { id: colors }

    function panImage(x, y) {
        const limitX = Math.max(0, (poster.paintedWidth * imageZoom - poster.width) / 2)
        const limitY = Math.max(0, (poster.paintedHeight * imageZoom - poster.height) / 2)
        imagePan = Qt.point(Math.max(-limitX, Math.min(limitX, x)),
                            Math.max(-limitY, Math.min(limitY, y)))
    }
    Connections {
        target: viewer
        function onCurrentChanged() {
            playerWindow.imageZoom = 1
            playerWindow.imagePan = Qt.point(0, 0)
        }
        ignoreUnknownSignals: true
    }

    Shortcut {
        sequences: [StandardKey.Cancel, "Back"]
        context: Qt.WindowShortcut
        enabled: !surface.fullScreen
        onActivated: playerWindow.close()
    }
    QtObject {
        id: adapter
        readonly property var playback: playerWindow.playback
        readonly property bool video: playerWindow.video
        readonly property bool audio: playerWindow.audio
        readonly property bool visual: !playerWindow.audio
        readonly property bool current: !!playback
        readonly property bool playing: !!playback && playback.playing
        readonly property bool loading: !!playback && playback.loading
        readonly property real knownDuration: playback ? playback.duration : 0
        readonly property bool selected: false
        readonly property bool canTranscribe: false
        readonly property bool canEditTitle: false
        property bool titleEditing: false
        readonly property bool transcribing: false
        readonly property bool transcriptionBlocked: false
        readonly property var syncStatus: ({ valid: false, progress: 0, state: 0 })
        readonly property var block: QtObject {
            readonly property int index: -1
            readonly property string url: playerWindow.sourceUri
            readonly property string alt: playerWindow.mediaTitle
            readonly property string mediaTranscript: ""
        }
        readonly property var editorView: QtObject {
            readonly property bool touchMode: Qt.platform.os === "android"
            readonly property var editorBackend: null
            property bool mediaTitleEditorFocused: false
            readonly property color documentCardColor: colors.alternateBase
            readonly property color documentTextColor: colors.text
            readonly property color documentSecondaryTextColor: colors.placeholderText
        }
        function selectAndFocus() { content.forceActiveFocus() }
        function handleNavigationKey(event) { return false }
        function formatTime(ms) {
            const seconds = Math.max(0, Math.floor(ms / 1000))
            return Math.floor(seconds / 60) + ":" + (seconds % 60 < 10 ? "0" : "") + seconds % 60
        }
        function openVideoFullScreen() { surface.openFullScreen() }
        function openMediaContextMenu() { windowMenu.popup() }
    }
    FocusScope {
        id: content
        anchors.fill: parent
        focus: true
        Keys.onSpacePressed: if (playback) playback.toggle(sourceUri)
        Keys.onLeftPressed: {
            if (viewer.model.count > 1) {
                if (hasPrevious) viewer.select(viewer.currentIndex - 1)
            } else if (playback) playback.seek(sourceUri, Math.max(0, playback.position - 5000))
        }
        Keys.onRightPressed: {
            if (viewer.model.count > 1) {
                if (hasNext) viewer.select(viewer.currentIndex + 1)
            } else if (playback) playback.seek(sourceUri, playback.position + 5000)
        }
        Keys.onPressed: function(event) {
            if (playerWindow.video && event.key === Qt.Key_F && !event.modifiers) {
                if (!event.isAutoRepeat)
                    surface.openFullScreen()
                event.accepted = true
            }
        }
        Item {
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: transport.top
            clip: true

            WheelHandler {
                id: galleryWheel
                target: null
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                enabled: !surface.fullScreen
                property real remainder: 0
                property bool controlMode: false
                onWheel: function(event) {
                    const control = (event.modifiers & Qt.ControlModifier) !== 0
                    const delta = event.angleDelta.y || event.pixelDelta.y * 3
                    if (!delta || (event.modifiers & ~Qt.ControlModifier))
                        return
                    event.accepted = true
                    if (controlMode !== control || (remainder && Math.sign(remainder) !== Math.sign(delta)))
                        remainder = 0
                    controlMode = control
                    if (control && playerWindow.image) {
                        playerWindow.imageZoom = Math.max(1, Math.min(8, playerWindow.imageZoom * Math.pow(1.2, delta / 120)))
                        playerWindow.panImage(playerWindow.imagePan.x, playerWindow.imagePan.y)
                        return
                    }
                    remainder += delta
                    const steps = Math.trunc(remainder / 120)
                    remainder -= steps * 120
                    if (!steps)
                        return
                    if (control) {
                        if (playback && playback.duration > 0)
                            playback.seek(sourceUri, Math.max(0, Math.min(playback.duration, playback.position + steps * 5000)))
                    } else {
                        const row = Math.max(0, Math.min(viewer.model.count - 1, viewer.currentIndex - steps))
                        if (row !== viewer.currentIndex)
                            viewer.select(row)
                    }
                }
            }
            Image {
                id: poster
                objectName: "detachedMediaPreview"
                width: parent.width
                height: parent.height
                anchors.centerIn: parent
                anchors.horizontalCenterOffset: playerWindow.image ? playerWindow.imagePan.x : 0
                anchors.verticalCenterOffset: playerWindow.image ? playerWindow.imagePan.y : 0
                scale: playerWindow.image ? playerWindow.imageZoom : 1
                onWidthChanged: playerWindow.panImage(playerWindow.imagePan.x, playerWindow.imagePan.y)
                onHeightChanged: playerWindow.panImage(playerWindow.imagePan.x, playerWindow.imagePan.y)
                source: playerWindow.image || String(playerWindow.previewUrl).startsWith("image://anykeep-media/")
                        || String(playerWindow.previewUrl).startsWith("data:image/jpeg;base64,")
                        ? playerWindow.previewUrl : ""
                fillMode: Image.PreserveAspectFit
                visible: playerWindow.image || (playerWindow.video && playback && !playback.hasVideoFrame)
                asynchronous: true
            }
            Shared.ThemedIconImpl {
                anchors.centerIn: parent
                visible: playerWindow.video && playback && !playback.hasVideoFrame && poster.status !== Image.Ready
                themeName: "__bundled__"
                fallbackName: "video-x-generic-symbolic.svg"
                recolorFallback: true
                fallbackTintMode: String(colors.placeholderText)
                pixelSize: 64
            }
            Loader {
                id: surface
                anchors.fill: parent
                active: playerWindow.video
                source: active ? "MediaVideoSurface.qml" : ""
                readonly property bool fullScreen: item ? item.fullScreen : false
                function openFullScreen() { if (item) item.openFullScreen() }
                onLoaded: item.mediaBlock = adapter
                Binding {
                    target: surface.item
                    property: "playback"
                    value: playerWindow.playback
                    when: !!surface.item
                }
            }
            Label {
                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.margins: 8
                padding: 6
                text: playerWindow.mediaTitle
                visible: playerWindow.video && playback && !playback.playing && text.length > 0
                color: "white"
                background: Rectangle { radius: 4; color: "#a0000000" }
            }
            DragHandler {
                readonly property bool panning: playerWindow.image && playerWindow.imageZoom > 1
                property point startPan: Qt.point(0, 0)
                enabled: !surface.fullScreen && (panning || viewer.model.count > 1)
                target: null
                xAxis.enabled: true
                yAxis.enabled: panning
                onActiveChanged: {
                    if (active)
                        startPan = playerWindow.imagePan
                    else if (!panning && Math.abs(translation.x) > 60)
                        viewer.select(viewer.currentIndex + (translation.x < 0 ? 1 : -1))
                }
                onTranslationChanged: {
                    if (active && panning)
                        playerWindow.panImage(startPan.x + translation.x, startPan.y + translation.y)
                }
            }
            VideoTapHandler {
                enabled: playerWindow.video && !!playback && !surface.fullScreen
                onClicked: {
                    content.forceActiveFocus()
                    playback.toggle(sourceUri)
                }
                onDoubleClicked: surface.openFullScreen()
            }
            Label {
                anchors.centerIn: parent
                width: Math.min(implicitWidth, Math.max(0, parent.width - 32))
                padding: 8
                text: viewer.errorString || (viewer.fileActions ? viewer.fileActions.mediaExportError : "")
                    || (playback ? playback.errorString : (poster.status === Image.Error ? qsTr("Image unavailable") : ""))
                visible: text.length > 0
                wrapMode: Text.Wrap
                color: colors.text
                background: Rectangle { color: colors.base; radius: 4 }
            }
        }
        MediaTransportControls {
            id: transport
            mediaBlock: adapter
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: galleryNavigation.top
            visible: !playerWindow.image
            height: visible ? implicitHeight : 0
        }
        RowLayout {
            id: galleryNavigation
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            visible: viewer.model.count > 1 || !!viewer.fileActions
            height: visible ? implicitHeight : 0
            ToolButton {
                text: "‹"
                Accessible.name: qsTr("Previous file")
                enabled: hasPrevious
                onClicked: viewer.select(viewer.currentIndex - 1)
            }
            Label {
                Layout.fillWidth: true
                horizontalAlignment: Text.AlignHCenter
                text: (viewer.currentIndex + 1) + " / " + viewer.model.count
            }
            ToolButton {
                text: "›"
                Accessible.name: qsTr("Next file")
                enabled: hasNext
                onClicked: viewer.select(viewer.currentIndex + 1)
            }
            Button {
                text: viewer.fileActions && viewer.fileActions.mediaExportBusy ? qsTr("Saving…") : qsTr("Save As…")
                visible: !!viewer.fileActions
                enabled: visible && !viewer.fileActions.mediaExportBusy
                    && viewer.model.fileInfo(viewer.currentToken).localAvailable
                onClicked: viewer.fileActions.saveMediaAs(viewer.model, viewer.currentToken)
            }
        }
    }
    Shared.AdaptiveMenuImpl {
        id: windowMenu
        MenuItem {
            text: playback && playback.playing ? qsTr("Pause") : qsTr("Play")
            enabled: !!playback
            onTriggered: playback.toggle(sourceUri)
        }
        MenuItem {
            text: qsTr("Close player")
            onTriggered: playerWindow.close()
        }
    }
}
