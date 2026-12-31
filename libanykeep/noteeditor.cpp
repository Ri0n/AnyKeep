#include "noteeditor.h"
#include "localmediaimageprovider.h"
#include "localmediastore.h"
#include "mediarangeservice.h"
#include "notetitleresolver.h"

#include "draftmanager.h"
#include "mediaplaybackcontroller.h"
#include "mediasynccontroller.h"
#include "noteblockmodel.h"
#include "notedata.h"
#include "notedocumenthistory.h"
#include "notemanager.h"
#include "notespellcheckpreferences.h"
#include "notestorage.h"
#include "notetagline.h"
#include "videothumbnailgenerator.h"

#include <QCoreApplication>
#include <QDebug>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QMimeDatabase>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopedValueRollback>
#include <QSet>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace AnyKeep {

namespace {
    // These commands address the physical number row, not the character produced
    // by Shift/current layout (US '&' and Russian '?' are the same 7 key).
    int listShortcutType(const QKeyEvent &event)
    {
        if (event.modifiers() != (Qt::ControlModifier | Qt::ShiftModifier))
            return -1;
        int digit = -1;
#if defined(Q_OS_WIN)
        if (event.nativeScanCode()) {
            // Windows set-1 scan codes for the number row, excluding keypad keys.
            if (event.nativeScanCode() >= 0x08 && event.nativeScanCode() <= 0x0a)
                digit = 7 + int(event.nativeScanCode() - 0x08);
        } else
#elif defined(Q_OS_MACOS)
        if (event.nativeVirtualKey()) {
            // Cocoa exposes the hardware keyCode as nativeVirtualKey, not scanCode.
            switch (event.nativeVirtualKey()) {
            case 0x1a:
                digit = 7;
                break;
            case 0x1c:
                digit = 8;
                break;
            case 0x19:
                digit = 9;
                break;
            }
        } else
#elif defined(Q_OS_LINUX)
        if (event.nativeScanCode()) {
            const auto platform = QGuiApplication::platformName();
            // Both XCB and Qt Wayland expose XKB keycodes (evdev code + 8).
            if (platform == QLatin1String("xcb") || platform.startsWith(QLatin1String("wayland"))) {
                if (event.nativeScanCode() >= 16 && event.nativeScanCode() <= 18)
                    digit = 7 + int(event.nativeScanCode() - 16);
            }
        } else
#endif
        {
            // Synthetic/accessibility events may have no native information.
            // Accept literal digit keys only; never guess translated punctuation.
            if (event.key() >= Qt::Key_7 && event.key() <= Qt::Key_9)
                digit = 7 + event.key() - Qt::Key_7;
        }
        switch (digit) {
        case 7:
            return NoteBlockModel::NumberedList;
        case 8:
            return NoteBlockModel::BulletList;
        case 9:
            return NoteBlockModel::CheckList;
        default:
            return -1;
        }
    }
} // namespace

Q_LOGGING_CATEGORY(logEditorPersistence, "anykeep.persistence.editor")

NoteEditor::NoteEditor(const Note &note, const QUuid &draftId, QObject *parent) :
    NoteEditor(note, *DraftManager::instance(), draftId, parent)
{
}

NoteEditor::NoteEditor(const Note &note, DraftManager &drafts, const QUuid &draftId, QObject *parent) :
    QObject(parent), note_(note), drafts_(&drafts), model_(new NoteBlockModel(this)),
    mediaPlayback_(new MediaPlaybackController(this, this)), history_(std::make_unique<NoteDocumentHistory>())
{
    draftId_ = drafts_->acquireEditingSession(note_, draftId);
    connect(drafts_, &DraftManager::discardEditorsForNoteRequested, this,
            [this](const QString &storageId, const QString &noteId) {
                if (viewLeases_ == 0 || note_.storageId() != storageId || note_.id() != noteId)
                    return;
                if (releaseViewsForLifecycleMutation())
                    emit externalCloseRequested();
            });
    connect(drafts_, &DraftManager::discardEditorsForDraftRequested, this, [this](const QUuid &draftId) {
        if (viewLeases_ == 0 || draftId_ != draftId)
            return;
        if (releaseViewsForLifecycleMutation())
            emit externalCloseRequested();
    });
    qCInfo(logEditorPersistence) << "Editor session created: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "storage=" << note_.storageId() << "noteIdPresent=" << !note_.id().isEmpty()
                                 << "knownDraft=" << draftId.toString(QUuid::WithoutBraces);
    const auto draft = drafts_->editingDraft(draftId_);
    if (draft)
        adoptEditingDraft(draft.value);
    spellCheckEnabled_ = NoteSpellCheckPreferences::enabled(note_, draftId_, draft ? &draft.value : nullptr);
    loadFromNote();
    media_ = note_.media();
    if (!note_.isNull())
        model_->load(text_, isMarkdown());
    updateMediaPreviewUrls();

    history_->setRestoreHandler([this](const NoteDocumentHistory::DocumentState &state, const QVariantMap &viewState) {
        prepareEditorViewForHistoryRestore();
        const bool modeChanged = model_->markdown() != state.model.markdown;
        if (media_ != state.media)
            setMedia(state.media);
        model_->restoreState(state.model);
        scheduleEditorViewRestore(viewState);
        emit historyDocumentRestored(modeChanged);
    });
    history_->setScalarRestoreHandler(
        [this](const NoteDocumentHistory::ScalarAddress &address, const QString &value, const QVariantMap &viewState) {
            prepareEditorViewForHistoryRestore();
            restoreScalarField(address.blockIndex, address.role, address.fieldIndex, value);
            scheduleEditorViewRestore(viewState);
        });
    history_->setChangedHandler([this] { emit undoStateChanged(); });
    history_->reset({ model_->state(), media_ });

    connect(model_, &NoteBlockModel::scalarEdited, this,
            [this](int row, int role, int fieldIndex, const QString &before, const QString &after) {
                scalarHistoryChangePending_ = true;
                if (!history_->isRestoring() && !history_->inTransaction()) {
                    history_->observeScalar({ row, role, fieldIndex }, before, after, captureEditorViewState());
                }
            });
    connect(model_, &NoteBlockModel::contentsChanged, this, [this] {
        const auto contents      = model_->contents();
        const auto format        = model_->markdown() ? Note::Markdown : Note::PlainText;
        const bool changedText   = text_ != contents;
        const bool changedFormat = format_ != format;
        text_                    = contents;
        format_                  = format;
        if (changedText)
            emit textChanged();
        if (changedFormat)
            emit formatChanged();
        setDirty(true);

        if (scalarHistoryChangePending_) {
            scalarHistoryChangePending_ = false;
            return;
        }
        if (!history_->isRestoring() && !history_->inTransaction())
            history_->observeChange({ model_->state(), media_ }, captureEditorViewState());
    });
    mediaSync_ = new MediaSyncController(this, this);
    if (auto *storage = note_.storage()) {
        connect(storage, &NoteStorage::noteRefreshed, this, [this](const Note &note) { applyStorageRefresh(note); });
        QMetaObject::invokeMethod(
            storage,
            [guard = QPointer<NoteEditor>(this), storage] {
                if (guard && guard->note_.storage() == storage)
                    storage->observeNote(guard->note(), guard);
            },
            Qt::QueuedConnection);
    }
}

