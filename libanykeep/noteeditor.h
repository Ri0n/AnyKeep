#ifndef NOTEEDITOR_H
#define NOTEEDITOR_H

#include "anykeep_export.h"
#include "draftstore.h"
#include "note.h"
#include "notefragment.h"
#include <QHash>
#include <QUrl>

#include <QObject>
#include <QPointer>
#include <QUuid>
#include <QVariantMap>

#include <memory>
#include <utility>

class QQuickTextDocument;
class QQuickWindow;

namespace AnyKeep {

class MediaPlaybackController;
class MediaSyncController;
class DraftManager;
class NoteBlockModel;
class NoteDocumentHistory;

class ANYKEEP_EXPORT NoteEditor final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    Q_PROPERTY(bool markdown READ isMarkdown WRITE setMarkdown NOTIFY formatChanged)
    Q_PROPERTY(bool dirty READ isDirty NOTIFY dirtyChanged)
    Q_PROPERTY(QString errorString READ errorString NOTIFY errorStringChanged)
    Q_PROPERTY(QString draftId READ draftIdString CONSTANT)
    Q_PROPERTY(QString storageId READ storageId NOTIFY identityChanged)
    Q_PROPERTY(QString noteId READ noteId NOTIFY identityChanged)
    Q_PROPERTY(QString folderId READ folderIdString NOTIFY folderIdChanged)
    Q_PROPERTY(bool favorite READ isFavorite WRITE setFavorite NOTIFY favoriteChanged)
    Q_PROPERTY(bool favoriteSupported READ supportsFavorite NOTIFY storageCapabilitiesChanged)
    Q_PROPERTY(bool supportsMedia READ supportsMedia NOTIFY storageCapabilitiesChanged)
    Q_PROPERTY(bool canInsertMedia READ canInsertMedia NOTIFY storageCapabilitiesChanged)
    Q_PROPERTY(bool canInsertAttachments READ canInsertAttachments NOTIFY storageCapabilitiesChanged)
    Q_PROPERTY(QObject *blockModel READ blockModel CONSTANT)
    Q_PROPERTY(QObject *mediaPlayback READ mediaPlayback CONSTANT)
    Q_PROPERTY(QObject *mediaSync READ mediaSync CONSTANT)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoStateChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoStateChanged)
    Q_PROPERTY(QString undoText READ undoText NOTIFY undoStateChanged)
    Q_PROPERTY(QString redoText READ redoText NOTIFY undoStateChanged)

