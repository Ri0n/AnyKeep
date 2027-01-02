#include "editorplatformbackend.h"

#include <qsourcehighliter.h>

#include "backupdocument.h"
#include "defaults.h"
#include "localmediastore.h"
#include "medialistmodel.h"
#include "mediaviewer.h"
#include "noteblockmodel.h"
#include "noteeditor.h"
#include "notefragmentmediatransfer.h"
#include "notehighlighter.h"
#include "notetransfercontroller.h"
#include "utils.h"

#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QMimeData>
#include <QMimeDatabase>
#include <QMimeType>
#include <QPalette>
#include <QQuickTextDocument>
#include <QRunnable>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFragment>
#include <QTextLayout>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <algorithm>
#include <utility>

namespace AnyKeep {
namespace {

    int documentEnd(const QTextDocument *document) { return document ? qMax(0, document->characterCount() - 1) : 0; }

    bool isInlineMediaType(const QString &mediaType)
    {
        return mediaType.startsWith(QLatin1String("image/")) || mediaType.startsWith(QLatin1String("audio/"))
            || mediaType.startsWith(QLatin1String("video/"));
    }

    QTextCharFormat formatAt(QTextDocument *document, int position)
    {
        const int limit = documentEnd(document);
        if (!document || position < 0 || position >= limit)
            return {};
        const QTextBlock block = document->findBlock(position);
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const QTextFragment fragment = it.fragment();
            if (fragment.isValid() && fragment.contains(position))
                return fragment.charFormat();
        }
        return {};
    }

    bool isUsableImageFragment(const NoteFragment &fragment)
    {
        if (fragment.blocks.isEmpty())
            return false;
        for (const auto &block : fragment.blocks) {
            if (block.type != NoteFragmentBlockType::Media || block.media.sourceUri.isEmpty()
                || !block.media.mediaType.startsWith(QLatin1String("image/")))
                return false;
            const QUrl source(block.media.sourceUri);
            if (source.scheme().compare(QStringLiteral("anykeep-media"), Qt::CaseInsensitive) != 0)
                continue;
            bool hasMedia = false;
            for (const auto &media : fragment.media) {
                if (media.sourceUri == block.media.sourceUri && media.reference.isValid()) {
                    hasMedia = true;
                    break;
                }
            }
            if (!hasMedia)
                return false;
        }
        return true;
    }

    QStringList localImageFiles(const QMimeData *mimeData)
    {
        QStringList result;
        if (!mimeData || !mimeData->hasUrls())
            return result;
        QMimeDatabase database;
        for (const auto &url : mimeData->urls()) {
            const QString fileName = url.toLocalFile();
            if (fileName.isEmpty() || !QFileInfo(fileName).isFile())
                continue;
            if (database.mimeTypeForFile(fileName, QMimeDatabase::MatchContent)
                    .name()
                    .startsWith(QLatin1String("image/"))) {
                result.append(fileName);
            }
        }
        return result;
    }

    using CodeLanguage = QSourceHighlite::QSourceHighliter::Language;

    const QList<QPair<QString, CodeLanguage>> &codeLanguageMap()
    {
        static const QList<QPair<QString, CodeLanguage>> languages {
            { QStringLiteral("bash"), QSourceHighlite::QSourceHighliter::CodeBash },
            { QStringLiteral("c"), QSourceHighlite::QSourceHighliter::CodeC },
            { QStringLiteral("cpp"), QSourceHighlite::QSourceHighliter::CodeCpp },
            { QStringLiteral("csharp"), QSourceHighlite::QSourceHighliter::CodeCSharp },
            { QStringLiteral("cmake"), QSourceHighlite::QSourceHighliter::CodeCMake },
            { QStringLiteral("css"), QSourceHighlite::QSourceHighliter::CodeCSS },
            { QStringLiteral("go"), QSourceHighlite::QSourceHighliter::CodeGo },
            { QStringLiteral("ini"), QSourceHighlite::QSourceHighliter::CodeINI },
            { QStringLiteral("java"), QSourceHighlite::QSourceHighliter::CodeJava },
            { QStringLiteral("javascript"), QSourceHighlite::QSourceHighliter::CodeJs },
            { QStringLiteral("json"), QSourceHighlite::QSourceHighliter::CodeJSON },
            { QStringLiteral("lua"), QSourceHighlite::QSourceHighliter::CodeLua },
            { QStringLiteral("make"), QSourceHighlite::QSourceHighliter::CodeMake },
            { QStringLiteral("asm"), QSourceHighlite::QSourceHighliter::CodeAsm },
            { QStringLiteral("php"), QSourceHighlite::QSourceHighliter::CodePHP },
            { QStringLiteral("python"), QSourceHighlite::QSourceHighliter::CodePython },
            { QStringLiteral("qml"), QSourceHighlite::QSourceHighliter::CodeQML },
            { QStringLiteral("rhai"), QSourceHighlite::QSourceHighliter::CodeRhai },
            { QStringLiteral("rust"), QSourceHighlite::QSourceHighliter::CodeRust },
            { QStringLiteral("sql"), QSourceHighlite::QSourceHighliter::CodeSQL },
            { QStringLiteral("typescript"), QSourceHighlite::QSourceHighliter::CodeTypeScript },
            { QStringLiteral("v"), QSourceHighlite::QSourceHighliter::CodeV },
            { QStringLiteral("vex"), QSourceHighlite::QSourceHighliter::CodeVex },
            { QStringLiteral("xml"), QSourceHighlite::QSourceHighliter::CodeXML },
            { QStringLiteral("yaml"), QSourceHighlite::QSourceHighliter::CodeYAML },
        };
        return languages;
    }