NoteEditor::~NoteEditor()
{
    for (const auto &url : remotePreviewUrls_)
        MediaRangeService::releaseUrl(url);
    qCInfo(logEditorPersistence) << "Shared editor destroyed: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "storage=" << note_.storageId() << "noteIdPresent=" << !note_.id().isEmpty()
                                 << "dirty=" << dirty_ << "viewLeases=" << viewLeases_;
    // QUndoStack emits state changes while it is being destroyed. Detach the
    // outward callback before QObject children or registered views can enter
    // their base-class destructors.
    history_->setChangedHandler({});
    while (viewLeases_ > 0) {
        drafts_->releaseEditingSession(draftId_);
        --viewLeases_;
    }
}

void NoteEditor::acquireViewLease()
{
    const auto acquired = drafts_->acquireEditingSession(note_, draftId_);
    Q_ASSERT(acquired == draftId_);
    ++viewLeases_;
    qCInfo(logEditorPersistence) << "Shared editor view attached: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "views=" << viewLeases_;
}

void NoteEditor::attachStorageContext(const Note &context)
{
    if (context.isNull() || !context.storage() || context.storageId().isEmpty())
        return;
    if (note_.storage() == context.storage() && note_.id() == context.id())
        return;

    auto replacement         = context;
    const auto [title, body] = titleAndBody();
    replacement.setTitle(title);
    replacement.setText(body, format_);
    replacement.setTags(note_.tags());
    replacement.setFolderId(note_.folderId());
    replacement.setBackendData(note_.backendData());
    replacement.setMedia(media_);
    note_ = std::move(replacement);

    const auto draft = drafts_->editingDraft(draftId_);
    const bool spellCheck = NoteSpellCheckPreferences::enabled(note_, draftId_, draft ? &draft.value : nullptr);
    if (spellCheckEnabled_ != spellCheck) {
        spellCheckEnabled_ = spellCheck;
        emit spellCheckEnabledChanged();
    }
    emit identityChanged();
    emit storageCapabilitiesChanged();
    qCInfo(logEditorPersistence) << "Attached storage context to shared live note: draft="
                                 << draftId_.toString(QUuid::WithoutBraces) << "storage=" << note_.storageId()
                                 << "noteIdPresent=" << !note_.id().isEmpty();
}

void NoteEditor::detachStorageContextForRecovery()
{
    const Note current = note();

    Note detached(new NoteData(nullptr));
    detached.setTitle(current.title());
    detached.setText(current.text(), current.format());
    detached.setTags(current.tags());
    detached.setFolderId(current.folderId());
    detached.setMedia(current.media());

    QVariantMap portableData;
    const auto  favoriteKey = QString::fromLatin1(FavoriteBackendKey);
    if (current.backendData().contains(favoriteKey))
        portableData.insert(favoriteKey, current.backendData().value(favoriteKey));
    detached.setBackendData(std::move(portableData));

    NoteSpellCheckPreferences::preserveDraft(draftId_, spellCheckEnabled_);
    note_ = std::move(detached);
    emit identityChanged();
    emit storageCapabilitiesChanged();

    qCWarning(logEditorPersistence) << "Detached live note from removed remote identity: draft="
                                    << draftId_.toString(QUuid::WithoutBraces);
}

void NoteEditor::loadFromNote()
{
    if (note_.isNull()) {
        text_.clear();
        baselineText_ = text_;
        format_ = baselineFormat_ = Note::PlainText;
        baselineFolderId_         = {};
        baselineFavorite_         = false;
        return;
    }
    if (!note_.isLoaded())
        note_.load();
    format_           = note_.format() == Note::PlainText ? Note::PlainText : Note::Markdown;
    text_             = format_ == Note::PlainText ? note_.title() + QLatin1Char('\n') + note_.text()
                                                   : note_.title() + QLatin1String("\n\n") + note_.text();
    baselineText_     = text_;
    baselineFormat_   = format_;
    baselineFolderId_ = note_.folderId();
    baselineFavorite_ = note_.isFavorite();
}

void NoteEditor::adoptEditingDraft(const DraftRecord &draft)
{
    note_.setTitle(draft.title);
    note_.setText(draft.body, draft.format);
    note_.setFolderId(draft.folderId);
    note_.setMedia(draft.media);
    note_.setBackendData(draft.backendData);
    folderUserOverride_ = draft.folderUserOverride;
    draftPersisted_     = true;
    draftRevision_      = draft.revision;
}

void NoteEditor::setText(const QString &text)
{
    if (text_ == text && model_->contents() == text)
        return;
    // Programmatic text replacement (for example, "note from selection")
    // must update the structural model as well as the scalar property.  Keep
    // the original baseline so the replacement is still checkpointed as a
    // user-visible edit rather than treated as freshly loaded clean content.
    loadDocument(text, format_, LoadPolicy::ReplaceContent);
}

void NoteEditor::setMarkdown(bool markdown)
{
    const auto target = markdown ? Note::Markdown : Note::PlainText;
    if (format_ == target && model_->markdown() == markdown)
        return;
    loadDocument(text_, target, LoadPolicy::RecordFormatConversion);
}