public:
    enum class LoadPolicy {
        ResetHistory,
        RecordFormatConversion,
        HistoryRestore,
        ReplaceContent,
    };
    Q_ENUM(LoadPolicy)

    explicit NoteEditor(const Note &note = {}, const QUuid &draftId = {}, QObject *parent = nullptr);
    NoteEditor(const Note &note, DraftManager &drafts, const QUuid &draftId = {}, QObject *parent = nullptr);
    ~NoteEditor() override;

    Note    note() const;
    QUuid   draftId() const { return draftId_; }
    QString draftIdString() const { return draftId_.toString(QUuid::WithoutBraces); }
    QString storageId() const { return note_.storageId(); }
    QString noteId() const { return note_.id(); }
    QString folderIdString() const
    {
        const auto id = folderId();
        return id.isNull() ? QString() : id.toString(QUuid::WithoutBraces);
    }
    bool                  supportsMedia() const;
    bool                  canInsertMedia() const;
    bool                  canInsertAttachments() const;
    QString               text() const { return text_; }
    QString               displayTitle() const;
    bool                  isMarkdown() const { return format_ != Note::PlainText; }
    Note::Format          format() const { return format_; }
    bool                  isDirty() const { return dirty_; }
    bool                  spellCheckEnabled() const { return spellCheckEnabled_; }
    void                  setSpellCheckEnabled(bool enabled);
    QUuid                 folderId() const { return note_.folderId(); }
    bool                  isFavorite() const { return note_.isFavorite(); }
    bool                  supportsFavorite() const;
    bool                  hasPersistedDraft() const { return draftPersisted_; }
    bool                  folderUserOverride() const { return folderUserOverride_; }
    QString               errorString() const { return errorString_; }
    QObject              *blockModel() const;
    QObject              *mediaPlayback() const;
    QObject              *mediaSync() const;
    NoteBlockModel       *model() const { return model_; }
    QList<MediaReference> media() const { return media_; }
    /** Original filename of a media reference, independent of editable media title. */
    Q_INVOKABLE QString mediaFileName(const QString &sourceUri) const;
    bool                canUndo() const;
    bool                canRedo() const;
    QString             undoText() const;
    QString             redoText() const;
    bool                historyInTransaction() const;

    void             setMedia(const QList<MediaReference> &media);
    bool             insertMedia(const MediaReference &reference, qint64 durationMs = 0, int width = 0, int height = 0,
                                 int row = -1, const QString &title = {});
    bool             insertAttachment(const MediaReference &reference, int row = -1);
    bool             removeAttachmentById(const QUuid &id);
    Q_INVOKABLE bool setMediaTranscript(int row, const QString &transcript);
    Q_INVOKABLE bool convertAttachmentToImage(int row);
    Q_INVOKABLE bool convertImageToAttachment(int row);
    void             setFolderId(const QUuid &folderId);
    void             setFavorite(bool favorite);
    /** Add a canonical tag line without replacing an active Markdown document. */
    bool                    addTag(const QString &name);
    Q_INVOKABLE QStringList availableTagNames() const;
    /** Preserves a direct user folder choice against automatic routing rules. */
    void setFolderUserOverride(bool enabled = true) { folderUserOverride_ = enabled; }
    /** Marks the current folder metadata as durably stored without touching document content. */
    void markFolderPersisted(const QUuid &folderId);
    void loadDocument(const QString &contents, Note::Format format, LoadPolicy policy = LoadPolicy::ResetHistory);
    void resetContent(const QString &text, Note::Format format);
    void resetHistory();
    bool reloadNewerDraft();
    bool acceptsStorageRefresh() const { return !localEditsStarted_ && !draftPersisted_ && !dirty_; }
    bool applyStorageRefresh(const Note &note);
    /** Changes persistence target while keeping the same live document/draft identity. */
    bool retargetStorage(const QString &destinationStorageId);

    /** Adds another UI lease to this shared live note model. */
    void acquireViewLease();
    int  viewLeaseCount() const { return viewLeases_; }

    Q_INVOKABLE void        registerEditorView(QObject *view);
    Q_INVOKABLE void        unregisterEditorView(QObject *view);
    Q_INVOKABLE void        registerCodeFenceInput(QObject *item);
    Q_INVOKABLE void        beginHistoryTransaction(const QString &kind, const QVariantMap &beforeView = {});
    Q_INVOKABLE void        endHistoryTransaction(const QVariantMap &afterView = {});
    Q_INVOKABLE void        updateHistoryViewState(const QVariantMap &viewState, bool breakMerge = false);
    Q_INVOKABLE bool        undo();
    Q_INVOKABLE bool        redo();
    Q_INVOKABLE void        copyToClipboard(const QString &text);
    Q_INVOKABLE void        copyMarkdownToClipboard(const QString &markdown);
    Q_INVOKABLE void        copyMarkdownAsPlainTextToClipboard(const QString &markdown);
    Q_INVOKABLE void        copyDocumentToClipboard();
    Q_INVOKABLE bool        copySelectionToClipboard(const QVariantList &ranges);
    Q_INVOKABLE bool        copyBlockToClipboard(int row);
    Q_INVOKABLE bool        copySelectionAsMarkdownToClipboard(const QVariantList &ranges);
    Q_INVOKABLE bool        copyTextToPrimarySelection(const QString &text);
    Q_INVOKABLE bool        copyMarkdownToPrimarySelection(const QString &markdown);
    Q_INVOKABLE bool        copySelectionToPrimarySelection(const QVariantList &ranges);
    Q_INVOKABLE QVariantMap deleteSelection(const QVariantList &ranges);
    Q_INVOKABLE QVariantMap convertSelectionToList(const QVariantList &ranges, int type, bool backwards);
    Q_INVOKABLE QVariantMap replaceListSelectionWithText(const QVariantList &ranges, int focusBlock, int focusItem,
                                                         const QString &text);
    Q_INVOKABLE QVariantMap replaceListSelectionFromClipboard(const QVariantList &ranges, int focusBlock,
                                                              int focusItem);
    Q_INVOKABLE QVariantMap convertSelectionToCodeBlock(const QVariantList &ranges, const QString &plainText,
                                                        const QString &language = QString());
    Q_INVOKABLE int  insertDroppedCodeBlock(int row, const QString &before, const QString &after, const QString &text,
                                            const QString &language);
    Q_INVOKABLE int  insertPlainText(QQuickTextDocument *document, int start, int end, const QString &text);
    Q_INVOKABLE int  pastePlainText(QQuickTextDocument *document, int start, int end);
    Q_INVOKABLE int  pastePrimarySelection(QQuickTextDocument *document, int start, int end);
    Q_INVOKABLE void normalizePastedTextFormats(QQuickTextDocument *document, int start, int end) const;
    Q_INVOKABLE QVariantMap pasteStructuredFromClipboard(QQuickTextDocument *document, int row, int start, int end);
    Q_INVOKABLE QVariantMap pasteTableFromClipboard(int row, int cell);
    Q_INVOKABLE QVariantMap pasteListFromClipboard(QQuickTextDocument *document, int row, int item, int start, int end);
    Q_INVOKABLE QVariantMap resolveNoteLink(const QString &href) const;
    Q_INVOKABLE QVariantMap linkInfo(QQuickTextDocument *document, int start, int end) const;
    Q_INVOKABLE int         setLink(QQuickTextDocument *document, int start, int end, const QString &href);
    Q_INVOKABLE bool        primaryModifierPressed() const;
    Q_INVOKABLE int         applyInlineFormat(QQuickTextDocument *document, int start, int end, const QString &style);
    Q_INVOKABLE bool        inlineFormatEnabled(QQuickTextDocument *document, int position, const QString &style) const;
    Q_INVOKABLE bool        setInlineFormat(QQuickTextDocument *document, int start, int end, const QString &style,
                                            bool enabled);
    Q_INVOKABLE void        applyInlineHtmlFormatting(QQuickTextDocument *document) const;
    // Markdown import gives inline code a fixed size taken from the font at
    // import time. Gives it the size a fresh import would after a font change.
    Q_INVOKABLE void  refreshInlineCodeSize(QQuickTextDocument *document) const;
    Q_INVOKABLE qreal intrinsicTextWidth(QQuickTextDocument *document) const;
    // Widths of table cell text: "natural" unwrapped, and "word", the
    // longest word, i.e. the narrowest width that wraps between words only.
    Q_INVOKABLE QVariantMap textWidths(QQuickTextDocument *document) const;
    // pointSize, when positive, replaces the font's size, as table cells do.
    Q_INVOKABLE QVariantList markdownCellWidths(const QStringList &markdown, const QFont &font, qreal pointSize,
                                                int boldCount) const;
    Q_INVOKABLE QString      markdownText(QQuickTextDocument *document) const;
    Q_INVOKABLE QString      markdownTableCellText(QQuickTextDocument *document) const;
    Q_INVOKABLE QString      markdownSelection(QQuickTextDocument *document, int start, int end) const;
    Q_INVOKABLE QVariantMap  renderedSelection(const QString &markdown, int start, int end) const;
    Q_INVOKABLE QString      formatRenderedSelection(const QString &markdown, int start, int end, const QString &style,
                                                     bool tableCell);
    void                     breakHistoryMerge();