    QString normalizedCodeLanguage(QString language)
    {
        language = language.trimmed().toLower();
        static const QHash<QString, QString> aliases {
            { QStringLiteral("sh"), QStringLiteral("bash") },
            { QStringLiteral("shell"), QStringLiteral("bash") },
            { QStringLiteral("c++"), QStringLiteral("cpp") },
            { QStringLiteral("cc"), QStringLiteral("cpp") },
            { QStringLiteral("cs"), QStringLiteral("csharp") },
            { QStringLiteral("js"), QStringLiteral("javascript") },
            { QStringLiteral("ts"), QStringLiteral("typescript") },
            { QStringLiteral("py"), QStringLiteral("python") },
            { QStringLiteral("yml"), QStringLiteral("yaml") },
            { QStringLiteral("html"), QStringLiteral("xml") },
        };
        return aliases.value(language, language);
    }

    bool sourceLanguage(const QString &language, CodeLanguage *result)
    {
        const QString normalized = normalizedCodeLanguage(language);
        for (const auto &entry : codeLanguageMap()) {
            if (entry.first == normalized) {
                if (result)
                    *result = entry.second;
                return true;
            }
        }
        return false;
    }

    class FirstLineHighlighter final : public HighlighterExtension {
    public:
        void setColor(const QColor &color) { color_ = color; }
        void reset() override {}

        void highlight(NoteHighlighter *highlighter, const QString &) override
        {
            const QTextBlock block = highlighter->currentBlock();
            if (block.position() != 0)
                return;

            QTextCharFormat format;
            format.setForeground(color_);
            format.setFontWeight(QFont::Normal);
            format.setFontItalic(false);
            format.setFontUnderline(false);
            format.setFontStrikeOut(false);
            format.setFontFixedPitch(false);
            format.setAnchor(false);
            format.setAnchorHref(QString());
            qreal pointSize = block.charFormat().font().pointSizeF();
            if (pointSize <= 0)
                pointSize = block.document()->defaultFont().pointSizeF();
            if (pointSize > 0)
                format.setFontPointSize(pointSize * 1.5);
            highlighter->addFormat(0, block.length(), format);
        }

    private:
        QColor color_;
    };

} // namespace

EditorPlatformBackend::EditorPlatformBackend(QObject *parent) : QObject(parent)
{
    setCustomSpellingDictionary(QSettings().value(QStringLiteral("editor/customSpellingDictionary")).toStringList());
    installBuiltInExtensions();
    if (qGuiApp)
        qGuiApp->installEventFilter(this);
}

EditorPlatformBackend::EditorPlatformBackend(NoteEditor *editor, QObject *parent) : EditorPlatformBackend(parent)
{
    setEditor(editor);
}

EditorPlatformBackend::~EditorPlatformBackend() = default;

bool EditorPlatformBackend::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == qGuiApp && event->type() == QEvent::ApplicationPaletteChange)
        reloadVisualSettings();
    return QObject::eventFilter(watched, event);
}

NoteEditor *EditorPlatformBackend::editor() const { return editor_.data(); }

void EditorPlatformBackend::setEditor(NoteEditor *editor)
{
    if (editor_ == editor)
        return;
    fullNoteSpellCheck_ = false;
    if (editor_)
        disconnect(editor_, nullptr, this, nullptr);
    editor_ = editor;
    // The manager and mobile views reuse their QML TextArea documents while
    // switching NoteEditor instances. Clearing here detaches the highlighters
    // after the documents have already registered and they are not guaranteed
    // to register again until the format is toggled. Stale documents remove
    // their QSyntaxHighlighter automatically when they are destroyed.
    if (editor_) {
        connect(editor_, &NoteEditor::spellCheckEnabledChanged, this, [this] {
            applySpellCheckEnabled(editor_->spellCheckEnabled());
        });
        connect(editor_, &NoteEditor::formatChanged, this, [this] {
            emit canInsertMediaChanged();
            emit canInsertAttachmentsChanged();
        });
        connect(editor_, &QObject::destroyed, this, [this] {
            editor_.clear();
            applySpellCheckEnabled(true);
            emit canInsertMediaChanged();
            emit canInsertAttachmentsChanged();
        });
    }
    applySpellCheckEnabled(editor_ ? editor_->spellCheckEnabled() : true);
    emit canInsertMediaChanged();
    emit canInsertAttachmentsChanged();
    // NotesManager switches its reusable QML documents after this C++ signal
    // handler returns. Rehighlight on the next event-loop turn, once the new
    // text and title-document bindings have settled.
    QTimer::singleShot(0, this, &EditorPlatformBackend::rehighlight);
}