std::pair<QString, QString> NoteEditor::titleAndBody() const
{
    if (!model_ || model_->rowCount() == 0)
        return {};

    const QString contents  = model_->contents();
    const int     firstType = model_->blockTypeAt(0);
    // The Markdown reader represents "# Heading" as a Heading block, not
    // Text. It is still the first visible title line of the document.
    if (firstType != NoteBlockModel::Text && !(format_ == Note::Markdown && firstType == NoteBlockModel::Heading))
        return { {}, contents };

    const QString title = firstType == NoteBlockModel::Heading
        ? contents.left(contents.indexOf(QLatin1Char('\n')) < 0 ? contents.size() : contents.indexOf(QLatin1Char('\n')))
        : model_->data(model_->index(0), NoteBlockModel::TextRole).toString();
    if (firstType == NoteBlockModel::Text && format_ == Note::PlainText && title.trimmed().isEmpty()) {
        // In plain-text mode the model has an explicit first Text row even
        // when its content is blank. The first following non-empty line is
        // the canonical title, not an empty placeholder.
        qsizetype lineStart = 0;
        while (lineStart < contents.size()) {
            const auto    end     = contents.indexOf(QLatin1Char('\n'), lineStart);
            const auto    lineEnd = end < 0 ? contents.size() : end;
            const QString line    = contents.mid(lineStart, lineEnd - lineStart);
            if (!line.trimmed().isEmpty()) {
                QString body = contents.mid(lineEnd);
                while (body.startsWith(QLatin1Char('\n')) || body.startsWith(QLatin1Char('\r')))
                    body.remove(0, 1);
                return { line, body };
            }
            if (end < 0)
                break;
            lineStart = end + 1;
        }
    }
    if (contents == title)
        return { title, {} };
    const QString separator = format_ == Note::PlainText ? QStringLiteral("\n") : QStringLiteral("\n\n");
    const QString prefix    = title + separator;
    if (contents.startsWith(prefix)) {
        QString body = contents.mid(prefix.size());
        // QTextDocument's Markdown serializer may add another paragraph
        // separator on Windows. Leading empty paragraphs are not part of the
        // note body; don't persist them when recycling or checkpointing.
        while (!body.isEmpty() && (body.front() == QLatin1Char('\n') || body.front() == QLatin1Char('\r')))
            body.remove(0, 1);
        return { title, body };
    }
    if (contents.startsWith(title)) {
        QString body = contents.mid(title.size());
        while (!body.isEmpty() && (body.front() == QLatin1Char('\n') || body.front() == QLatin1Char('\r')))
            body.remove(0, 1);
        return { title, body };
    }
    return { title, contents };
}

QString NoteEditor::displayTitle() const
{
    const auto [title, body] = titleAndBody();
    return NoteTitleResolver::displayTitle(title, body, format_);
}

Note NoteEditor::note() const
{
    Note result = note_;
    if (result.isNull())
        return result;
    const auto [title, body] = titleAndBody();
    result.setTitle(title);
    result.setText(body, format_);
    result.setMedia(media_);
    return result;
}

bool NoteEditor::save()
{
    qCInfo(logEditorPersistence) << "Editor checkpoint requested: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "storage=" << note_.storageId() << "noteIdPresent=" << !note_.id().isEmpty()
                                 << "dirty=" << dirty_ << "textLength=" << text_.size() << "format=" << int(format_);
    if (!dirty_) {
        qCInfo(logEditorPersistence) << "Editor checkpoint skipped because document is clean"
                                     << draftId_.toString(QUuid::WithoutBraces);
        return true;
    }

    const bool hasEditingDraft = draftPersisted_ || bool(drafts_->editingDraft(draftId_));
    if (text_ == baselineText_ && format_ == baselineFormat_ && !metadataDirty_ && !hasEditingDraft) {
        setMetadataDirty(false);
        setDirty(false);
        return true;
    }

    const auto split = titleAndBody();
    note_.setTitle(split.first);
    note_.setText(split.second, format_);
    auto media = media_;
    media.removeIf([this](const MediaReference &reference) {
        return !text_.contains(reference.id.toString(QUuid::WithoutBraces), Qt::CaseInsensitive);
    });
    note_.setMedia(media);
    if (media_ != media) {
        media_ = media;
        updateMediaPreviewUrls();
        emit mediaChanged(media_);
    }

    const auto result = drafts_->saveEditing(draftId_, note_, split.first, split.second, format_, folderUserOverride_);
    if (result) {
        qCWarning(logEditorPersistence) << "Editor checkpoint failed:" << draftId_.toString(QUuid::WithoutBraces)
                                        << int(result.code) << result.message;
        return setError(result.message);
    }

    baselineFolderId_ = note_.folderId();
    baselineFavorite_ = note_.isFavorite();
    setMetadataDirty(false);
    setDirty(false);
    draftPersisted_ = true;
    if (const auto draft = drafts_->editingDraft(draftId_); draft)
        draftRevision_ = draft.value.revision;
    qCInfo(logEditorPersistence) << "Editor checkpoint completed: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "revision=" << draftRevision_;
    return true;
}

bool NoteEditor::retargetStorage(const QString &destinationStorageId)
{
    const auto destinationId = destinationStorageId.trimmed();
    if (destinationId.isEmpty())
        return setError(tr("A destination storage is required"));
    if (destinationId == note_.storageId())
        return true;

    auto destinationStorage = NoteManager::instance()->storage(destinationId);
    if (!destinationStorage || !destinationStorage->canAcceptWrites())
        return setError(tr("The destination storage is unavailable"));

    // Creating the destination Note is validation/preparation, not the
    // persistent move itself. Do it before touching DraftStore so any backend
    // failure leaves both the live identity and durable route unchanged.
    auto destination = destinationStorage->createNote();
    if (destination.isNull())
        return setError(tr("Could not create the destination note"));

    if (dirty_ && !save())
        return false;

    // Even an unchanged published note needs a durable Editing record before
    // its persistence target changes. This record carries the original source
    // identity until destination publication is acknowledged.
    auto draft = drafts_->editingDraft(draftId_);
    if (!draft) {
        if (draft.error.code != DraftStoreError::NotFound)
            return setError(draft.error.message);

        const auto [title, body] = titleAndBody();
        if (const auto error = drafts_->saveEditing(draftId_, note_, title, body, format_, folderUserOverride_)) {
            return setError(error.message);
        }
        draftPersisted_ = true;
    }

    auto moved = drafts_->retargetEditingDraft(draftId_, destinationId);
    if (!moved)
        return setError(moved.error.message);

    destination.setTitle(moved.value.title);
    destination.setText(moved.value.body, moved.value.format);
    destination.setTags(moved.value.tags);
    destination.setFolderId(moved.value.folderId);
    destination.setMedia(moved.value.media);

    // A pre-ACK move back to the persisted source restores its exact remote
    // identity and source concurrency token. A move to a different target has
    // no remote identity yet and must not expose the source token as if it
    // belonged to that target.
    if (!moved.value.remoteNoteId.isEmpty()) {
        destination.setId(moved.value.remoteNoteId);
        destination.setBackendData(moved.value.backendData);
    } else if (destinationStorage->supportsFavorite()) {
        const auto favoriteKey = QString::fromLatin1(FavoriteBackendKey);
        if (moved.value.backendData.contains(favoriteKey))
            destination.setFavorite(moved.value.backendData.value(favoriteKey).toBool());
    }

    NoteSpellCheckPreferences::preserveDraft(draftId_, spellCheckEnabled_);
    note_               = destination;
    folderUserOverride_ = moved.value.folderUserOverride;
    draftPersisted_     = true;
    draftRevision_      = moved.value.revision;

    // Retargeting is a persistence-route change, never a document conversion.
    // The canonical model/text/format and undo stack remain untouched.
    baselineText_     = text_;
    baselineFormat_   = format_;
    baselineFolderId_ = note_.folderId();
    baselineFavorite_ = note_.isFavorite();
    setMetadataDirty(false);
    setDirty(false);

    emit identityChanged();
    emit storageCapabilitiesChanged();
    qCInfo(logEditorPersistence) << "Shared live note retargeted: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "storage=" << destinationId << "views=" << viewLeases_;
    return true;
}

