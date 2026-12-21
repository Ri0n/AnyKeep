#include <QtTest>

#include <QBuffer>
#include <QClipboard>
#include <QColor>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextDocument>

#include <cstring>

#include "draftmanager.h"
#include "draftstore.h"
#include "editorplatformbackend.h"
#include "localmediastore.h"
#include "mediasource.h"
#include "noteblockmodel.h"
#include "notedata.h"
#include "noteeditor.h"
#include "notehighlighter.h"
#include "noterule.h"
#include "notestorage.h"
#include "notetransfercontroller.h"
#include "secureenvelope.h"
#include "spellcheckprovider.h"
#include "videothumbnailgenerator.h"

using namespace AnyKeep;

namespace AnyKeep {
class NoteEditorClipboardTestAccess {
public:
    static QString    rootPath(LocalMediaStore &store) { return store.rootPath_; }
    static QByteArray masterKey(LocalMediaStore &store)
    {
        const QMutexLocker locker(&store.masterKeyMutex_);
        return store.masterKey_;
    }
    static void setProfile(LocalMediaStore &store, const QString &root, const QByteArray &key)
    {
        const QMutexLocker locker(&store.masterKeyMutex_);
        store.rootPath_  = root;
        store.masterKey_ = key;
    }
};
} // namespace AnyKeep

namespace {
class MemoryDraftStore final : public DraftStore {
public:
    DraftStoreError write(const DraftRecord &record) override
    {
        drafts.insert(record.id, record);
        return {};
    }

    DraftStoreResult<DraftRecord> load(const QUuid &id) const override
    {
        const auto draft = drafts.constFind(id);
        if (draft == drafts.cend())
            return { {}, { DraftStoreError::NotFound, QStringLiteral("not found") } };
        return { draft.value(), {} };
    }

    DraftStoreResult<QList<DraftRecord>> records() const override { return { drafts.values(), {} }; }

    DraftStoreError transition(const QUuid &id, DraftRecord::State state) override
    {
        auto draft = drafts.find(id);
        if (draft == drafts.end())
            return { DraftStoreError::NotFound, QStringLiteral("not found") };
        draft->state = state;
        return {};
    }

    DraftStoreError remove(const QUuid &id) override
    {
        return drafts.remove(id) ? DraftStoreError {}
                                 : DraftStoreError { DraftStoreError::NotFound, QStringLiteral("not found") };
    }

    QHash<QUuid, DraftRecord> drafts;
};

class MemoryMediaSource final : public MediaSource {
public:
    explicit MemoryMediaSource(QByteArray bytes) : bytes_(std::move(bytes)) {}

    bool open(QString *error) override
    {
        if (error)
            error->clear();
        return true;
    }
    void   close() override {}
    qint64 size() const override { return bytes_.size(); }
    qint64 read(qint64 offset, char *data, qint64 maxSize, QString *error) override
    {
        if (offset < 0 || maxSize < 0 || offset > bytes_.size() || (!data && maxSize)) {
            if (error)
                *error = QStringLiteral("Invalid cached read");
            return -1;
        }
        const qint64 count = qMin<qint64>(maxSize, bytes_.size() - offset);
        if (count > 0)
            std::memcpy(data, bytes_.constData() + offset, count);
        return count;
    }

private:
    QByteArray bytes_;
};

Note plainNote(const QString &title = QStringLiteral("Title"), const QString &body = QStringLiteral("Body"))
{
    Note note(new NoteData(nullptr));
    note.setTitle(title);
    note.setText(body, Note::PlainText);
    return note;
}

class FavoriteStorage final : public NoteStorage {
public:
    explicit FavoriteStorage(QString id = QStringLiteral("favorite-test")) : id_(std::move(id)) {}

    bool                init() override { return true; }
    const QString       systemName() const override { return id_; }
    const QString       name() const override { return QStringLiteral("Favorite test"); }
    QIcon               storageIcon() const override { return {}; }
    QIcon               noteIcon() const override { return {}; }
    bool                isAccessible() const override { return true; }
    QList<Note::Format> availableFormats() const override { return { Note::Markdown, Note::PlainText }; }
    bool                supportsFavorite() const override { return true; }
    QList<Note>         noteList(int = 0) override { return {}; }
    Note                note(const QString &) override { return {}; }
    Note                createNote() override { return Note(new NoteData(this)); }
    bool                saveNote(const Note &) override { return true; }
    void                removeNote(const QString &) override {}

private:
    QString id_;
};

class RejectAllSpellCheckProvider final : public SpellCheckProvider {
public:
    QString     id() const override { return QStringLiteral("test"); }
    QString     displayName() const override { return QStringLiteral("Test"); }
    bool        isValid() const override { return true; }
    bool        isCorrect(const QString &) const override { return false; }
    QStringList suggestions(const QString &) const override { return {}; }
    void        addToDictionary(const QString &) override {}

protected:
    void onDisabled(DisableMode) override {}
};
} // namespace

