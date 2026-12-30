import QtQuick
import QtQuick.Dialogs

FolderDialog {
    onAccepted: desktopDialogRequest.completeFile(selectedFolder, -1)
    onRejected: desktopDialogRequest.completeChoice(-1)
}