bool NoteEditor::close()
{
    qCInfo(logEditorPersistence) << "Shared editor view close requested: draft="
                                 << draftId_.toString(QUuid::WithoutBraces) << "storage=" << note_.storageId()
                                 << "noteIdPresent=" << !note_.id().isEmpty() << "dirty=" << dirty_
                                 << "views=" << viewLeases_;
    if (viewLeases_ <= 0)
        return true;
    if (dirty_ && !save())
        return false;

    if (viewLeases_ == 1 && drafts_->isLastEditingSession(draftId_)) {
        const auto draft = drafts_->editingDraft(draftId_);
        if (draft) {
            const auto [title, body] = titleAndBody();
            const bool hasDocumentContent
                = !title.trimmed().isEmpty() || !body.trimmed().isEmpty() || !media_.isEmpty();
            if (!hasDocumentContent && note_.id().isEmpty()) {
                const auto result = drafts_->discard(draftId_);
                if (result && result.code != DraftStoreError::NotFound)
                    return setError(result.message);
                draftPersisted_ = false;
            } else {
                const auto result = drafts_->markReady(draftId_);
                if (result) {
                    qCWarning(logEditorPersistence)
                        << "Failed to make editor draft publishable" << draftId_.toString(QUuid::WithoutBraces)
                        << int(result.code) << result.message;
                    return setError(result.message);
                }
                qCInfo(logEditorPersistence)
                    << "Editor draft marked ready for publication" << draftId_.toString(QUuid::WithoutBraces);
            }
        } else if (draft.error.code != DraftStoreError::NotFound) {
            return setError(draft.error.message);
        } else {
            // No draft will be published: the published note preference, if
            // present, is already durable. Drop the temporary override.
            NoteSpellCheckPreferences::forgetDraft(draftId_);
        }
    }

    drafts_->releaseEditingSession(draftId_);
    --viewLeases_;
    qCInfo(logEditorPersistence) << "Shared editor view closed: draft=" << draftId_.toString(QUuid::WithoutBraces)
                                 << "views=" << viewLeases_;
    if (viewLeases_ == 0) {
        emit allViewsClosed();
        emitDisposableIfUnused();
    }
    return true;
}

bool NoteEditor::discardDraft()
{
    if (draftPersisted_) {
        const auto result = drafts_->discard(draftId_);
        if (result)
            return setError(result.message);
    }
    draftPersisted_ = false;
    return true;
}

bool NoteEditor::discardAndClose()
{
    if (viewLeases_ <= 0)
        return true;
    const auto result = drafts_->discard(draftId_);
    if (result && result.code != DraftStoreError::NotFound)
        return setError(result.message);
    draftPersisted_ = false;
    while (viewLeases_ > 0) {
        drafts_->releaseEditingSession(draftId_);
        --viewLeases_;
    }
    setMetadataDirty(false);
    setDirty(false);
    emit allViewsClosed();
    emitDisposableIfUnused();
    return true;
}
bool NoteEditor::releaseViewsForLifecycleMutation()
{
    if (viewLeases_ <= 0)
        return true;

    while (viewLeases_ > 0) {
        drafts_->releaseEditingSession(draftId_);
        --viewLeases_;
    }

    // The operation which requested the lifecycle mutation owns DraftStore.
    // Do not mark Ready, discard, reroute or otherwise rewrite the persistent
    // record here. The live model is simply detached from every host.
    setMetadataDirty(false);
    setDirty(false);
    emit allViewsClosed();
    return true;
}

void NoteEditor::setSpellCheckEnabled(bool enabled)
{
    if (spellCheckEnabled_ == enabled)
        return;
    spellCheckEnabled_ = enabled;
    NoteSpellCheckPreferences::setEnabled(note_, draftId_, enabled);
    emit spellCheckEnabledChanged();
}

void NoteEditor::setDirty(bool dirty)
{
    if (dirty && applyingStorageRefresh_)
        return;
    if (dirty)
        localEditsStarted_ = true;
    if (contentDirty_ == dirty)
        return;
    contentDirty_ = dirty;
    updateDirty();
}

void NoteEditor::setMetadataDirty(bool dirty)
{
    if (dirty && applyingStorageRefresh_)
        return;
    if (dirty)
        localEditsStarted_ = true;
    if (metadataDirty_ == dirty)
        return;
    metadataDirty_ = dirty;
    updateDirty();
}

void NoteEditor::updateMetadataDirty()
{
    setMetadataDirty(note_.folderId() != baselineFolderId_ || note_.isFavorite() != baselineFavorite_);
}

void NoteEditor::updateDirty()
{
    const auto dirty = contentDirty_ || metadataDirty_;
    if (dirty_ == dirty)
        return;
    dirty_ = dirty;
    emit dirtyChanged();
}

bool NoteEditor::setError(const QString &error)
{
    qWarning() << "Note editing session failed:" << error;
    if (errorString_ != error) {
        errorString_ = error;
        emit errorStringChanged();
    }
    return false;
}

void NoteEditor::setMedia(const QList<MediaReference> &media)
{
    if (media_ == media)
        return;
    auto retained = media;
    for (auto &reference : retained)
        LocalMediaStore::retain(reference, QStringLiteral("editor"));
    media_ = retained;
    note_.setMedia(retained);
    for (const auto &reference : retained)
        history_->updateMediaMetadata(reference);
    updateMediaPreviewUrls();
    emit mediaChanged(retained);
}

void NoteEditor::setFolderId(const QUuid &folderId)
{
    if (note_.isNull() || note_.folderId() == folderId)
        return;
    note_.setFolderId(folderId);
    updateMetadataDirty();
    emit folderIdChanged();
}

bool NoteEditor::supportsFavorite() const
{
    const auto *storage = note_.storage();
    return storage && storage->supportsFavorite();
}