bool EditorPlatformBackend::canInsertMedia() const { return editor_ && editor_->canInsertMedia(); }

bool EditorPlatformBackend::canInsertAttachments() const { return editor_ && editor_->canInsertAttachments(); }

QVariantMap EditorPlatformBackend::attachmentMimePresentation(const QString &mimeType, const QString &fileName) const
{
    QMimeDatabase database;
    QMimeType     type = database.mimeTypeForName(mimeType.section(QLatin1Char(';'), 0, 0).trimmed());
    // A missing or generic content type can be resolved from the portable
    // filename without requiring a local copy or reading the attachment.
    if (!type.isValid() || type.name() == QLatin1String("application/octet-stream")) {
        const QMimeType extensionType = database.mimeTypeForFile(fileName, QMimeDatabase::MatchExtension);
        if (extensionType.isValid() && extensionType.name() != QLatin1String("application/octet-stream"))
            type = extensionType;
    }
    if (!type.isValid())
        type = database.mimeTypeForName(QStringLiteral("application/octet-stream"));

    const QString description = type.isValid() ? type.comment() : QString();
    const QString genericIcon = type.isValid() ? type.genericIconName() : QString();
    return { { QStringLiteral("description"), description.isEmpty() ? tr("File") : description },
             { QStringLiteral("iconName"), type.isValid() ? type.iconName() : QString() },
             { QStringLiteral("genericIconName"),
               genericIcon.isEmpty() ? QStringLiteral("application-x-generic") : genericIcon },
             { QStringLiteral("mediaType"),
               type.isValid() ? type.name() : QStringLiteral("application/octet-stream") } };
}

void EditorPlatformBackend::setEditorFont(const QFont &font)
{
    if (editorFont_ == font)
        return;
    editorFont_ = font;
    emit editorFontChanged();
}

void EditorPlatformBackend::setTitleHighlightColor(const QColor &color)
{
    titleHighlightColor_ = color;
    auto title           = std::dynamic_pointer_cast<FirstLineHighlighter>(titleExtension_);
    if (!title)
        return;
    const QColor textColor = qGuiApp ? qGuiApp->palette().color(QPalette::Text) : QColor(Qt::black);
    title->setColor(Utils::mergeColors(color, textColor));
    rehighlight();
}

void EditorPlatformBackend::registerTextDocument(QQuickTextDocument *document, bool titleDocument)
{
    if (!document || !document->textDocument())
        return;
    auto *textDocument = document->textDocument();
    for (auto &registered : highlighters_) {
        if (!registered.highlighter || registered.highlighter->document() != textDocument)
            continue;
        if (registered.titleDocument != titleDocument) {
            registered.titleDocument = titleDocument;
            if (titleDocument)
                registered.highlighter->enableExtension(NoteHighlighter::Title);
            else
                registered.highlighter->disableExtension(NoteHighlighter::Title);
        }
        const bool oneShotFullSpell = spellCheckEnabled_ && fullNoteSpellCheck_ && textDocument != activeSpellDocument_;
        if (oneShotFullSpell)
            registered.highlighter->enableExtension(NoteHighlighter::SpellCheck);
        registered.highlighter->rehighlight();
        if (oneShotFullSpell)
            registered.highlighter->disableExtension(NoteHighlighter::SpellCheck);
        if (!fullNoteSpellCheck_)
            scheduleRehighlight(registered.highlighter);
        else
            emit highlightingChanged();
        return;
    }
    textDocument->setUndoRedoEnabled(false);
    auto *highlighter = new NoteHighlighter(textDocument);
    for (const auto &item : std::as_const(extensions_)) {
        const auto type = NoteHighlighter::ExtType(item.type);
        if (type == NoteHighlighter::Other)
            continue;
        highlighter->addExtension(item.extension, type);
        if ((type == NoteHighlighter::SpellCheck
             && (!spellCheckEnabled_ || (!fullNoteSpellCheck_ && textDocument != activeSpellDocument_)))
            || (type == NoteHighlighter::Title && !titleDocument)) {
            highlighter->disableExtension(type);
        }
    }
    highlighters_.append({ highlighter, titleDocument });
    highlighter->rehighlight();
    if (spellCheckEnabled_ && fullNoteSpellCheck_ && textDocument != activeSpellDocument_)
        highlighter->disableExtension(NoteHighlighter::SpellCheck);
    if (!fullNoteSpellCheck_)
        scheduleRehighlight(highlighter);
}

void EditorPlatformBackend::scheduleRehighlight(NoteHighlighter *highlighter)
{
    // A document registers while its TextArea is still loading content, so it
    // is highlighted once more on the next event-loop turn. Only the documents
    // registered meanwhile need it: a note with large tables registers a
    // document per cell, and rehighlighting every document for each of them
    // made opening such notes quadratic.
    if (!pendingRehighlights_.contains(highlighter))
        pendingRehighlights_.append(highlighter);
    if (std::exchange(rehighlightScheduled_, true))
        return;
    QTimer::singleShot(0, this, &EditorPlatformBackend::flushPendingRehighlights);
}

