#include "desktopnoteactions.h"

#include "noteeditor.h"

#include "desktopdialogs.h"

#include <QDesktopServices>
#include <QFile>
#include <QPdfWriter>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QDir>
#include <QStandardPaths>
#include <QTextDocument>

namespace AnyKeep {

DesktopNoteActions::DesktopNoteActions(QObject *parent) : QObject(parent) {}

void DesktopNoteActions::setEditor(NoteEditor *editor) { editor_ = editor; }

bool DesktopNoteActions::printNote()
{
    if (!editor_ || editor_->text().isEmpty())
        return false;

    // QtGui can render a paged document directly. Hand off the printing UI
    // to the system PDF viewer instead of linking Qt PrintSupport/Widgets.
    const int choice = DesktopDialogs::choose(tr("Print Note"),
        tr("Open a printable PDF in the system viewer, or save it as a PDF file."),
        {tr("Open for printing"), tr("Save PDF"), tr("Cancel")}, 0);
    if (choice < 0 || choice == 2)
        return false;

    QString output;
    if (choice == 1) {
        output = DesktopDialogs::getSaveFileName(nullptr, tr("Save PDF"),
            QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)).filePath(QStringLiteral("Note.pdf")),
            tr("PDF files (*.pdf)"));
        if (output.isEmpty())
            return false;
    } else {
        // The viewer opens asynchronously. Keep private, owner-only temporary
        // files alive until application shutdown, not in a shared output path.
        static QTemporaryDir printDirectory;
        if (!printDirectory.isValid()) {
            emit operationFailed(tr("Could not create a temporary print directory."));
            return false;
        }
        QTemporaryFile file(printDirectory.filePath(QStringLiteral("note-XXXXXX.pdf")));
        file.setAutoRemove(false);
        if (!file.open()) {
            emit operationFailed(tr("Could not create a temporary PDF: %1").arg(file.errorString()));
            return false;
        }
        output = file.fileName();
    }
    QFile file(output);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        emit operationFailed(tr("Could not write PDF: %1").arg(file.errorString()));
        return false;
    }
    {
        QPdfWriter writer(&file);
        writer.setResolution(96);
        QTextDocument document;
        if (editor_->isMarkdown())
            document.setMarkdown(editor_->text(), QTextDocument::MarkdownDialectGitHub);
        else
            document.setPlainText(editor_->text());
        document.print(&writer);
    }
    if (!file.flush() || file.error() != QFileDevice::NoError || file.size() == 0) {
        emit operationFailed(tr("Could not write the PDF."));
        return false;
    }
    file.close();
    if (choice == 0 && !QDesktopServices::openUrl(QUrl::fromLocalFile(output))) {
        emit operationFailed(tr("Could not open the PDF viewer. You can save the PDF instead."));
        return false;
    }
    return true;
}

bool DesktopNoteActions::exportNote()
{
    if (!editor_)
        return false;

    const QString textFilter = tr("Text files (*.txt)");
    const QString htmlFilter = tr("HTML files (*.html)");
    QStringList   filters { textFilter, htmlFilter };
    if (exportFileName_.isEmpty() || !QFile::exists(exportFileName_)) {
        exportFileName_ = DesktopDialogs::getSaveFileName(
            nullptr, tr("Export Note"), QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation),
            filters.join(QStringLiteral(";;")), &exportFilter_);
    }
    if (exportFileName_.isEmpty())
        return false;

    QString contents;
    if (exportFilter_ == htmlFilter) {
        QTextDocument document;
        if (editor_->isMarkdown())
            document.setMarkdown(editor_->text(), QTextDocument::MarkdownDialectGitHub);
        else
            document.setPlainText(editor_->text());
        contents = document.toHtml();
    } else {
        contents = editor_->text();
    }

    QFile file(exportFileName_);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        emit operationFailed(tr("Could not export the note: %1").arg(file.errorString()));
        return false;
    }
    QByteArray data = contents.toUtf8();
#ifdef Q_OS_WIN
    data.replace("\n", "\r\n");
#endif
    if (file.write(data) != data.size()) {
        emit operationFailed(tr("Could not export the note: %1").arg(file.errorString()));
        return false;
    }
    emit operationCompleted(tr("Note exported."));
    return true;
}

} // namespace AnyKeep