void NoteEditor::setFavorite(bool favorite)
{
    if (note_.isNull() || !supportsFavorite() || note_.isFavorite() == favorite)
        return;
    note_.setFavorite(favorite);
    updateMetadataDirty();
    emit favoriteChanged();
}

QStringList NoteEditor::availableTagNames() const
{
    QSet<QString> names;
    const auto    collect = [&names](const QStringList &tags) {
        for (const auto &tag : tags) {
            if (NoteTagLine::isValidTagName(tag))
                names.insert(tag);
        }
    };
    // The note manager reads its existing NotesIndex snapshot, not the network.
    for (const auto &note : NoteManager::instance()->noteList())
        collect(note.tags());
    if (drafts_) {
        for (const auto &draft : drafts_->pendingDrafts())
            collect(draft.tags);
    }
    auto result = names.values();
    std::sort(result.begin(), result.end(), [](const QString &left, const QString &right) {
        const int comparison = QString::compare(left, right, Qt::CaseInsensitive);
        return comparison == 0 ? left < right : comparison < 0;
    });
    return result;
}

bool NoteEditor::addTag(const QString &name)
{
    const QString tag = name.trimmed().startsWith(QLatin1Char('#')) ? name.trimmed().mid(1) : name.trimmed();
    if (!NoteTagLine::isValidTagName(tag))
        return setError(tr("Invalid tag name"));

    QStringList allTags = note().tags();
    if (allTags.contains(tag))
        return true;
    allTags.append(tag);

    if (model_->markdown())
        return model_->addTagsToDocument(allTags);

    // Plain-text notes have no structural TagLine block. The first body
    // line is their canonical tag metadata, so preserve all following text.
    const auto [title, rawBody] = titleAndBody();
    const QString     body      = NoteTagLine::normalizeLineBreaks(rawBody);
    const int         lineEnd   = body.indexOf(QLatin1Char('\n'));
    const QString     firstLine = lineEnd < 0 ? body : body.left(lineEnd);
    const QStringList existing  = NoteTagLine::parseLine(firstLine);
    const QString     remainder = existing.isEmpty() ? body : (lineEnd < 0 ? QString() : body.mid(lineEnd + 1));
    const QString     prefix    = NoteTagLine::serialize(allTags);
    setText(title + QLatin1Char('\n') + prefix + (remainder.isEmpty() ? QString() : QLatin1Char('\n') + remainder));
    return true;
}

void NoteEditor::markFolderPersisted(const QUuid &folderId)
{
    if (note_.isNull() || note_.folderId() != folderId)
        return;
    baselineFolderId_ = folderId;
    updateMetadataDirty();
}

QObject *NoteEditor::blockModel() const { return model_; }

QObject *NoteEditor::mediaPlayback() const { return mediaPlayback_; }
QObject *NoteEditor::mediaSync() const { return mediaSync_; }

void NoteEditor::resetContent(const QString &text, Note::Format format)
{
    const bool textChanged   = text_ != text;
    const bool formatChanged = format_ != format;
    text_                    = text;
    format_                  = format == Note::PlainText ? Note::PlainText : Note::Markdown;
    baselineText_            = text_;
    baselineFormat_          = format_;
    setDirty(false);
    if (textChanged)
        emit this->textChanged();
    if (formatChanged)
        emit this->formatChanged();
}

void NoteEditor::resetHistory() { history_->reset({ model_->state(), media_ }); }

bool NoteEditor::canUndo() const { return history_->canUndo(); }

bool NoteEditor::canRedo() const { return history_->canRedo(); }

QString NoteEditor::undoText() const { return history_->undoText(); }

QString NoteEditor::redoText() const { return history_->redoText(); }

bool NoteEditor::removeAttachmentById(const QUuid &id)
{
    if (id.isNull()
        || std::none_of(media_.cbegin(), media_.cend(), [&](const auto &reference) { return reference.id == id; }))
        return setError(tr("The attachment is no longer in the note"));

    QList<int> rows;
    for (int row = 0; row < model_->rowCount(); ++row) {
        const auto type = model_->blockTypeAt(row);
        if (type != NoteBlockModel::Media && type != NoteBlockModel::Attachment)
            continue;
        const QUrl url(model_->data(model_->index(row), NoteBlockModel::UrlRole).toString());
        const auto parts = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if ((url.scheme() == QLatin1String("anykeep-media") || url.scheme() == QLatin1String("qtnote-media"))
            && !parts.isEmpty() && QUuid(parts.first()) == id)
            rows.append(row);
    }
    // Do not silently delete a file still referenced by inline markup, code,
    // or a different block. Those cases require explicit editing of the note.
    if (rows.isEmpty() || text_.count(id.toString(QUuid::WithoutBraces), Qt::CaseInsensitive) != rows.size())
        return setError(tr("Open the note to remove this attachment manually"));

    beginHistoryTransaction(QStringLiteral("remove-attachment"));
    for (auto it = rows.crbegin(); it != rows.crend(); ++it)
        model_->removeBlock(*it);
    if (model_->rowCount() == 0)
        model_->appendTextBlock();
    auto media = media_;
    media.removeIf([&](const MediaReference &reference) { return reference.id == id; });
    setMedia(media);
    endHistoryTransaction();
    return true;
}

bool NoteEditor::supportsMedia() const { return note_.storage() && note_.storage()->supportsMedia(); }

QString NoteEditor::mediaFileName(const QString &sourceUri) const
{
    const auto reference = std::find_if(media_.cbegin(), media_.cend(),
                                        [&sourceUri](const MediaReference &item) { return item.uri() == sourceUri; });
    if (reference != media_.cend()) {
        // A media title is user-editable, whereas the original filename is
        // stable metadata. Do not display the title or a placeholder here.
        QString name = reference->originalName.isEmpty() ? reference->portableName : reference->originalName;
        name.replace(QLatin1Char('\\'), QLatin1Char('/'));
        const QString basename = name.section(QLatin1Char('/'), -1);
        if (!basename.isEmpty())
            return basename;
    }
    // Legacy/remote notes can contain a media URI before its manifest arrives.
    // A MediaReference URI carries the percent-encoded portable filename.
    return QUrl(sourceUri).path().section(QLatin1Char('/'), -1);
}

bool NoteEditor::canInsertMedia() const { return supportsMedia(); }

bool NoteEditor::canInsertAttachments() const { return supportsMedia(); }