void EditorPlatformBackend::flushPendingRehighlights()
{
    rehighlightScheduled_ = false;
    const auto pending    = std::exchange(pendingRehighlights_, {});
    for (const auto &highlighter : pending) {
        if (highlighter)
            highlighter->rehighlight();
    }
    emit highlightingChanged();
}

void EditorPlatformBackend::registerCodeDocument(QQuickTextDocument *document, const QString &language)
{
    if (!document || !document->textDocument())
        return;

    const QString normalized = normalizedCodeLanguage(language);
    CodeLanguage  codeLanguage;
    document->textDocument()->setUndoRedoEnabled(false);
    for (auto &registered : codeHighlighters_) {
        if (registered.quickDocument != document)
            continue;
        if (!sourceLanguage(normalized, &codeLanguage)) {
            if (registered.highlighter) {
                registered.highlighter->setDocument(nullptr);
                delete registered.highlighter.data();
                registered.highlighter.clear();
            }
            registered.language.clear();
            document->textDocument()->markContentsDirty(0, document->textDocument()->characterCount());
            return;
        }
        if (!registered.highlighter)
            registered.highlighter = new QSourceHighlite::QSourceHighliter(document->textDocument());
        if (registered.language != normalized) {
            registered.language = normalized;
            static_cast<QSourceHighlite::QSourceHighliter *>(registered.highlighter.data())
                ->setCurrentLanguage(codeLanguage);
        }
        registered.highlighter->rehighlight();
        return;
    }

    RegisteredCodeHighlighter registered;
    registered.quickDocument = document;
    if (sourceLanguage(normalized, &codeLanguage)) {
        registered.language    = normalized;
        registered.highlighter = new QSourceHighlite::QSourceHighliter(document->textDocument());
        static_cast<QSourceHighlite::QSourceHighliter *>(registered.highlighter.data())
            ->setCurrentLanguage(codeLanguage);
        registered.highlighter->rehighlight();
    }
    codeHighlighters_.append(registered);
}

QString EditorPlatformBackend::canonicalCodeLanguage(const QString &language) const
{
    return normalizedCodeLanguage(language);
}

QVariantList EditorPlatformBackend::codeLanguages() const
{
    QVariantList                         result { QVariantMap { { QStringLiteral("id"), QString() },
                                                                { QStringLiteral("name"), tr("Plain text") } } };
    static const QHash<QString, QString> displayNames {
        { QStringLiteral("cpp"), QStringLiteral("C++") },
        { QStringLiteral("csharp"), QStringLiteral("C#") },
        { QStringLiteral("javascript"), QStringLiteral("JavaScript") },
        { QStringLiteral("typescript"), QStringLiteral("TypeScript") },
        { QStringLiteral("qml"), QStringLiteral("QML") },
        { QStringLiteral("json"), QStringLiteral("JSON") },
        { QStringLiteral("xml"), QStringLiteral("HTML / XML") },
        { QStringLiteral("yaml"), QStringLiteral("YAML") },
        { QStringLiteral("sql"), QStringLiteral("SQL") },
        { QStringLiteral("php"), QStringLiteral("PHP") },
        { QStringLiteral("css"), QStringLiteral("CSS") },
        { QStringLiteral("ini"), QStringLiteral("INI") },
        { QStringLiteral("cmake"), QStringLiteral("CMake") },
        { QStringLiteral("asm"), QStringLiteral("Assembly") },
    };
    for (const auto &entry : codeLanguageMap()) {
        QString name = displayNames.value(entry.first);
        if (name.isEmpty()) {
            name    = entry.first;
            name[0] = name.at(0).toUpper();
        }
        result.append(QVariantMap { { QStringLiteral("id"), entry.first }, { QStringLiteral("name"), name } });
    }
    return result;
}

