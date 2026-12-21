#ifndef ANYKEEP_EDITORPLATFORMBACKEND_H
#define ANYKEEP_EDITORPLATFORMBACKEND_H

#include "anykeep_export.h"
#include "highlighterext.h"
#include "mediareference.h"
#include "mediasource.h"

#include <QByteArray>
#include <QColor>
#include <QFont>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QSyntaxHighlighter>
#include <QVariantList>
#include <QVariantMap>
#include <QUrl>
#include <memory>

class QImage;
class QMimeData;
class QQuickTextDocument;
class QTextDocument;

namespace AnyKeep {

class NoteEditor;
class NoteHighlighter;
struct NoteFragment;

// UI-neutral editor integration shared by desktop and mobile shells.  It owns
// document decoration, spell checking, and media insertion; platform adapters
// only provide pickers, drag-and-drop, printing, and other OS-specific actions.
class ANYKEEP_EXPORT EditorPlatformBackend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool spellCheckEnabled READ spellCheckEnabled WRITE setSpellCheckEnabled NOTIFY spellCheckEnabledChanged)
    Q_PROPERTY(bool canInsertMedia READ canInsertMedia NOTIFY canInsertMediaChanged)
    Q_PROPERTY(bool canInsertAttachments READ canInsertAttachments NOTIFY canInsertAttachmentsChanged)
    Q_PROPERTY(QVariantList codeLanguages READ codeLanguages CONSTANT)
    Q_PROPERTY(QObject *galleryFileActions READ galleryFileActions CONSTANT)
    Q_PROPERTY(bool mediaExportBusy READ mediaExportBusy NOTIFY mediaExportChanged)
    Q_PROPERTY(QString mediaExportError READ mediaExportError NOTIFY mediaExportChanged)
    Q_PROPERTY(QFont editorFont READ editorFont WRITE setEditorFont NOTIFY editorFontChanged)

public:
    enum class MediaFileImportMode { CopyIntoStore, KeepInPlace };
    struct FileImportChoice {
        QString title, question, explanation, copy, keep, cancel;
    };
    static FileImportChoice fileImportChoice(const QString &fileName = {});

    explicit EditorPlatformBackend(QObject *parent = nullptr);
    EditorPlatformBackend(NoteEditor *editor, QObject *parent = nullptr);
    ~EditorPlatformBackend() override;

    NoteEditor *editor() const;
    void        setEditor(NoteEditor *editor);

    bool  spellCheckEnabled() const { return spellCheckEnabled_; }
    bool  canInsertMedia() const;
    bool  canInsertAttachments() const;
    QFont editorFont() const { return editorFont_; }

    Q_INVOKABLE void         registerTextDocument(QQuickTextDocument *document, bool titleDocument);
    Q_INVOKABLE void         registerCodeDocument(QQuickTextDocument *document, const QString &language);
    Q_INVOKABLE QString      canonicalCodeLanguage(const QString &language) const;
    Q_INVOKABLE QVariantList codeLanguages() const;
    // Localized MIME description and freedesktop icon names for file cards.
    Q_INVOKABLE QVariantMap  attachmentMimePresentation(const QString &mimeType, const QString &fileName) const;
    Q_INVOKABLE QVariantList spellCheckRanges(QQuickTextDocument *document);
    Q_INVOKABLE void         setActiveSpellCheckDocument(QQuickTextDocument *document);
    Q_INVOKABLE void         checkSpellingInAllDocuments();
    Q_INVOKABLE QStringList  spellingSuggestions(const QString &word) const;
    Q_INVOKABLE void         addToSpellingDictionary(const QString &word);
    Q_INVOKABLE QStringList  customSpellingDictionary() const;
    Q_INVOKABLE void         setCustomSpellingDictionary(const QStringList &words);
    Q_INVOKABLE bool         insertClipboardImage(int row = -1);
    Q_INVOKABLE bool         insertMediaData(const QByteArray &data, const QString &name, const QString &mediaType,
                                             int row = -1);
    Q_INVOKABLE virtual bool insertMedia(int row = -1);
    Q_INVOKABLE bool         insertAttachmentData(const QByteArray &data, const QString &name, const QString &mediaType,
                                                  int row = -1);
    Q_INVOKABLE virtual bool insertAttachment(int row = -1);
    Q_INVOKABLE virtual bool startImageDrag(int row);
    virtual QObject *galleryFileActions() { return this; }
    Q_INVOKABLE void openMedia(QObject *model, const QString &token, const QUrl &componentUrl);
    Q_INVOKABLE virtual void saveMediaAs(QObject *model, const QString &token);
    bool mediaExportBusy() const { return mediaExportBusy_; }
    QString mediaExportError() const { return mediaExportError_; }

    bool insertRasterImage(const QImage &image, const QString &name, int row = -1);
    bool insertMediaFiles(const QStringList &fileNames, int row = -1, QString *error = nullptr,
                          MediaFileImportMode mode = MediaFileImportMode::CopyIntoStore);
    bool canAcceptImageMimeData(const QMimeData *mimeData) const;
    bool insertImageMimeData(const QMimeData *mimeData, int row = -1);
    bool canInsertImageFragment(const NoteFragment &fragment) const;
    bool insertImageFragment(const NoteFragment &fragment, int row = -1);

    void             setSpellCheckEnabled(bool enabled);
    void             setEditorFont(const QFont &font);
    void             setTitleHighlightColor(const QColor &color);
    void             addHighlightExtension(const std::shared_ptr<HighlighterExtension> &extension, int type);
    Q_INVOKABLE void rehighlight();
    void             reloadVisualSettings();