bool NoteEditor::insertMedia(const MediaReference &reference, qint64 durationMs, int width, int height, int row,
                             const QString &title)
{
    if (!reference.isValid() || !supportsMedia())
        return false;
    const bool inlineMedia = reference.mediaType.startsWith(QLatin1String("image/"))
        || reference.mediaType.startsWith(QLatin1String("audio/"))
        || reference.mediaType.startsWith(QLatin1String("video/"));
    if (!inlineMedia)
        return false;
    beginHistoryTransaction(QStringLiteral("insert-media"));
    if (!isMarkdown())
        setMarkdown(true);
    row                  = row < 0 ? model_->rowCount() : qBound(0, row, model_->rowCount());
    auto       manifest  = media_;
    const auto duplicate = std::find_if(manifest.cbegin(), manifest.cend(),
                                        [&reference](const MediaReference &item) { return item.id == reference.id; });
    if (duplicate == manifest.cend())
        manifest.append(reference);
    setMedia(manifest);
    model_->insertMedia(row, reference.uri(), title.isEmpty() ? reference.originalName : title.trimmed(),
                        reference.mediaType, durationMs, width, height);
    endHistoryTransaction();
    emit mediaInserted({ reference });

    if (reference.mediaType.startsWith(QLatin1String("video/")) && reference.videoThumbnailJpeg.isEmpty()) {
        // Best effort. The job is cancelled with this editor and never blocks
        // insertion or note publication. Its result is derived metadata, not
        // a separate undoable user edit.
        auto *lifetime = new QObject(this);
        connect(this, &NoteEditor::allViewsClosed, lifetime, [lifetime] { delete lifetime; });
        VideoThumbnailGenerator::start(
            reference, lifetime,
            [this, lifetime, id = reference.id, blobId = reference.blobId,
             checksum = reference.checksum](qint64 frameMs, QByteArray tiny, QByteArray posterBlobId) {
                lifetime->deleteLater();
                if (frameMs < 0 || tiny.isEmpty())
                    return;
                auto manifest = media_;
                for (auto &item : manifest) {
                    if (item.id != id || item.blobId != blobId || item.checksum != checksum
                        || !item.videoThumbnailJpeg.isEmpty())
                        continue;
                    item.posterFrameMs      = frameMs;
                    item.videoThumbnailJpeg = std::move(tiny);
                    item.posterBlobId       = std::move(posterBlobId);
                    setMedia(manifest);
                    setDirty(true); // Derived metadata must survive autosave.
                    break;
                }
            });
    }
    return true;
}

bool NoteEditor::insertAttachment(const MediaReference &reference, int row)
{
    if (!reference.isValid() || !supportsMedia())
        return false;
    beginHistoryTransaction(QStringLiteral("insert-attachment"));
    if (!isMarkdown())
        setMarkdown(true);
    row                  = row < 0 ? model_->rowCount() : qBound(0, row, model_->rowCount());
    auto       manifest  = media_;
    const auto duplicate = std::find_if(manifest.cbegin(), manifest.cend(),
                                        [&reference](const MediaReference &item) { return item.id == reference.id; });
    if (duplicate == manifest.cend())
        manifest.append(reference);
    setMedia(manifest);
    model_->insertAttachment(row, reference.uri(), reference.originalName, reference.mediaType, reference.size);
    endHistoryTransaction();
    emit mediaInserted({ reference });
    return true;
}

bool NoteEditor::setMediaTranscript(int row, const QString &transcript)
{
    return model_->setMediaTranscript(row, transcript);
}

bool NoteEditor::convertAttachmentToImage(int row)
{
    if (!model_ || model_->blockTypeAt(row) != NoteBlockModel::Attachment)
        return false;
    const auto    index      = model_->index(row);
    const QString url        = model_->data(index, NoteBlockModel::UrlRole).toString();
    const QString name       = model_->data(index, NoteBlockModel::AltRole).toString();
    const auto    reference  = std::find_if(media_.cbegin(), media_.cend(),
                                            [&url](const MediaReference &item) { return item.uri() == url; });
    const QString storedType = model_->data(index, NoteBlockModel::AttachmentMediaTypeRole).toString();
    const QString referenceName
        = reference != media_.cend() && !reference->portableName.isEmpty() ? reference->portableName : name;
    QMimeDatabase database;
    QMimeType     type = database.mimeTypeForName(storedType.section(QLatin1Char(';'), 0, 0).trimmed());
    if (!type.isValid() || type.name() == QLatin1String("application/octet-stream")) {
        const QMimeType extensionType = database.mimeTypeForFile(referenceName, QMimeDatabase::MatchExtension);
        if (extensionType.isValid() && extensionType.name() != QLatin1String("application/octet-stream"))
            type = extensionType;
    }
    if (!type.isValid() && reference != media_.cend()) {
        type = database.mimeTypeForName(reference->mediaType.section(QLatin1Char(';'), 0, 0).trimmed());
        if (!type.isValid() || type.name() == QLatin1String("application/octet-stream")) {
            const QMimeType extensionType = database.mimeTypeForFile(referenceName, QMimeDatabase::MatchExtension);
            if (extensionType.isValid() && extensionType.name() != QLatin1String("application/octet-stream"))
                type = extensionType;
        }
    }
    const QString mediaType = type.isValid() ? type.name().toLower() : storedType.trimmed().toLower();
    if (!mediaType.startsWith(QLatin1String("image/")))
        return false;
    return model_->convertAttachmentToImage(row, mediaType);
}

bool NoteEditor::convertImageToAttachment(int row)
{
    if (!model_ || model_->blockTypeAt(row) != NoteBlockModel::Media)
        return false;
    const auto    index = model_->index(row);
    const QString type  = model_->data(index, NoteBlockModel::MediaTypeRole).toString().trimmed().toLower();
    if (!type.startsWith(QLatin1String("image/")))
        return false;
    const QString url       = model_->data(index, NoteBlockModel::UrlRole).toString();
    const auto    reference = std::find_if(media_.cbegin(), media_.cend(),
                                           [&url](const MediaReference &item) { return item.uri() == url; });
    const qint64  size      = reference != media_.cend() ? reference->size : 0;
    return model_->convertImageToAttachment(row, size);
}

bool NoteEditor::historyInTransaction() const { return history_->inTransaction(); }

void NoteEditor::registerEditorView(QObject *view)
{
    if (!view)
        return;
    for (const auto &registered : std::as_const(editorViews_)) {
        if (registered == view)
            return;
    }
    editorViews_.append(view);
    connect(view, &QObject::destroyed, this, [this, view] { unregisterEditorView(view); });
    if (auto *item = qobject_cast<QQuickItem *>(view))
        connect(item, &QQuickItem::windowChanged, this, &NoteEditor::updateShortcutWindows, Qt::UniqueConnection);
    updateShortcutWindows();
}