QVariantList EditorPlatformBackend::spellCheckRanges(QQuickTextDocument *document)
{
    QVariantList result;
    if (!spellCheckEnabled_ || !document || !document->textDocument())
        return result;
    auto *textDocument = document->textDocument();
    // Only the focused document is checked, unless the whole note was asked for.
    if (!fullNoteSpellCheck_ && textDocument != activeSpellDocument_)
        return result;
    const auto visibleTextIsHref = [textDocument](int position) {
        const int limit = documentEnd(textDocument);
        if (position < 0 || position >= limit)
            return false;
        const QTextCharFormat format = formatAt(textDocument, position);
        const QString         href   = format.anchorHref().trimmed();
        if (!format.isAnchor() || href.isEmpty())
            return false;
        int start = position;
        while (start > 0) {
            const auto previous = formatAt(textDocument, start - 1);
            if (!previous.isAnchor() || previous.anchorHref() != href)
                break;
            --start;
        }
        int end = position + 1;
        while (end < limit) {
            const auto next = formatAt(textDocument, end);
            if (!next.isAnchor() || next.anchorHref() != href)
                break;
            ++end;
        }
        QTextCursor cursor(textDocument);
        cursor.setPosition(start);
        cursor.setPosition(end, QTextCursor::KeepAnchor);
        QString visible = cursor.selectedText().trimmed();
        visible.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
        return visible == href || (href.startsWith(QStringLiteral("mailto:")) && visible == href.mid(7))
            || (visible.startsWith(QStringLiteral("www.")) && href == QStringLiteral("https://") + visible);
    };

    for (auto block = textDocument->begin(); block.isValid(); block = block.next()) {
        if (!block.layout())
            continue;
        for (const auto &range : block.layout()->formats()) {
            if (!range.format.property(SpellCheckFormatProperty).toBool())
                continue;
            // Layout formats may still describe the previous revision of this
            // block. A spelling range must fit before its paragraph separator.
            if (range.start < 0 || range.length <= 0 || range.length > block.length() - 1 - range.start)
                continue;
            const int start = block.position() + range.start;
            if (visibleTextIsHref(start))
                continue;
            QTextCursor wordCursor(textDocument);
            wordCursor.setPosition(start);
            wordCursor.setPosition(start + range.length, QTextCursor::KeepAnchor);
            if (isCustomSpellingWord(wordCursor.selectedText()))
                continue;
            result.append(
                QVariantMap { { QStringLiteral("start"), start }, { QStringLiteral("length"), range.length } });
        }
    }
    return result;
}

void EditorPlatformBackend::setActiveSpellCheckDocument(QQuickTextDocument *document)
{
    QTextDocument *target = document ? document->textDocument() : nullptr;
    if (activeSpellDocument_ == target)
        return;

    QTextDocument *previous = activeSpellDocument_.data();
    activeSpellDocument_    = target;
    highlighters_.removeIf([](const auto &registered) { return registered.highlighter.isNull(); });
    for (const auto &registered : std::as_const(highlighters_)) {
        if (!registered.highlighter)
            continue;
        auto *registeredDocument = registered.highlighter->document();
        if (spellCheckEnabled_ && registeredDocument == target)
            registered.highlighter->enableExtension(NoteHighlighter::SpellCheck);
        else
            registered.highlighter->disableExtension(NoteHighlighter::SpellCheck);
        if (registeredDocument == target || (!fullNoteSpellCheck_ && registeredDocument == previous))
            registered.highlighter->rehighlight();
    }
    emit highlightingChanged();
}

void EditorPlatformBackend::checkSpellingInAllDocuments()
{
    if (!spellCheckEnabled_)
        return;

    fullNoteSpellCheck_ = true;
    rehighlight();
}

QStringList EditorPlatformBackend::spellingSuggestions(const QString &word) const
{
    if (!spellCheckEnabled_)
        return {};
    for (const auto &item : extensions_) {
        if (item.type != int(NoteHighlighter::SpellCheck))
            continue;
        if (auto spell = std::dynamic_pointer_cast<SpellCheckExtension>(item.extension))
            return spell->suggestions(word);
    }
    return {};
}

void EditorPlatformBackend::addToSpellingDictionary(const QString &word)
{
    QStringList words = customSpellingDictionary_;
    words.append(word);
    setCustomSpellingDictionary(words);
}

QStringList EditorPlatformBackend::customSpellingDictionary() const { return customSpellingDictionary_; }

void EditorPlatformBackend::setCustomSpellingDictionary(const QStringList &words)
{
    QStringList normalized;
    for (QString word : words) {
        word = word.trimmed();
        if (!word.isEmpty() && !normalized.contains(word, Qt::CaseInsensitive))
            normalized.append(word);
    }
    std::sort(normalized.begin(), normalized.end(),
              [](const QString &left, const QString &right) { return QString::localeAwareCompare(left, right) < 0; });
    if (normalized == customSpellingDictionary_)
        return;
    customSpellingDictionary_ = normalized;
    saveCustomSpellingDictionary();
    rehighlight();
    emit customSpellingDictionaryChanged();
}

bool EditorPlatformBackend::isCustomSpellingWord(const QString &word) const
{
    return customSpellingDictionary_.contains(word.trimmed(), Qt::CaseInsensitive);
}

void EditorPlatformBackend::saveCustomSpellingDictionary()
{
    QSettings().setValue(QStringLiteral("editor/customSpellingDictionary"), customSpellingDictionary_);
}

bool EditorPlatformBackend::insertClipboardImage(int row)
{
    if (!canInsertMedia())
        return false;
    const auto *mimeData = QGuiApplication::clipboard()->mimeData();
    if (!mimeData)
        return false;

    NoteTransferController controller;
    const auto             imported = controller.importMimeData(mimeData);
    const bool structured = imported && !imported.hasImage() && imported.sourceMimeType != QStringLiteral("text/plain")
        && !imported.fragment.blocks.isEmpty();
    if (structured)
        return false;

    if (mimeData->hasImage()) {
        const auto image = qvariant_cast<QImage>(mimeData->imageData());
        if (!image.isNull()) {
            const QString name
                = QStringLiteral("Clipboard_%1.png").arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
            return insertRasterImage(image, name, row);
        }
    }
    return insertImageMimeData(mimeData, row);
}

