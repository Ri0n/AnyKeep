#ifndef NEXTCLOUDSTORAGE_H
#define NEXTCLOUDSTORAGE_H

#include "nextclouddto.h"
#include "mediarangeservice.h"
#include "notestorage.h"

#include <QHash>
#include <QSet>
#include <QThread>
#include <functional>
#include <memory>

namespace AnyKeep {

class NextcloudWorker;
class FolderCatalogManager;
class LocalMediaStore;
class LocalMediaReachability;
class MediaPartialChunkCache;
class MediaSource;

class NextcloudStorage final : public NoteStorage {
    Q_OBJECT
    Q_DISABLE_COPY(NextcloudStorage)

public:
    explicit NextcloudStorage(QObject *parent = nullptr, FolderCatalogManager *folderCatalogManager = nullptr,
                              LocalMediaStore *mediaStore = nullptr, StorageInstance instance = {});
    ~NextcloudStorage() override;
    void shutdown() override;
    static bool markPartialMedia(const MediaReference &reference, LocalMediaReachability &marked);
    static std::unique_ptr<MediaSource> cachedMediaSource(const MediaReference &reference);

    bool            init() override;
    StorageInitJob *initAsync(QObject *owner = nullptr) override;
    const QString   systemName() const override;
    const QString   name() const override;
    QIcon           storageIcon() const override;
    QIcon           noteIcon() const override;
    bool            isAccessible() const override;
    ConnectivityState connectivityState() const override
    {
        return accessible_ && !backgroundSuspended_ ? ConnectivityState::Online : ConnectivityState::Offline;
    }

    QList<Note::Format> availableFormats() const override;
    qint64              requestedModificationTimeResolutionMs() const override { return 1000; }
    QList<Note>         noteList(int limit = 0) override;
    NoteListJob        *refreshNotesAsync(int limit = 0, QObject *owner = nullptr) override;
    Note                note(const QString &id) override;
    NoteLoadJob        *loadNoteAsync(const QString &id, QObject *owner = nullptr) override;
    Note                createNote() override;
    bool                loadNote(Note &note) override;
    bool                saveNote(const Note &note) override;
    NoteSaveJob        *saveNoteAsync(const Note &note, QObject *owner = nullptr) override;
    void                removeNote(const QString &noteId) override;
    NoteRemoveJob      *removeNoteAsync(const QString &noteId, QObject *owner = nullptr) override;

    bool                 supportsNativeFolders() const override { return true; }
    bool                 supportsFavorite() const override { return true; }
    NoteFolderChangeJob *changeNoteFolderAsync(const Note &note, QObject *owner = nullptr) override;

    bool                isConfigurable() const override { return true; }
    InstanceSetup       createInstanceSetup(QObject *parent) override;
    QUrl                settingsComponent() const override;
    SettingsController *createSettingsController(QObject *parent = nullptr) override;
    QString             tooltip() override;

    static QString storageId;

private:
    StorageInstance instance_;
    friend class NextcloudSettingsController;
    void applyBackgroundSuspension(bool suspended);
    NextcloudConfig readConfig() const;
    std::shared_ptr<MediaPartialChunkCache> partialCacheFor(
        const MediaReference &reference, const NextcloudConfig &config, QString *error);
    bool            configIsValid(const NextcloudConfig &config, QString *error) const;
    void            startMediaReadChunk(quint64 requestId, const MediaReference &reference,
                                        NextcloudConfig config, std::shared_ptr<MediaPartialChunkCache> cache,
                                        QString category, QString remotePath, QString pinnedEtag,
                                        qint64 cursor, qint64 end, QByteArray output, int priority);
    void            cancelMediaRead(quint64 requestId);
    void            completeMediaRead(quint64 requestId, const MediaReference &reference,
                                      QByteArray bytes, QString failure);
    Note            fromRemote(const NextcloudRemoteNote &remote);
    void            applyRemote(Note &note, const NextcloudRemoteNote &remote);
    bool            toRemote(const Note &note, NextcloudRemoteNote *remote, QString *error,
                             bool mediaPrepared = false) const;
    bool            categoryForNote(const Note &note, QString *category, QString *error) const;
    bool            categoryForFolder(const QUuid &folderId, QString *category, QString *error) const;
    void            reconcileRemoteFolders(const QList<NextcloudRemoteNote> &notes);
    void            reportError(const QString &error, bool invalidate = false);
    void            applyConfig(const NextcloudConfig &config);

    NextcloudConfig       config_;
    QThread               workerThread_;
    NextcloudWorker      *worker_ { nullptr };
    FolderCatalogManager *folderCatalogManager_ { nullptr };
    LocalMediaStore     *mediaStore_ { nullptr };
    // Created on the application thread, then operated on only by the worker.
    QHash<QString, std::shared_ptr<MediaPartialChunkCache>> partialCaches_;
    // Resolver URLs can outlive shutdown(). Complete every outstanding HTTP
    // request once, on the storage thread, before stopping the worker.
    QHash<quint64, MediaRangeService::Completion> pendingMediaReads_;
    QHash<quint64, quint64> mediaChunkTickets_;
    quint64              nextMediaReadId_ { 0 };
    bool                 shuttingDown_ { false };
    bool                 backgroundSuspended_ { false };
    quint64              backgroundGeneration_ { 0 };
    QHash<QString, Note>  cache_;
    // Successful writes may briefly be absent from an eventually consistent
    // list response. Keep them until the server snapshot acknowledges them.
    QHash<QString, Note> locallySaved_;
    QSet<QString>        locallyRemoved_;
    bool                 cacheValid_ { false };
    bool                 accessible_ { false };
};

} // namespace AnyKeep

#endif // NEXTCLOUDSTORAGE_H