signals:
    void spellCheckEnabledChanged();
    void customSpellingDictionaryChanged();
    void canInsertMediaChanged();
    void canInsertAttachmentsChanged();
    void editorFontChanged();
    void highlightingChanged();
    void mediaInserted(const QList<MediaReference> &references);
    void mediaInsertionRequested(int row);
    void attachmentInsertionRequested(int row);
    void operationFailed(const QString &message);
    void mediaExportChanged();

protected:
    virtual void openAttachmentReference(const MediaReference &reference, MediaSourceFactory offlineSource = {});
    void exportMediaCopy(MediaReference reference, MediaSourceFactory factory, const QUrl &destination);
    bool eventFilter(QObject *watched, QEvent *event) override;

    QPointer<NoteEditor> editor_;

private:
    void finishMediaExport(const QString &error);
    bool mediaExportBusy_ { false };
    QString mediaExportError_;
    struct HighlightExtension {
        std::shared_ptr<HighlighterExtension> extension;
        int                                   type;
    };
    struct RegisteredHighlighter {
        QPointer<NoteHighlighter> highlighter;
        bool                      titleDocument;
    };
    struct RegisteredCodeHighlighter {
        QPointer<QSyntaxHighlighter> highlighter;
        QPointer<QQuickTextDocument> quickDocument;
        QString                      language;
    };

    bool insertImportedMedia(const QList<MediaReference> &references, int row, const QString &historyKind);
    void clearRegisteredDocuments();
    void applySpellCheckEnabled(bool enabled);
    void scheduleRehighlight(NoteHighlighter *highlighter);
    void flushPendingRehighlights();
    void installBuiltInExtensions();
    bool isCustomSpellingWord(const QString &word) const;
    void saveCustomSpellingDictionary();

    QList<HighlightExtension>             extensions_;
    QList<RegisteredHighlighter>          highlighters_;
    QList<RegisteredCodeHighlighter>      codeHighlighters_;
    std::shared_ptr<HighlighterExtension> titleExtension_;
    QStringList                           customSpellingDictionary_;
    QFont                                 editorFont_;
    QColor                                titleHighlightColor_;
    bool                                  spellCheckEnabled_ { true };
    bool                                  fullNoteSpellCheck_ { false };
    QPointer<QTextDocument>               activeSpellDocument_;
    QList<QPointer<NoteHighlighter>>      pendingRehighlights_;
    bool                                  rehighlightScheduled_ { false };
};

} // namespace AnyKeep

#endif // ANYKEEP_EDITORPLATFORMBACKEND_H