bool EditorPlatformBackend::insertMediaData(const QByteArray &data, const QString &name, const QString &mediaType,
                                            int row)
{
    if (!canInsertMedia() || data.isEmpty())
        return false;
    QMimeDatabase database;
    QString       validatedType = database.mimeTypeForData(data).name();
    if (validatedType == QLatin1String("application/octet-stream"))
        validatedType = mediaType;
    if (!isInlineMediaType(validatedType)) {
        emit operationFailed(tr("The selected file is not supported inline media."));
        return false;
    }
    const auto imported = LocalMediaStore::instance()->importData(data, name, validatedType);
    if (!imported) {
        emit operationFailed(imported.error);
        return false;
    }
    return insertImportedMedia({ imported.value }, row, QStringLiteral("insert-media"));
}

bool EditorPlatformBackend::insertMedia(int row)
{
    if (!canInsertMedia())
        return false;
    emit mediaInsertionRequested(row);
    return true;
}

bool EditorPlatformBackend::insertAttachmentData(const QByteArray &data, const QString &name, const QString &mediaType,
                                                 int row)
{
    if (!canInsertAttachments() || data.isEmpty())
        return false;
    const auto imported = LocalMediaStore::instance()->importData(data, name, mediaType);
    if (!imported) {
        emit operationFailed(imported.error);
        return false;
    }
    if (!editor_->insertAttachment(imported.value, row))
        return false;
    emit mediaInserted({ imported.value });
    return true;
}

bool EditorPlatformBackend::insertAttachment(int row)
{
    if (!canInsertAttachments())
        return false;
    emit attachmentInsertionRequested(row);
    return true;
}

bool EditorPlatformBackend::startImageDrag(int) { return false; }

bool EditorPlatformBackend::insertRasterImage(const QImage &image, const QString &name, int row)
{
    if (!canInsertMedia() || image.isNull())
        return false;
    QByteArray encoded;
    QBuffer    buffer(&encoded);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) {
        emit operationFailed(tr("Could not encode the image."));
        return false;
    }
    return insertMediaData(encoded, name, QStringLiteral("image/png"), row);
}

EditorPlatformBackend::FileImportChoice EditorPlatformBackend::fileImportChoice(const QString &fileName)
{
    return { tr("Store file"),
             fileName.isEmpty() ? tr("How should AnyKeep use these files?")
                                : tr("How should AnyKeep use %1?").arg(fileName),
             tr("Copying into encrypted storage makes the note independent of the original file. "
                "Keeping the file in place avoids another full copy, but the note will depend on that "
                "file remaining available and unchanged."),
             tr("Copy into encrypted storage"), tr("Keep file in place"), tr("Cancel") };
}

bool EditorPlatformBackend::insertMediaFiles(const QStringList &fileNames, int row, QString *error,
                                             MediaFileImportMode mode)
{
    if (!canInsertMedia() || fileNames.isEmpty())
        return false;
    QMimeDatabase database;
    for (const auto &fileName : fileNames) {
        const QString type = database.mimeTypeForFile(fileName, QMimeDatabase::MatchContent).name();
        if (!isInlineMediaType(type)) {
            const QString message = tr("The selected file is not supported inline media: %1").arg(fileName);
            if (error)
                *error = message;
            emit operationFailed(message);
            return false;
        }
    }

    QList<MediaReference> references;
    for (const auto &fileName : fileNames) {
        const auto imported = mode == MediaFileImportMode::KeepInPlace
            ? LocalMediaStore::instance()->referenceFile(fileName)
            : LocalMediaStore::instance()->importFile(fileName);
        if (!imported) {
            if (error)
                *error = imported.error;
            emit operationFailed(imported.error);
            return false;
        }
        references.append(imported.value);
    }
    return insertImportedMedia(references, row, QStringLiteral("insert-media"));
}

bool EditorPlatformBackend::canAcceptImageMimeData(const QMimeData *mimeData) const
{
    if (!canInsertMedia() || !mimeData)
        return false;
    NoteTransferController controller;
    const auto             imported = controller.importMimeData(mimeData);
    return (imported && (imported.hasImage() || canInsertImageFragment(imported.fragment)))
        || !localImageFiles(mimeData).isEmpty();
}

bool EditorPlatformBackend::insertImageMimeData(const QMimeData *mimeData, int row)
{
    if (!canAcceptImageMimeData(mimeData))
        return false;
    NoteTransferController controller;
    const auto             imported = controller.importMimeData(mimeData);
    if (imported && canInsertImageFragment(imported.fragment))
        return insertImageFragment(imported.fragment, row);
    if (imported && imported.hasImage()) {
        const QString name
            = QStringLiteral("Dropped_%1.png").arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss"));
        return insertRasterImage(imported.image, name, row);
    }
    return insertMediaFiles(localImageFiles(mimeData), row);
}

bool EditorPlatformBackend::canInsertImageFragment(const NoteFragment &fragment) const
{
    return canInsertMedia() && isUsableImageFragment(fragment);
}