void NoteEditor::unregisterEditorView(QObject *view)
{
    for (auto it = editorViews_.begin(); it != editorViews_.end();) {
        if (!*it || it->data() == view)
            it = editorViews_.erase(it);
        else
            ++it;
    }
    updateShortcutWindows();
    emitDisposableIfUnused();
}

void NoteEditor::updateShortcutWindows()
{
    QList<QPointer<QQuickWindow>> windows;
    for (const auto &view : std::as_const(editorViews_)) {
        auto *item = qobject_cast<QQuickItem *>(view.data());
        if (item && item->window() && !windows.contains(item->window()))
            windows.append(item->window());
    }
    for (const auto &window : std::as_const(shortcutWindows_)) {
        if (window && !windows.contains(window))
            window->removeEventFilter(this);
    }
    for (const auto &window : std::as_const(windows)) {
        if (!shortcutWindows_.contains(window))
            window->installEventFilter(this);
    }
    shortcutWindows_ = std::move(windows);
}

void NoteEditor::registerCodeFenceInput(QObject *item)
{
    if (item)
        item->installEventFilter(this);
}

bool NoteEditor::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() != QEvent::ShortcutOverride && event->type() != QEvent::KeyPress
        && event->type() != QEvent::InputMethod)
        return false;
    auto *window = qobject_cast<QQuickWindow *>(watched);
    if (viewLeases_ <= 0)
        return false;
    if (!window) {
        // Text blocks register this filter on the actual input item so the
        // committed text is available before QQuickTextEdit mutates its
        // document. This also covers direct IME delivery to the item.
        if (event->type() != QEvent::InputMethod || !isMarkdown())
            return false;
        auto *item = qobject_cast<QQuickItem *>(watched);
        if (!item || !item->hasActiveFocus())
            return false;
        const auto *input  = static_cast<QInputMethodEvent *>(event);
        const auto  commit = input->commitString();
        if (commit.isEmpty() || commit.size() > 3 || !input->preeditString().isEmpty() || input->replacementStart() != 0
            || input->replacementLength() != 0
            || std::any_of(commit.cbegin(), commit.cend(), [](QChar ch) { return ch != QLatin1Char('`'); }))
            return false;

        QVariant candidate;
        if (!QMetaObject::invokeMethod(item, "canAcceptCodeFenceCommit", Q_RETURN_ARG(QVariant, candidate),
                                       Q_ARG(QVariant, int(commit.size())))
            || !candidate.toBool())
            return false;

        // The preedit is not part of the document. Clear it before changing
        // the focused delegate, without committing the fence as plain text.
        const QPointer<QQuickItem> target(item);
        if (item->property("inputMethodComposing").toBool()) {
            QInputMethodEvent clearPreedit;
            QCoreApplication::sendEvent(item, &clearPreedit);
        }
        if (!target) {
            event->accept();
            return true;
        }
        QVariant handled;
        if (QMetaObject::invokeMethod(target.data(), "acceptCodeFenceCommit", Q_RETURN_ARG(QVariant, handled),
                                      Q_ARG(QVariant, int(commit.size())))
            && handled.toBool()) {
            event->accept();
            return true;
        }
        return false;
    }
    if (event->type() == QEvent::InputMethod) {
        const auto *input = static_cast<QInputMethodEvent *>(event);
        if (input->commitString().isEmpty() && input->preeditString().isEmpty() && input->replacementLength() == 0)
            return false;
        auto *focus = window->activeFocusItem();
        if (!focus)
            return false;
        auto *editorView = focus->property("editorView").value<QObject *>();
        // IME commits replace the focused TextArea only. A document range
        // can cross media/list/table fields and must be edited atomically.
        if (editorView && editorViews_.contains(editorView)
            && editorView->property("touchSelectionSpansEditors").toBool()) {
            event->accept();
            return true;
        }
        return false;
    }
    if (!isMarkdown())
        return false;
    const auto *key  = static_cast<QKeyEvent *>(event);
    const int   type = listShortcutType(*key);
    if (type < 0)
        return false;

    for (const auto &registered : std::as_const(editorViews_)) {
        auto *view = qobject_cast<QQuickItem *>(registered.data());
        if (!view || view->window() != window)
            continue;
        auto *focus = window->activeFocusItem();
        if (!focus || (focus != view && !view->isAncestorOf(focus)))
            continue;
        QVariant ownsFocus;
        if (!QMetaObject::invokeMethod(view, "documentHistoryOwnsFocus", Q_RETURN_ARG(QVariant, ownsFocus))
            || !ownsFocus.toBool())
            return false;
        // Reserve the combination without modifying the document. Qt delivers
        // the actual key press afterwards, in both QuickWidget and QuickView.
        if (event->type() == QEvent::ShortcutOverride || key->isAutoRepeat()) {
            event->accept();
            return true;
        }
        QVariant handled;
        if (QMetaObject::invokeMethod(view, "insertListBlock", Q_RETURN_ARG(QVariant, handled), Q_ARG(QVariant, type))
            && handled.toBool()) {
            event->accept();
            return true;
        }
        return false;
    }
    return false;
}

void NoteEditor::emitDisposableIfUnused()
{
    if (viewLeases_ > 0)
        return;
    for (const auto &view : std::as_const(editorViews_)) {
        if (view)
            return;
    }
    emit disposable();
}

QObject *NoteEditor::activeEditorView() const
{
    QObject *activeWindowView = nullptr;
    QObject *fallback         = nullptr;
    for (const auto &registered : editorViews_) {
        auto *view = registered.data();
        if (!view)
            continue;
        fallback = view;
        if (auto *item = qobject_cast<QQuickItem *>(view)) {
            if (item->hasActiveFocus())
                return view;
            if (item->window() && item->window()->isActive())
                activeWindowView = view;
        }
    }
    return activeWindowView ? activeWindowView : fallback;
}

void NoteEditor::beginHistoryTransaction(const QString &kind, const QVariantMap &beforeView)
{
    history_->beginTransaction(kind, { model_->state(), media_ },
                               beforeView.isEmpty() ? captureEditorViewState() : beforeView);
}

void NoteEditor::endHistoryTransaction(const QVariantMap &afterView)
{
    history_->endTransaction({ model_->state(), media_ }, afterView.isEmpty() ? captureEditorViewState() : afterView);
}

void NoteEditor::updateHistoryViewState(const QVariantMap &viewState, bool breakMerge)
{
    history_->updateViewState(viewState, breakMerge);
}

