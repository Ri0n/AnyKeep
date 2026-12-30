import QtQuick
import QtQuick.Dialogs

FileDialog {
    required property bool saving
    property int filterIndex: 0
    fileMode: saving ? FileDialog.SaveFile : FileDialog.OpenFile
    selectedNameFilter.index: filterIndex
    defaultSuffix: saving && selectedNameFilter.extensions.length > 0
                   && !/[*?]/.test(selectedNameFilter.extensions[0])
                   ? selectedNameFilter.extensions[0] : ""
    onAccepted: desktopDialogRequest.completeFile(selectedFile, selectedNameFilter.index)
    onRejected: desktopDialogRequest.completeChoice(-1)
}