bool EditorPlatformBackend::insertImageFragment(const NoteFragment &sourceFragment, int row)
{
    if (!editor_ || !canInsertImageFragment(sourceFragment))
        return false;

    NoteFragment          fragment = sourceFragment;
    QList<MediaReference> insertedMedia;
    if (!fragment.media.isEmpty()) {
        const auto cloned = NoteFragmentMediaTransfer::cloneForDestination(fragment, *LocalMediaStore::instance(),
                                                                           LocalMediaStore::instance());
        if (!cloned) {
            qWarning() << "Image media import failed:" << cloned.error;
            emit operationFailed(cloned.error);
            return false;
        }
        fragment      = cloned.fragment;
        insertedMedia = cloned.importedMedia;
    }

    const int insertionRow = row < 0 ? editor_->model()->rowCount() : qBound(0, row, editor_->model()->rowCount());
    editor_->beginHistoryTransaction(QStringLiteral("drop-image"));
    if (!editor_->isMarkdown())
        editor_->setMarkdown(true);
    QString    error;
    const bool inserted = editor_->model()->insertBlockFragment(insertionRow, fragment, &error);
    if (inserted && !insertedMedia.isEmpty()) {
        auto manifest = editor_->media();
        manifest.append(insertedMedia);
        editor_->setMedia(manifest);
        emit mediaInserted(insertedMedia);
    }
    editor_->endHistoryTransaction();

    if (!inserted) {
        qWarning() << "Image insertion failed:" << error;
        emit operationFailed(error);
    }
    return inserted;
}

void EditorPlatformBackend::setSpellCheckEnabled(bool enabled)
{
    if (editor_) {
        editor_->setSpellCheckEnabled(enabled);
        return;
    }
    applySpellCheckEnabled(enabled);
}

void EditorPlatformBackend::applySpellCheckEnabled(bool enabled)
{
    if (spellCheckEnabled_ == enabled)
        return;
    spellCheckEnabled_  = enabled;
    fullNoteSpellCheck_ = false;
    for (const auto &registered : std::as_const(highlighters_)) {
        if (!registered.highlighter)
            continue;
        if (enabled && registered.highlighter->document() == activeSpellDocument_)
            registered.highlighter->enableExtension(NoteHighlighter::SpellCheck);
        else
            registered.highlighter->disableExtension(NoteHighlighter::SpellCheck);
    }
    rehighlight();
    emit spellCheckEnabledChanged();
}

void EditorPlatformBackend::addHighlightExtension(const std::shared_ptr<HighlighterExtension> &extension, int type)
{
    if (!extension)
        return;
    extensions_.append({ extension, type });
    for (const auto &registered : std::as_const(highlighters_)) {
        if (!registered.highlighter || type == int(NoteHighlighter::Other))
            continue;
        const auto extensionType = NoteHighlighter::ExtType(type);
        registered.highlighter->addExtension(extension, extensionType);
        if ((extensionType == NoteHighlighter::SpellCheck
             && (!spellCheckEnabled_ || registered.highlighter->document() != activeSpellDocument_))
            || (extensionType == NoteHighlighter::Title && !registered.titleDocument)) {
            registered.highlighter->disableExtension(extensionType);
        }
    }
    rehighlight();
}

void EditorPlatformBackend::rehighlight()
{
    highlighters_.removeIf([](const auto &registered) { return registered.highlighter.isNull(); });
    for (const auto &registered : std::as_const(highlighters_)) {
        if (!registered.highlighter)
            continue;
        const bool oneShotFullSpell
            = spellCheckEnabled_ && fullNoteSpellCheck_ && registered.highlighter->document() != activeSpellDocument_;
        if (oneShotFullSpell)
            registered.highlighter->enableExtension(NoteHighlighter::SpellCheck);
        registered.highlighter->rehighlight();
        if (oneShotFullSpell)
            registered.highlighter->disableExtension(NoteHighlighter::SpellCheck);
    }
    codeHighlighters_.removeIf([](const auto &registered) { return registered.quickDocument.isNull(); });
    for (const auto &registered : std::as_const(codeHighlighters_)) {
        if (registered.highlighter)
            registered.highlighter->rehighlight();
    }
    emit highlightingChanged();
}

void EditorPlatformBackend::reloadVisualSettings()
{
    const QString serializedFont = QSettings().value(QStringLiteral("ui.default-font")).toString();
    QFont         configuredFont;
    if (serializedFont.isEmpty() || !configuredFont.fromString(serializedFont))
        configuredFont = qGuiApp ? qGuiApp->font() : QFont();
    setEditorFont(configuredFont);

    const QColor configured
        = QSettings().value(QStringLiteral("ui.title-color"), Defaults::firstLineHighlightColor()).value<QColor>();
    setTitleHighlightColor(configured);
}

bool EditorPlatformBackend::insertImportedMedia(const QList<MediaReference> &references, int row,
                                                const QString &historyKind)
{
    if (!editor_ || references.isEmpty() || !canInsertMedia())
        return false;
    editor_->beginHistoryTransaction(historyKind);
    int  insertionRow = row < 0 ? editor_->model()->rowCount() : qBound(0, row, editor_->model()->rowCount());
    bool inserted     = true;
    for (const auto &reference : references)
        inserted = editor_->insertMedia(reference, 0, 0, 0, insertionRow++) && inserted;
    editor_->endHistoryTransaction();
    return inserted;
}

