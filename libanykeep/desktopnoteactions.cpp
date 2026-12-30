#include "desktopnoteactions.h"

#include "noteeditor.h"

#include "desktopdialogs.h"
#include "desktop/printservice.h"

#include <QGuiApplication>
#include <QFile>
#include <QStandardPaths>
#include <QTextDocument>

namespace AnyKeep {

DesktopNoteActions::DesktopNoteActions(QObject *parent) : QObject(parent), printService_(new PrintService(this))
{
    connect(printService_, &PrintService::failed, this, &DesktopNoteActions::operationFailed);
}

void DesktopNoteActions::setEditor(NoteEditor *editor) { editor_ = editor; }

bool DesktopNoteActions::printNote()
{
    if (!editor_ || editor_->text().isEmpty())
        return false;

    QTextDocument document;
    if (editor_->isMarkdown())
        document.setMarkdown(editor_->text(), QTextDocument::MarkdownDialectGitHub);
    else
        document.setPlainText(editor_->text());
    return printService_->print(document, QGuiApplication::focusWindow());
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