class NoteEditorTest : public QObject {
    Q_OBJECT

private slots:
    void spellCheckPreferenceIsSharedAndPersistsPerNote()
    {
        const auto oldOrganization = QCoreApplication::organizationName();
        const auto oldDomain = QCoreApplication::organizationDomain();
        const auto testOrganization = QStringLiteral("anykeep-spellcheck-test-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QCoreApplication::setOrganizationName(testOrganization);
        QCoreApplication::setOrganizationDomain(testOrganization + QStringLiteral(".invalid"));
        const auto cleanup = qScopeGuard([&] {
            QSettings().clear();
            QCoreApplication::setOrganizationName(oldOrganization);
            QCoreApplication::setOrganizationDomain(oldDomain);
        });

        FavoriteStorage firstStorage(QStringLiteral("spellcheck-first"));
        FavoriteStorage secondStorage(QStringLiteral("spellcheck-second"));
        auto makeNote = [](FavoriteStorage &storage) {
            auto note = storage.createNote();
            note.setId(QStringLiteral("same/note-id"));
            note.setTitle(QStringLiteral("Title"));
            note.setText(QStringLiteral("Body"), Note::PlainText);
            return note;
        };
        const auto firstNote = makeNote(firstStorage);
        const auto secondNote = makeNote(secondStorage);
        auto store = std::make_unique<MemoryDraftStore>();
        auto *data = store.get();
        DraftManager drafts(std::move(store));

        {
            NoteEditor first(firstNote, drafts);
            NoteEditor second(secondNote, drafts);
            EditorPlatformBackend firstView(&first);
            EditorPlatformBackend otherView(&first);
            QVERIFY(firstView.spellCheckEnabled());
            QVERIFY(otherView.spellCheckEnabled());
            QSignalSpy otherViewChanged(&otherView, &EditorPlatformBackend::spellCheckEnabledChanged);

            firstView.setSpellCheckEnabled(false);
            QVERIFY(!first.spellCheckEnabled());
            QVERIFY(!otherView.spellCheckEnabled());
            QCOMPARE(otherViewChanged.count(), 1);
            QVERIFY(!first.isDirty());
            QVERIFY(data->drafts.isEmpty());

            firstView.setEditor(&second);
            QVERIFY(firstView.spellCheckEnabled());
            QVERIFY(!otherView.spellCheckEnabled());
            firstView.setEditor(&first);
            QVERIFY(!firstView.spellCheckEnabled());
            QVERIFY(first.close());
            QVERIFY(second.close());
            QVERIFY(data->drafts.isEmpty());
            QSettings settings;
            settings.beginGroup(QStringLiteral("editor/noteSpellCheck/drafts"));
            QVERIFY(settings.childKeys().isEmpty());
        }

        {
            NoteEditor reopened(firstNote, drafts);
            EditorPlatformBackend view(&reopened);
            QVERIFY(!view.spellCheckEnabled());
            view.setSpellCheckEnabled(true);
            QVERIFY(!reopened.isDirty());
            QVERIFY(reopened.close());
        }
        NoteEditor reopened(firstNote, drafts);
        QVERIFY(reopened.spellCheckEnabled());
        QVERIFY(reopened.close());
    }

    void audioFilenameUsesManifestNotEditableTitle()
    {
        DraftManager   drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor     editor(plainNote(), drafts);
        MediaReference media;
        media.id           = QUuid::createUuid();
        media.blobId       = QByteArray(32, 'm');
        media.checksum     = QByteArray(32, 'c');
        media.portableName = QStringLiteral("portable-recording.m4a");
        media.originalName = QStringLiteral("C:\\\\Recordings\\\\Voice message.m4a");
        media.mediaType    = QStringLiteral("audio/mp4");
        editor.setMedia({ media });

        QCOMPARE(editor.mediaFileName(media.uri()), QStringLiteral("Voice message.m4a"));
        // An editable title must not replace the actual filename in the card.
        editor.model()->insertMedia(1, media.uri(), QStringLiteral("Audio title"), media.mediaType);
        QCOMPARE(editor.mediaFileName(media.uri()), QStringLiteral("Voice message.m4a"));

        media.originalName.clear();
        editor.setMedia({ media });
        QCOMPARE(editor.mediaFileName(media.uri()), QStringLiteral("portable-recording.m4a"));

        const auto legacyUri = QStringLiteral("anykeep-media:/00000000-0000-0000-0000-000000000000/")
            + QString::fromUtf8(QUrl::toPercentEncoding(QStringLiteral("Звук с пробелами.ogg")));
        QCOMPARE(editor.mediaFileName(legacyUri), QStringLiteral("Звук с пробелами.ogg"));
    }

    void bulkTagInsertionUsesCanonicalTagLine()
    {
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        Note         note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Body paragraph"), Note::Markdown);
        NoteEditor editor(note, drafts);

        QVERIFY(editor.addTag(QStringLiteral("#first")));
        QVERIFY(editor.addTag(QStringLiteral("second")));
        QVERIFY(editor.addTag(QStringLiteral("first")));
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::TagLine));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::TagsRole).toStringList(),
                 QStringList({ QStringLiteral("first"), QStringLiteral("second") }));
        QCOMPARE(editor.note().tags(), QStringList({ QStringLiteral("first"), QStringLiteral("second") }));
        QCOMPARE(editor.model()->rowCount(), 3);
        QVERIFY(editor.model()->contents().contains(QStringLiteral("#first #second")));
        QVERIFY(editor.model()->contents().contains(QStringLiteral("Body paragraph")));
        QVERIFY(editor.save());
        const auto durable = drafts.editingDraft(editor.draftId());
        QVERIFY(durable);
        QCOMPARE(durable.value.tags, QStringList({ QStringLiteral("first"), QStringLiteral("second") }));
        QVERIFY(durable.value.body.contains(QStringLiteral("#first #second")));
    }

    void bulkTagInsertionPreservesPlainTextBody()
    {
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(plainNote(QStringLiteral("Title"), QStringLiteral("Body\nsecond line")), drafts);
        QVERIFY(editor.addTag(QStringLiteral("alpha")));
        QVERIFY(editor.addTag(QStringLiteral("beta")));
        QCOMPARE(editor.note().tags(), QStringList({ QStringLiteral("alpha"), QStringLiteral("beta") }));
        QCOMPARE(editor.note().text(), QStringLiteral("#alpha #beta\nBody\nsecond line"));
        QVERIFY(!editor.addTag(QStringLiteral("invalid tag!")));
        QVERIFY(editor.save());
        const auto durable = drafts.editingDraft(editor.draftId());
        QVERIFY(durable);
        QCOMPARE(durable.value.tags, QStringList({ QStringLiteral("alpha"), QStringLiteral("beta") }));
    }

    void bulkMetadataUpdatesOnePendingDraft()
    {
        DraftManager    drafts(std::make_unique<MemoryDraftStore>());
        FavoriteStorage storage;
        auto            note = storage.createNote();
        note.setId(QStringLiteral("remote-note"));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        QUuid draftId;
        {
            NoteEditor editor(note, drafts);
            draftId = editor.draftId();
            QVERIFY(editor.addTag(QStringLiteral("original")));
            QVERIFY(editor.save());
            QVERIFY(editor.close());
        }

        const auto before = drafts.pendingDraftForNote(storage.systemName(), note.id());
        QVERIFY(before);
        QCOMPARE(before.value.id, draftId);
        const auto originalRevision = before.value.revision;
        QVERIFY(!drafts.updatePendingMetadata(draftId, QStringLiteral("added"), 1));
        const auto after = drafts.pendingDraftForNote(storage.systemName(), note.id());
        QVERIFY(after);
        QCOMPARE(after.value.id, draftId);
        QVERIFY(after.value.revision > originalRevision);
        QVERIFY(after.value.backendData.value(QString::fromLatin1(FavoriteBackendKey)).toBool());
        QCOMPARE(after.value.tags, QStringList({ QStringLiteral("original"), QStringLiteral("added") }));
        QVERIFY(after.value.body.contains(QStringLiteral("#original #added")));
        QVERIFY(after.value.body.contains(QStringLiteral("Body")));
        const auto unchanged = after.value.revision;
        QVERIFY(!drafts.updatePendingMetadata(draftId, QStringLiteral("added"), 1));
        QCOMPARE(drafts.pendingDraftForNote(storage.systemName(), note.id()).value.revision, unchanged);
        QVERIFY(drafts.updatePendingMetadata(draftId, QStringLiteral("invalid tag!")));
    }

    void bulkTagsDoNotPublishRecoveredEditingDraft()
    {
        auto        store = std::make_unique<MemoryDraftStore>();
        const auto  id    = QUuid::createUuid();
        DraftRecord record;
        record.id     = id;
        record.state  = DraftRecord::Editing;
        record.title  = QStringLiteral("Recovered");
        record.body   = QStringLiteral("Not yet finished");
        record.format = Note::Markdown;
        QVERIFY(!store->write(record));
        DraftManager drafts(std::move(store));

        QVERIFY(!drafts.updatePendingMetadata(id, QStringLiteral("pending")));
        const auto updated = drafts.editingDraft(id);
        QVERIFY(updated);
        QCOMPARE(updated.value.state, DraftRecord::Editing);
        QCOMPARE(updated.value.tags, QStringList({ QStringLiteral("pending") }));
        QVERIFY(updated.value.body.contains(QStringLiteral("Not yet finished")));
    }

    void derivedMediaPreviewsSurviveUndoWithoutAddingAnUndoStep()
    {
        DraftManager   drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor     editor(plainNote(), drafts);
        MediaReference video;
        video.id           = QUuid::createUuid();
        video.blobId       = QByteArray(32, 'v');
        video.checksum     = QByteArray(32, 'c');
        video.portableName = QStringLiteral("clip.mp4");
        video.mediaType    = QStringLiteral("video/mp4");
        editor.beginHistoryTransaction(QStringLiteral("insert-media"));
        editor.setMedia({ video });
        editor.model()->insertMedia(editor.model()->rowCount(), video.uri(), QStringLiteral("Video"), video.mediaType);
        editor.endHistoryTransaction();
        const auto insertUndoText = editor.undoText();

        video.posterFrameMs = 1000;
        QImage frame(120, 60, QImage::Format_RGB32);
        frame.fill(Qt::blue);
        video.videoThumbnailJpeg = VideoThumbnailGenerator::encodeTinyJpeg(frame);
        video.posterBlobId       = QByteArray(32, 'p');
        editor.setMedia({ video });
        QCOMPARE(editor.undoText(), insertUndoText);

        editor.beginHistoryTransaction(QStringLiteral("insert-text"));
        editor.model()->appendText(QStringLiteral("After video"));
        editor.endHistoryTransaction();
        QVERIFY(editor.undo());
        QCOMPARE(editor.media(), QList<MediaReference> { video });
        QVERIFY(editor.undo());
        QVERIFY(editor.media().isEmpty());
        QVERIFY(!editor.canUndo());
        QVERIFY(editor.redo());
        QCOMPARE(editor.media(), QList<MediaReference> { video });
        QVERIFY(editor.redo());
        QCOMPARE(editor.media(), QList<MediaReference> { video });
    }

    void garbageCollectionKeepsMediaHeldByRedoAndClipboard()
    {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        LocalMediaStore store(profile.path(), SecureEnvelope::generateMasterKey());
        DraftManager    drafts(std::make_unique<MemoryDraftStore>());
        const auto collect   = [&] { return store.collectGarbage([](LocalMediaReachability &) { return QString(); }); };
        auto      *clipboard = QGuiApplication::clipboard();
        const auto clearClipboard = qScopeGuard([clipboard] { clipboard->clear(); });
        QByteArray blobId;
        {
            NoteEditor editor(plainNote(), drafts);
            editor.setMarkdown(true);
            editor.resetHistory();
            {
                const auto imported = store.importData("undo payload", QStringLiteral("attachment.bin"), {});
                QVERIFY(imported);
                blobId = imported.value.blobId;
                editor.beginHistoryTransaction(QStringLiteral("insert-attachment"));
                editor.setMedia({ imported.value });
                editor.model()->insertAttachment(editor.model()->rowCount(), imported.value.uri(),
                                                 imported.value.originalName, imported.value.mediaType,
                                                 imported.value.size);
                editor.endHistoryTransaction();
            }
            QDirIterator files(profile.path(), QStringList { QStringLiteral("*.blob") }, QDir::Files,
                               QDirIterator::Subdirectories);
            QVERIFY(files.hasNext());
            QFile blob(files.next());
            QVERIFY(blob.open(QIODevice::ReadWrite));
            QVERIFY(blob.setFileTime(QDateTime::currentDateTimeUtc().addDays(-2), QFileDevice::FileModificationTime));
            blob.close();

            QVERIFY(editor.undo());
            QVERIFY(editor.media().isEmpty());
            QCOMPARE(collect().reclaimedBytes, 0);
            QVERIFY(store.containsManagedBlob(blobId));
            QVERIFY(editor.redo());
            QCOMPARE(editor.media().constFirst().blobId, blobId);
            const auto attachmentId = editor.media().constFirst().id;
            QVERIFY(!editor.removeAttachmentById(QUuid::createUuid()));
            QVERIFY(editor.removeAttachmentById(attachmentId));
            QVERIFY(editor.media().isEmpty());
            QVERIFY(!editor.model()->contents().contains(attachmentId.toString(QUuid::WithoutBraces)));
            QVERIFY(editor.undo());
            QCOMPARE(editor.media().constFirst().blobId, blobId);
            QCOMPARE(editor.media().constFirst().id, attachmentId);
            editor.copyDocumentToClipboard();
            QVERIFY(clipboard->mimeData());
            QVERIFY(clipboard->mimeData()->hasFormat(QString::fromLatin1(NoteTransferController::FragmentMimeType)));
        }
        QCOMPARE(collect().reclaimedBytes, 0);
        QVERIFY(store.containsManagedBlob(blobId));
        clipboard->clear();
        QVERIFY(collect().reclaimedBytes > 0);
        QVERIFY(!store.containsManagedBlob(blobId));
    }

    void spellCheckSkipsInlineCode()
    {
        QTextDocument document;
        document.setMarkdown(QStringLiteral("misspelled `inlinecode` misspelled"));
        NoteHighlighter highlighter(&document);
        const auto      extension = makeSpellCheckExtension(std::make_shared<RejectAllSpellCheckProvider>());
        highlighter.addExtension(extension, NoteHighlighter::SpellCheck);
        highlighter.rehighlight();

        const QString plain          = document.toPlainText();
        const int     inlineStart    = plain.indexOf(QStringLiteral("inlinecode"));
        int           spellingRanges = 0;
        for (QTextBlock block = document.begin(); block.isValid(); block = block.next()) {
            if (!block.layout())
                continue;
            for (const auto &range : block.layout()->formats()) {
                if (!range.format.property(SpellCheckFormatProperty).toBool())
                    continue;
                ++spellingRanges;
                const int start = block.position() + range.start;
                QVERIFY(start < inlineStart || start >= inlineStart + 10);
            }
        }
        QCOMPARE(spellingRanges, 2);
    }

    void noteCopiesDetachBeforeMutation()
    {
        const auto original = plainNote();
        auto       edited   = original;

        edited.setTitle(QStringLiteral("Changed"));
        edited.setText(QStringLiteral("New body"), Note::PlainText);
        edited.setFolderId(QUuid::createUuid());
        edited.setFavorite(true);
        edited.setLastChangeUTC(QDateTime::currentDateTimeUtc());
        edited.setBackendValue(QStringLiteral("revision"), 2);

        QCOMPARE(original.title(), QStringLiteral("Title"));
        QCOMPARE(original.text(), QStringLiteral("Body"));
        QVERIFY(original.folderId().isNull());
        QVERIFY(!original.isFavorite());
        QVERIFY(!original.lastChangeUTC().isValid());
        QVERIFY(!original.backendValue(QStringLiteral("revision")).isValid());
        QCOMPARE(edited.title(), QStringLiteral("Changed"));
        QCOMPARE(edited.text(), QStringLiteral("New body"));
        QVERIFY(!edited.folderId().isNull());
        QVERIFY(edited.isFavorite());
    }

    void unchangedEditorDoesNotCreateDraft()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        QCOMPARE(editor.text(), QStringLiteral("Title\nBody"));
        QVERIFY(!editor.isDirty());
        QVERIFY(editor.close());
        QVERIFY(data->drafts.isEmpty());
    }

    void favoriteMetadataFollowsEveryDraftCheckpoint()
    {
        FavoriteStorage storage;
        Note            note(new NoteData(&storage));
        note.setId(QStringLiteral("favorite-note"));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("Body"), Note::PlainText);
        note.setBackendValue(QStringLiteral("etag"), QStringLiteral("base-etag"));

        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(note, drafts);

        editor.setFavorite(true);
        QVERIFY(editor.isFavorite());
        QVERIFY(editor.save());
        auto record = data->drafts.value(editor.draftId());
        QVERIFY(record.backendData.value(QString::fromLatin1(FavoriteBackendKey)).toBool());
        QCOMPARE(record.backendData.value(QStringLiteral("etag")).toString(), QStringLiteral("base-etag"));

        editor.setFavorite(false);
        QVERIFY(!editor.isFavorite());
        QVERIFY(editor.save());
        record = data->drafts.value(editor.draftId());
        QVERIFY(record.backendData.contains(QString::fromLatin1(FavoriteBackendKey)));
        QVERIFY(!record.backendData.value(QString::fromLatin1(FavoriteBackendKey)).toBool());
        QCOMPARE(record.backendData.value(QStringLiteral("etag")).toString(), QStringLiteral("base-etag"));
    }

    void firstMarkdownHeadingWithLeadingEmptyLinesBecomesTitle()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        Note         note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::Markdown);
        NoteEditor editor(note, drafts);

        const QString heading  = QStringLiteral("# Открытые задачи и эпики по `component = Platform_HWS`");
        const QString expected = QStringLiteral("Открытые задачи и эпики по component = Platform_HWS");
        editor.setText(QStringLiteral("\n\n") + heading + QStringLiteral("\n\nNext paragraph"));
        QCOMPARE(editor.model()->blockTypeAt(0), int(NoteBlockModel::Heading));
        QCOMPARE(editor.displayTitle(), expected);
        QCOMPARE(editor.note().title(), heading);
        QCOMPARE(editor.note().text(), QStringLiteral("Next paragraph"));
        QVERIFY(editor.save());
        const auto persisted = data->drafts.value(editor.draftId());
        QCOMPARE(persisted.title, heading);
        QCOMPARE(persisted.body, QStringLiteral("Next paragraph"));
        QCOMPARE(persisted.format, Note::Markdown);
    }

    void leadingPlainTextEmptyLinesDoNotBecomeTheTitle()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(QString(), QString()), drafts);

        editor.setText(QStringLiteral("\n\nPlain title\nBody"));
        QCOMPARE(editor.displayTitle(), QStringLiteral("Plain title"));
        QCOMPARE(editor.note().title(), QStringLiteral("Plain title"));
        QCOMPARE(editor.note().text(), QStringLiteral("Body"));
        QVERIFY(editor.save());
        const auto draft = data->drafts.value(editor.draftId());
        QCOMPARE(draft.title, QStringLiteral("Plain title"));
        QCOMPARE(draft.body, QStringLiteral("Body"));
    }

    void markdownTitleRemovesStylingInExternalPresentation()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("# **Bold** and _emphasis_ with `inline code`"));
        note.setText(QStringLiteral("Body"), Note::Markdown);
        QCOMPARE(note.displayTitle(), QStringLiteral("Bold and emphasis with inline code"));
        QCOMPARE(note.title(), QStringLiteral("# **Bold** and _emphasis_ with `inline code`"));
    }

    void markdownEditorDoesNotCheckpointExtraTitleBlankLines()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        Note         note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Moved note"));
        note.setText(QStringLiteral("Original body"), Note::Markdown);
        NoteEditor editor(note, drafts);

        // Some Qt Markdown serializers, especially on Windows, insert an
        // extra paragraph separator between title and body. It must never
        // turn into a leading newline in the persisted draft.
        editor.setText(QStringLiteral("Moved note\n\n\nLatest local body"));
        QCOMPARE(editor.note().title(), QStringLiteral("Moved note"));
        QCOMPARE(editor.note().text(), QStringLiteral("Latest local body"));
        QVERIFY(editor.save());
        const auto persisted = data->drafts.value(editor.draftId());
        QCOMPARE(persisted.body, QStringLiteral("Latest local body"));
    }

    void markdownTagLineIsCheckpointedAsTags()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QString(), Note::Markdown);

        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(note, drafts);

        editor.setText(QStringLiteral("Title\n\n#tb #interview\n\nhello"));
        QVERIFY(editor.save());
        const auto record = data->drafts.value(editor.draftId());
        QCOMPARE(record.body, QStringLiteral("#tb #interview\n\nhello"));
        QCOMPARE(record.tags, QStringList({ QStringLiteral("tb"), QStringLiteral("interview") }));

        NoteRule rule;
        rule.id         = QUuid::createUuid();
        rule.name       = QStringLiteral("Tomboy");
        rule.revision   = 1;
        rule.modifiedAt = QDateTime::currentDateTimeUtc();
        rule.conditions = { { NoteRuleConditionKind::HasTag, QStringLiteral("#tb"), false } };
        NoteRuleAction action;
        action.kind      = NoteRuleActionKind::SelectStorage;
        action.storageId = QStringLiteral("tomboy");
        rule.actions     = { action };

        NoteRuleEvaluationInput input;
        input.storageId       = QStringLiteral("ptf");
        input.noteId          = record.id.toString(QUuid::WithoutBraces);
        input.title           = record.title;
        input.tags            = record.tags;
        input.text            = record.body;
        input.textAvailable   = true;
        const auto evaluation = NoteRuleEvaluator::evaluate({ rule }, input);
        QVERIFY2(evaluation, qPrintable(evaluation.error.message));
        QCOMPARE(evaluation.matchedRuleIds, QList<QUuid> { rule.id });
        QCOMPARE(evaluation.storageId, QStringLiteral("tomboy"));
    }

    void plainTextSecondLineIsCheckpointedAsTags()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(QStringLiteral("Title"), QString()), drafts);

        editor.setText(QStringLiteral("Title\n#tb #interview\nhello"));
        QVERIFY(editor.save());
        const auto record = data->drafts.value(editor.draftId());
        QCOMPARE(record.body, QStringLiteral("#tb #interview\nhello"));
        QCOMPARE(record.tags, QStringList({ QStringLiteral("tb"), QStringLiteral("interview") }));
    }

    void programmaticReplacementSynchronizesStructuralModel()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::Markdown);

        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(note, drafts);

        editor.setText(QStringLiteral("Selected title\n\nSelected body"));
        QCOMPARE(editor.model()->contents(), QStringLiteral("Selected title\n\nSelected body"));
        QVERIFY(editor.isDirty());
        QVERIFY(editor.save());
        const auto record = data->drafts.value(editor.draftId());
        QCOMPARE(record.title, QStringLiteral("Selected title"));
        QCOMPARE(record.body, QStringLiteral("Selected body"));
        QCOMPARE(record.format, Note::Markdown);
    }

    void codeOnlyDocumentCheckpointsWithAnEmptyTitle()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::Markdown);

        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(note, drafts);
        editor.model()->insertCodeBlock(1, QStringLiteral("qml"));
        editor.model()->setBlockText(1, QStringLiteral("Item {\n    property int value: 1\n}"));

        QCOMPARE(editor.displayTitle(), QStringLiteral("QML code"));
        QVERIFY(editor.save());
        const auto record = data->drafts.value(editor.draftId());
        QCOMPARE(record.title, QString());
        QCOMPARE(record.body, QStringLiteral("```qml\nItem {\n    property int value: 1\n}\n```"));
    }

    void copiesStructuredSelectionAsMarkdownPlainText()
    {
        Note note(new NoteData(nullptr));
        note.setTitle(QStringLiteral("Title"));
        note.setText(QStringLiteral("| **cell** | Other |\n| --- | --- |\n| value | value |"), Note::Markdown);

        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(note, drafts);
        QCOMPARE(editor.model()->blockTypeAt(1), int(NoteBlockModel::Table));

        const QVariantList ranges { QVariantMap { { QStringLiteral("blockIndex"), 1 },
                                                  { QStringLiteral("listItemIndex"), -1 },
                                                  { QStringLiteral("tableCellIndex"), 0 },
                                                  { QStringLiteral("markdown"), QStringLiteral("**cell**") },
                                                  { QStringLiteral("wholeEditor"), true },
                                                  { QStringLiteral("before"), QString() },
                                                  { QStringLiteral("after"), QString() } } };

        QVERIFY(editor.copySelectionToClipboard(ranges));
        QCOMPARE(QGuiApplication::clipboard()->mimeData()->text(), QStringLiteral("cell"));

        QVERIFY(editor.copySelectionAsMarkdownToClipboard(ranges));
        const QMimeData *mimeData = QGuiApplication::clipboard()->mimeData();
        QVERIFY(mimeData);
        const QString markdown
            = QString::fromUtf8(mimeData->data(QString::fromLatin1(NoteTransferController::MarkdownMimeType)));
        QCOMPARE(mimeData->text(), markdown);
        QVERIFY2(markdown.startsWith(QStringLiteral("| cell |\n| --- |")), qPrintable(markdown));
        QVERIFY(mimeData->hasFormat(QString::fromLatin1(NoteTransferController::FragmentMimeType)));

        editor.copyMarkdownAsPlainTextToClipboard(QStringLiteral("**bold**"));
        mimeData = QGuiApplication::clipboard()->mimeData();
        QVERIFY(mimeData);
        QCOMPARE(mimeData->text(), QStringLiteral("**bold**"));
        QCOMPARE(QString::fromUtf8(mimeData->data(QString::fromLatin1(NoteTransferController::MarkdownMimeType))),
                 QStringLiteral("**bold**"));
    }

    void discardAndCloseRemovesPersistedUnpublishedDraft()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        QVERIFY(editor.noteId().isEmpty());
        editor.setText(QStringLiteral("Temporary\nSelection"));
        QVERIFY(editor.save());
        QVERIFY(data->drafts.contains(editor.draftId()));
        QVERIFY(editor.discardAndClose());
        QVERIFY(!data->drafts.contains(editor.draftId()));
    }

    void checkpointThenCloseTransitionsDraft()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setText(QStringLiteral("Changed\nNew body"));
        QVERIFY(editor.isDirty());
        QVERIFY(editor.save());
        QVERIFY(!editor.isDirty());

        const auto checkpoint = data->drafts.value(editor.draftId());
        QCOMPARE(checkpoint.state, DraftRecord::Editing);
        QCOMPARE(checkpoint.title, QStringLiteral("Changed"));
        QCOMPARE(checkpoint.body, QStringLiteral("New body"));
        QCOMPARE(checkpoint.revision, quint64(1));

        QVERIFY(editor.close());
        QCOMPARE(data->drafts.value(editor.draftId()).state, DraftRecord::NeedsRouting);
    }

    void folderOnlyChangeIsCheckpointed()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);
        const auto   folder = QUuid::createUuid();

        editor.setFolderId(folder);
        QVERIFY(editor.isDirty());
        QVERIFY(editor.save());
        QVERIFY(!editor.isDirty());
        QCOMPARE(data->drafts.value(editor.draftId()).folderId, folder);

        editor.setFolderId({});
        QVERIFY(editor.isDirty());
        QVERIFY(editor.save());
        QVERIFY(data->drafts.value(editor.draftId()).folderId.isNull());
    }

    void explicitFolderChoiceIsCheckpointed()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setFolderId(QUuid::createUuid());
        editor.setFolderUserOverride();
        QVERIFY(editor.save());
        QVERIFY(data->drafts.value(editor.draftId()).folderUserOverride);
    }

    void metadataOnlyFolderPersistenceLeavesContentDirtyStateIntact()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);
        const auto   folder = QUuid::createUuid();
        QSignalSpy   folderChanged(&editor, &NoteEditor::folderIdChanged);

        editor.setFolderId(folder);
        QCOMPARE(folderChanged.count(), 1);
        QVERIFY(editor.isDirty());
        editor.markFolderPersisted(folder);
        QVERIFY(!editor.isDirty());

        editor.setText(QStringLiteral("Changed\nBody"));
        QVERIFY(editor.isDirty());
        editor.markFolderPersisted(folder);
        QVERIFY(editor.isDirty());
    }

    void editingDraftRestoresFolderMetadata()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        DraftRecord  draft;
        draft.id       = QUuid::createUuid();
        draft.title    = QStringLiteral("Draft title");
        draft.body     = QStringLiteral("Draft body");
        draft.format   = Note::PlainText;
        draft.folderId = QUuid::createUuid();
        draft.revision = 1;
        data->drafts.insert(draft.id, draft);

        NoteEditor editor(plainNote(), drafts, draft.id);
        QCOMPARE(editor.folderId(), draft.folderId);
        QVERIFY(!editor.isDirty());
    }

    void modelEditIsCheckpointed()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.model()->setContents(QStringLiteral("Model title\nModel body"));

        QCOMPARE(editor.text(), QStringLiteral("Model title\nModel body"));
        QVERIFY(editor.isDirty());
        QVERIFY(editor.save());
        const auto checkpoint = data->drafts.value(editor.draftId());
        QCOMPARE(checkpoint.title, QStringLiteral("Model title"));
        QCOMPARE(checkpoint.body, QStringLiteral("Model body"));
    }

    void ownsDocumentHistoryWithoutAWidget()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.model()->setBlockText(0, QStringLiteral("Changed\nBody"));
        QVERIFY(editor.canUndo());
        QVERIFY(editor.undo());
        QCOMPARE(editor.text(), QStringLiteral("Title\nBody"));
        QVERIFY(editor.canRedo());
        QVERIFY(editor.redo());
        QCOMPARE(editor.text(), QStringLiteral("Changed\nBody"));
    }

    void structuralUndoPublishesRowChangesWithoutReset()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setMarkdown(true);
        editor.model()->load(QStringLiteral("Title\n\n## A\n\nfirst\n\nsecond\n\n## B"), true);
        editor.resetHistory();
        QCOMPARE(editor.model()->rowCount(), 4);

        editor.beginHistoryTransaction(QStringLiteral("convert-heading"), {});
        QCOMPARE(editor.model()->convertTextBlockToHeading(2, 8, 2), 3);
        editor.endHistoryTransaction({});
        QCOMPARE(editor.model()->rowCount(), 5);

        // History snapshots must not regenerate the whole document view.
        QStringList changes;
        connect(editor.model(), &NoteBlockModel::modelAboutToBeReset, this,
                [&changes] { changes << QStringLiteral("reset"); });
        connect(editor.model(), &NoteBlockModel::rowsRemoved, this,
                [&changes](const QModelIndex &, int first, int last) {
                    changes << QStringLiteral("-%1:%2").arg(first).arg(last);
                });
        connect(editor.model(), &NoteBlockModel::rowsInserted, this,
                [&changes](const QModelIndex &, int first, int last) {
                    changes << QStringLiteral("+%1:%2").arg(first).arg(last);
                });

        QVERIFY(editor.undo());
        QCOMPARE(changes, QStringList({ QStringLiteral("-2:3"), QStringLiteral("+2:2") }));
        QCOMPARE(editor.model()->contents(), QStringLiteral("Title\n\n## A\n\nfirst\n\nsecond\n\n## B"));

        changes.clear();
        QVERIFY(editor.redo());
        QCOMPARE(changes, QStringList({ QStringLiteral("-2:2"), QStringLiteral("+2:3") }));
        QCOMPARE(editor.model()->contents(), QStringLiteral("Title\n\n## A\n\nfirst\n\n## second\n\n## B"));
        disconnect(editor.model(), nullptr, this, nullptr);
    }

    void codeLanguageChangesParticipateInUndo()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setMarkdown(true);
        editor.model()->insertCodeBlock(1, QStringLiteral("python"));
        editor.resetHistory();

        editor.model()->setCodeLanguage(1, QStringLiteral("cpp"));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
        QVERIFY(editor.canUndo());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("python"));
        QVERIFY(editor.redo());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::LanguageRole).toString(),
                 QStringLiteral("cpp"));
    }

    void audioTranscriptChangesParticipateInUndo()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setMarkdown(true);
        const QString source = QStringLiteral("anykeep-media:/00000000-0000-0000-0000-000000000001/audio.m4a");
        editor.model()->insertMedia(1, source, QStringLiteral("Voice memo"), QStringLiteral("audio/*"), 2500);
        editor.model()->insertMedia(2, source, QStringLiteral("Duplicate voice memo"), QStringLiteral("audio/*"), 2500);
        editor.resetHistory();

        QVERIFY(editor.setMediaTranscript(2, QStringLiteral("Recognized text")));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaTranscriptRole).toString(),
                 QString());
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::MediaTranscriptRole).toString(),
                 QStringLiteral("Recognized text"));
        QVERIFY(editor.canUndo());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::MediaTranscriptRole).toString(),
                 QString());
        QVERIFY(editor.redo());
        QCOMPARE(editor.model()->data(editor.model()->index(2), NoteBlockModel::MediaTranscriptRole).toString(),
                 QStringLiteral("Recognized text"));
    }

    void mediaTitleChangesParticipateInUndo()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setMarkdown(true);
        const QString source = QStringLiteral("anykeep-media:/00000000-0000-0000-0000-000000000001/audio.m4a");
        editor.model()->insertMedia(1, source, QStringLiteral("audio.m4a"), QStringLiteral("audio/*"), 2500);
        editor.resetHistory();

        QVERIFY(editor.model()->setMediaTitle(1, QStringLiteral("  Planning notes  ")));
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::AltRole).toString(),
                 QStringLiteral("  Planning notes  "));
        QVERIFY(editor.canUndo());
        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::AltRole).toString(),
                 QStringLiteral("audio.m4a"));
        QVERIFY(editor.redo());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::AltRole).toString(),
                 QStringLiteral("  Planning notes  "));
    }

    void copiesFullyCachedRemoteImageAsClipboardImage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        auto      *store          = LocalMediaStore::instance();
        const auto oldRoot        = NoteEditorClipboardTestAccess::rootPath(*store);
        const auto oldKey         = NoteEditorClipboardTestAccess::masterKey(*store);
        const auto restoreProfile = qScopeGuard(
            [store, oldRoot, oldKey] { NoteEditorClipboardTestAccess::setProfile(*store, oldRoot, oldKey); });
        NoteEditorClipboardTestAccess::setProfile(*store, QDir(directory.path()).filePath(QStringLiteral("media")),
                                                  SecureEnvelope::generateMasterKey());

        QImage image(48, 32, QImage::Format_RGB32);
        image.fill(Qt::green);
        QByteArray bytes;
        QBuffer    buffer(&bytes);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&buffer, "PNG"));
        buffer.close();

        MediaReference reference;
        reference.id           = QUuid::createUuid();
        reference.originalName = QStringLiteral("remote.png");
        reference.portableName = QStringLiteral("remote.png");
        reference.mediaType    = QStringLiteral("image/png");
        reference.size         = bytes.size();
        reference.checksum     = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        reference.remoteData.insert(QStringLiteral("test.cache"), true);

        QObject owner;
        LocalMediaStore::registerCachedMediaFactory(
            QStringLiteral("test.cache"), &owner, [id = reference.id, bytes](const MediaReference &candidate) -> std::unique_ptr<MediaSource> {
                if (candidate.id != id)
                    return {};
                return std::make_unique<MemoryMediaSource>(bytes);
            });

        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(plainNote(), drafts);
        editor.setMarkdown(true);
        editor.setMedia({ reference });
        editor.model()->insertMedia(1, reference.uri(), reference.originalName, reference.mediaType);
        editor.resetHistory();

        auto      *clipboard      = QGuiApplication::clipboard();
        const auto clearClipboard = qScopeGuard([clipboard] { clipboard->clear(); });
        clipboard->clear();
        QVERIFY(editor.copyBlockToClipboard(1));
        QTRY_VERIFY(clipboard->mimeData() && clipboard->mimeData()->hasImage());
        const QImage copied = qvariant_cast<QImage>(clipboard->mimeData()->imageData());
        QCOMPARE(copied.size(), image.size());
        QCOMPARE(copied.pixelColor(0, 0), QColor(Qt::green));
    }

    void copiesKeepInPlaceImageAsClipboardImage()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString imagePath = QDir(directory.path()).filePath(QStringLiteral("photo.png"));
        QImage        image(120, 60, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(imagePath));

        auto      *store          = LocalMediaStore::instance();
        const auto oldRoot        = NoteEditorClipboardTestAccess::rootPath(*store);
        const auto oldKey         = NoteEditorClipboardTestAccess::masterKey(*store);
        const auto restoreProfile = qScopeGuard(
            [store, oldRoot, oldKey] { NoteEditorClipboardTestAccess::setProfile(*store, oldRoot, oldKey); });
        NoteEditorClipboardTestAccess::setProfile(*store, QDir(directory.path()).filePath(QStringLiteral("media")),
                                                  SecureEnvelope::generateMasterKey());

        const auto referenced = store->referenceFile(imagePath);
        QVERIFY2(referenced, qPrintable(referenced.error));
        QVERIFY(referenced.value.blobId.isEmpty());
        QCOMPARE(referenced.value.mediaType, QStringLiteral("image/png"));

        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor   editor(plainNote(), drafts);
        editor.setMarkdown(true);
        editor.setMedia({ referenced.value });
        editor.model()->insertMedia(1, referenced.value.uri(), referenced.value.originalName,
                                    referenced.value.mediaType);
        editor.resetHistory();

        auto      *clipboard      = QGuiApplication::clipboard();
        const auto clearClipboard = qScopeGuard([clipboard] { clipboard->clear(); });
        clipboard->clear();
        QVERIFY(editor.copyBlockToClipboard(1));
        const QMimeData *mimeData = clipboard->mimeData();
        QVERIFY(mimeData);
        QVERIFY(mimeData->hasImage());
        const QImage copied = qvariant_cast<QImage>(mimeData->imageData());
        QCOMPARE(copied.size(), image.size());
        QCOMPARE(copied.pixelColor(0, 0), QColor(Qt::blue));
        QVERIFY(mimeData->hasFormat(QString::fromLatin1(NoteTransferController::FragmentMimeType)));
    }

    void copiesSingleAudioBlockAsStructuredClipboardData()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setMarkdown(true);
        const QString source = QStringLiteral("anykeep-media:/00000000-0000-0000-0000-000000000001/audio.m4a");
        editor.model()->insertMedia(1, source, QStringLiteral("Planning notes"), QStringLiteral("audio/*"), 2500);

        QVERIFY(editor.copyBlockToClipboard(1));
        const QMimeData *mimeData = QGuiApplication::clipboard()->mimeData();
        QVERIFY(mimeData);
        QVERIFY(mimeData->hasFormat(QString::fromLatin1(NoteTransferController::FragmentMimeType)));

        NoteTransferController controller;
        const auto             imported = controller.importMimeData(mimeData);
        QVERIFY2(imported, qPrintable(imported.error));
        QCOMPARE(imported.fragment.blocks.size(), 1);
        QCOMPARE(imported.fragment.blocks.constFirst().type, NoteFragmentBlockType::Media);
        QCOMPARE(imported.fragment.blocks.constFirst().media.sourceUri, source);
        QCOMPARE(imported.fragment.blocks.constFirst().media.title, QStringLiteral("Planning notes"));
        QCOMPARE(imported.fragment.blocks.constFirst().media.durationMs, qint64(2500));
    }

    void imagePresentationChangesParticipateInUndo()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        DraftManager drafts(std::move(store));
        NoteEditor   editor(plainNote(), drafts);

        editor.setMarkdown(true);
        editor.model()->insertMedia(1, QStringLiteral("media://image"), QStringLiteral("Image"),
                                    QStringLiteral("image/*"));
        editor.resetHistory();

        editor.beginHistoryTransaction(QStringLiteral("image-presentation"), {});
        editor.model()->setMediaDisplayWidth(1, 280);
        editor.model()->setMediaAlignment(1, QStringLiteral("right"));
        editor.endHistoryTransaction({});
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaDisplayWidthRole).toInt(), 280);
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaAlignmentRole).toString(),
                 QStringLiteral("right"));

        QVERIFY(editor.undo());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaDisplayWidthRole).toInt(), 0);
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaAlignmentRole).toString(),
                 QStringLiteral("center"));
        QVERIFY(editor.redo());
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaDisplayWidthRole).toInt(), 280);
        QCOMPARE(editor.model()->data(editor.model()->index(1), NoteBlockModel::MediaAlignmentRole).toString(),
                 QStringLiteral("right"));
    }

    void emptyUnpublishedNoteIsDiscardedOnFinalClose()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        Note         note(new NoteData(nullptr));
        note.setTitle(QString());
        note.setText(QString(), Note::PlainText);
        NoteEditor editor(note, drafts);

        // Simulate an Editing checkpoint that can already exist because of
        // manager/window lifecycle metadata without inventing document text.
        DraftRecord record;
        record.id    = editor.draftId();
        record.state = DraftRecord::Editing;
        record.title.clear();
        record.body.clear();
        record.format = Note::PlainText;
        QVERIFY(!data->write(record));

        QVERIFY(editor.close());
        QVERIFY(!data->drafts.contains(editor.draftId()));
    }

    void sharedEditorsPublishOnlyAfterLastClose()
    {
        auto         store = std::make_unique<MemoryDraftStore>();
        auto        *data  = store.get();
        DraftManager drafts(std::move(store));
        const auto   note = plainNote();
        NoteEditor   first(note, drafts);
        NoteEditor   second(note, drafts, first.draftId());

        first.setText(QStringLiteral("Shared\nRevision"));
        QVERIFY(first.save());
        QVERIFY(second.reloadNewerDraft());
        QCOMPARE(second.text(), QStringLiteral("Shared\nRevision"));

        QVERIFY(first.close());
        QCOMPARE(data->drafts.value(first.draftId()).state, DraftRecord::Editing);
        QVERIFY(second.close());
        QCOMPARE(data->drafts.value(first.draftId()).state, DraftRecord::NeedsRouting);
    }
};

QTEST_MAIN(NoteEditorTest)

#include "noteeditor_test.moc"