void EditorPlatformBackend::clearRegisteredDocuments()
{
    for (const auto &registered : std::as_const(highlighters_)) {
        if (registered.highlighter) {
            registered.highlighter->setDocument(nullptr);
            delete registered.highlighter.data();
        }
    }
    highlighters_.clear();
    for (const auto &registered : std::as_const(codeHighlighters_)) {
        if (registered.highlighter) {
            registered.highlighter->setDocument(nullptr);
            delete registered.highlighter.data();
        }
    }
    codeHighlighters_.clear();
}

void EditorPlatformBackend::installBuiltInExtensions()
{
    titleExtension_ = std::make_shared<FirstLineHighlighter>();
    extensions_.append({ titleExtension_, int(NoteHighlighter::Title) });
    reloadVisualSettings();
}

void EditorPlatformBackend::openMedia(QObject *modelObject, const QString &token, const QUrl &componentUrl)
{
    auto *model = qobject_cast<MediaListModel *>(modelObject);
    if (!model)
        return;
    const int  row  = model->indexOf(token);
    const auto item = model->entry(row);
    if (!item.reference.isValid())
        return;
    if (MediaListModel::previewable(item.reference)) {
        if (!MediaViewer::open(*model, row, componentUrl, galleryFileActions()))
            emit operationFailed(tr("The media viewer is unavailable."));
    } else {
        openAttachmentReference(item.reference, model->sourceFactory(row));
    }
}

void EditorPlatformBackend::openAttachmentReference(const MediaReference &, MediaSourceFactory)
{
    emit operationFailed(tr("Opening attachments is unavailable."));
}

void EditorPlatformBackend::saveMediaAs(QObject *, const QString &)
{
    emit operationFailed(tr("Saving attachments is unavailable."));
}

void EditorPlatformBackend::finishMediaExport(const QString &error)
{
    mediaExportBusy_  = false;
    mediaExportError_ = error;
    emit mediaExportChanged();
    if (!error.isEmpty())
        emit operationFailed(error);
}

void EditorPlatformBackend::exportMediaCopy(MediaReference reference, MediaSourceFactory factory,
                                            const QUrl &destination)
{
    if (mediaExportBusy_)
        return;
    if (!reference.isValid() || !factory
        || (!destination.isLocalFile() && !BackupDocument::isUri(destination.toString()))) {
        finishMediaExport(tr("The media or export destination is no longer available."));
        return;
    }
    if (destination.isLocalFile()) {
        const auto      mediaRoot = QDir(Utils::anykeepDataDir()).filePath(QStringLiteral("media"));
        const QFileInfo target(destination.toLocalFile());
        const auto      inside = [](const QString &root, const QString &path) {
            if (root.isEmpty() || path.isEmpty())
                return false;
#ifdef Q_OS_WIN
            constexpr auto sensitivity = Qt::CaseInsensitive;
#else
            constexpr auto sensitivity = Qt::CaseSensitive;
#endif
            return path.compare(root, sensitivity) == 0 || path.startsWith(root + QLatin1Char('/'), sensitivity);
        };
        const auto canonicalRoot = QFileInfo(mediaRoot).canonicalFilePath();
        if (inside(QDir::cleanPath(mediaRoot), target.absoluteFilePath())
            || inside(canonicalRoot, target.dir().canonicalPath())
            || inside(canonicalRoot, target.canonicalFilePath())) {
            finishMediaExport(tr("Choose a destination outside the private media store."));
            return;
        }
    }
    LocalMediaStore::retain(reference, QStringLiteral("export"));
    mediaExportBusy_ = true;
    mediaExportError_.clear();
    emit                                  mediaExportChanged();
    const QPointer<EditorPlatformBackend> receiver(this);
    QThreadPool::globalInstance()->start(
        QRunnable::create([receiver, reference, destination, factory = std::move(factory)] {
            QString error;
            if (auto source = factory()) {
                if (destination.isLocalFile()) {
                    error = exportMediaSource(*source, reference, destination.toLocalFile());
                } else {
                    QTemporaryDir staging;
                    if (!staging.isValid())
                        error = QStringLiteral("Could not create private export staging");
                    else {
                        const auto path = QDir(staging.path()).filePath(QStringLiteral("attachment"));
                        error           = exportMediaSource(*source, reference, path);
                        if (error.isEmpty())
                            error = BackupDocument::copy(path, destination.toString(QUrl::FullyEncoded), true, {},
                                                         reference.size);
                    }
                }
            } else {
                error = QStringLiteral("The media is not fully available locally");
            }
            if (receiver)
                QMetaObject::invokeMethod(
                    receiver.data(),
                    [receiver, error] {
                        if (receiver)
                            receiver->finishMediaExport(error);
                    },
                    Qt::QueuedConnection);
        }));
}

} // namespace AnyKeep