bool NoteEditor::undo()
{
    if (auto *view = activeEditorView())
        QMetaObject::invokeMethod(view, "flushPendingEditorChanges");
    if (!canUndo())
        return false;
    history_->undo();
    return true;
}

bool NoteEditor::redo()
{
    if (auto *view = activeEditorView())
        QMetaObject::invokeMethod(view, "flushPendingEditorChanges");
    if (!canRedo())
        return false;
    history_->redo();
    return true;
}

void NoteEditor::breakHistoryMerge() { history_->breakMerge(); }

QVariantMap NoteEditor::captureEditorViewState() const
{
    auto *view = activeEditorView();
    if (!view)
        return {};
    QVariant result;
    if (!QMetaObject::invokeMethod(view, "captureEditorState", Q_RETURN_ARG(QVariant, result)))
        return {};
    return result.toMap();
}

void NoteEditor::prepareEditorViewForHistoryRestore()
{
    if (auto *view = activeEditorView())
        QMetaObject::invokeMethod(view, "prepareForHistoryRestore");
}

void NoteEditor::scheduleEditorViewRestore(const QVariantMap &viewState)
{
    QPointer<QObject> view(activeEditorView());
    QTimer::singleShot(0, this, [view, viewState] {
        if (view)
            QMetaObject::invokeMethod(view, "restoreEditorState", Q_ARG(QVariant, viewState));
    });
}

void NoteEditor::restoreScalarField(int blockIndex, int role, int fieldIndex, const QString &value)
{
    switch (role) {
    case NoteBlockModel::TextRole:
        model_->setBlockText(blockIndex, value);
        break;
    case NoteBlockModel::ItemsRole:
        model_->setListItem(blockIndex, fieldIndex, value);
        break;
    case NoteBlockModel::CellsRole:
        model_->setTableCell(blockIndex, fieldIndex, value);
        break;
    case NoteBlockModel::UrlRole:
        model_->setMediaUrl(blockIndex, value);
        break;
    case NoteBlockModel::AltRole:
        model_->setMediaTitle(blockIndex, value);
        break;
    case NoteBlockModel::MediaDisplayWidthRole:
        model_->setMediaDisplayWidth(blockIndex, value.toInt());
        break;
    case NoteBlockModel::MediaAlignmentRole:
        model_->setMediaAlignment(blockIndex, value);
        break;
    case NoteBlockModel::LanguageRole:
        model_->setCodeLanguage(blockIndex, value);
        break;
    case NoteBlockModel::MediaTranscriptRole:
        model_->setMediaTranscript(blockIndex, value);
        break;
    }
}

void NoteEditor::updateMediaPreviewUrls()
{
    QHash<QString, QString> urls;
    for (const auto &reference : media_) {
        if (reference.isValid() && reference.mediaType.startsWith(QLatin1String("image/"))) {
            if (LocalMediaStore::instance()->contains(reference)) {
                urls.insert(reference.uri(), LocalMediaImageProvider::imageUrl(reference));
            } else {
                auto url = remotePreviewUrls_.value(reference.uri());
                if (!url.isEmpty() && remotePreviewReferences_.value(reference.uri()) != reference) {
                    MediaRangeService::releaseUrl(url);
                    url = QUrl();
                    remotePreviewUrls_.remove(reference.uri());
                }
                if (url.isEmpty()) {
                    url = MediaRangeService::urlFor(reference);
                    if (!url.isEmpty()) {
                        remotePreviewUrls_.insert(reference.uri(), url);
                        remotePreviewReferences_.insert(reference.uri(), reference);
                    }
                }
                if (!url.isEmpty())
                    urls.insert(reference.uri(), url.toString());
            }
        } else if (reference.isValid() && reference.mediaType.startsWith(QLatin1String("video/"))) {
            // Prefer the high-quality encrypted local sidecar. A synchronized
            // tiny thumbnail remains available while the video is still remote.
            if (reference.posterBlobId.size() == 32
                && LocalMediaStore::instance()->containsManagedBlob(reference.posterBlobId)) {
                urls.insert(reference.uri(),
                            QStringLiteral("image://anykeep-media/%1")
                                .arg(QString::fromLatin1(reference.posterBlobId.toHex())));
            } else if (MediaReference::isValidVideoThumbnail(reference.videoThumbnailJpeg)) {
                urls.insert(reference.uri(),
                            QStringLiteral("data:image/jpeg;base64,%1")
                                .arg(QString::fromLatin1(reference.videoThumbnailJpeg.toBase64())));
            }
        }
    }
    for (auto it = remotePreviewUrls_.begin(); it != remotePreviewUrls_.end();) {
        if (!urls.contains(it.key()) || urls.value(it.key()) != it.value().toString()) {
            MediaRangeService::releaseUrl(it.value());
            remotePreviewReferences_.remove(it.key());
            it = remotePreviewUrls_.erase(it);
        } else
            ++it;
    }
    model_->setPreviewUrls(urls);
}

bool NoteEditor::applyStorageRefresh(const Note &note)
{
    if (!acceptsStorageRefresh() || !note.isLoaded() || note.storage() != note_.storage() || note.id() != note_.id()
        || note_.id().isEmpty())
        return false;
    const auto                 oldText     = text_;
    const auto                 oldFormat   = format_;
    const auto                 oldFolder   = folderId();
    const bool                 oldFavorite = isFavorite();
    QScopedValueRollback<bool> refreshing(applyingStorageRefresh_, true);
    note_ = note;
    loadFromNote();
    setMedia(note.media());
    if (oldText != text_ || oldFormat != format_)
        loadDocument(text_, format_);
    if (oldText != text_)
        emit textChanged();
    if (oldFormat != format_)
        emit formatChanged();
    if (oldFolder != folderId())
        emit folderIdChanged();
    if (oldFavorite != isFavorite())
        emit favoriteChanged();
    return true;
}

bool NoteEditor::reloadNewerDraft()
{
    if (dirty_)
        return false;
    const auto draft = drafts_->editingDraft(draftId_);
    if (!draft || draft.value.state != DraftRecord::Editing || draft.value.revision <= draftRevision_)
        return false;
    const auto previousFolderId = note_.folderId();
    const bool previousFavorite = note_.isFavorite();
    adoptEditingDraft(draft.value);
    loadFromNote();
    media_ = note_.media();
    model_->load(text_, isMarkdown());
    updateMediaPreviewUrls();
    setMetadataDirty(false);
    setDirty(false);
    emit textChanged();
    emit formatChanged();
    if (previousFolderId != note_.folderId())
        emit folderIdChanged();
    if (previousFavorite != note_.isFavorite())
        emit favoriteChanged();
    return true;
}

} // namespace AnyKeep