public slots:
    void setText(const QString &text);
    void setMarkdown(bool markdown);
    bool save();
    bool close();
    bool discardDraft();
    bool discardAndClose();
    /**
     * Closes every view lease for an external lifecycle operation without
     * mutating DraftStore. DraftManager remains the sole owner of the pending
     * publish/transfer/delete record.
     */
    bool releaseViewsForLifecycleMutation();

signals:
    void externalCloseRequested();
    /** All logical view leases are released; registry aliases may be dropped. */
    void allViewsClosed();
    /** No logical leases and no registered UI object still references this model. */
    void disposable();
    void identityChanged();
    void storageCapabilitiesChanged();
    void textChanged();
    void formatChanged();
    void dirtyChanged();
    void spellCheckEnabledChanged();
    void errorStringChanged();
    void folderIdChanged();
    void favoriteChanged();
    void mediaChanged(const QList<MediaReference> &media);
    void mediaInserted(const QList<MediaReference> &media);
    void documentLoaded(bool formatChanged, bool formatConversion);
    void undoStateChanged();
    void historyDocumentRestored(bool formatChanged);

private:
    friend class DraftManager;
    bool                           eventFilter(QObject *watched, QEvent *event) override;
    void                           updateShortcutWindows();
    void                           attachStorageContext(const Note &context);
    void                           detachStorageContextForRecovery();
    void                           loadFromNote();
    void                           adoptEditingDraft(const DraftRecord &draft);
    QObject                       *activeEditorView() const;
    void                           emitDisposableIfUnused();
    QVariantMap                    captureEditorViewState() const;
    void                           prepareEditorViewForHistoryRestore();
    void                           scheduleEditorViewRestore(const QVariantMap &viewState);
    void                           restoreScalarField(int blockIndex, int role, int fieldIndex, const QString &value);
    void                           updateMediaPreviewUrls();
    NoteFragment                   documentFragment() const;
    std::pair<QString, QString>    titleAndBody() const;
    NoteFragment                   withMedia(NoteFragment fragment) const;
    void                           setDirty(bool dirty);
    void                           setMetadataDirty(bool dirty);
    void                           updateMetadataDirty();
    void                           updateDirty();
    bool                           setError(const QString &error);
    Note                           note_;
    DraftManager                  *drafts_ { nullptr };
    NoteBlockModel                *model_ { nullptr };
    MediaPlaybackController       *mediaPlayback_ { nullptr };
    MediaSyncController           *mediaSync_ { nullptr };
    QUuid                          draftId_;
    QString                        text_;
    QString                        baselineText_;
    Note::Format                   format_ { Note::PlainText };
    Note::Format                   baselineFormat_ { Note::PlainText };
    QUuid                          baselineFolderId_;
    bool                           baselineFavorite_ { false };
    bool                           contentDirty_ { false };
    bool                           metadataDirty_ { false };
    bool                           dirty_ { false };
    bool                           spellCheckEnabled_ { true };
    bool                           localEditsStarted_ { false };
    bool                           applyingStorageRefresh_ { false };
    bool                           draftPersisted_ { false };
    bool                           folderUserOverride_ { false };
    int                            viewLeases_ { 1 };
    int                            draftRevision_ { 0 };
    QString                        errorString_;
    QList<MediaReference>          media_;
    QHash<QString, QUrl>           remotePreviewUrls_;
    QHash<QString, MediaReference> remotePreviewReferences_;
    QList<QPointer<QObject>>       editorViews_;
    QList<QPointer<QQuickWindow>>  shortcutWindows_;
    std::unique_ptr<NoteDocumentHistory> history_;
    bool                                 scalarHistoryChangePending_ { false };
};

} // namespace AnyKeep

#endif // NOTEEDITOR_H
