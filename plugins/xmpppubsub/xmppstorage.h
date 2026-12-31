#ifndef XMPPSTORAGE_H
#define XMPPSTORAGE_H

#include "activitylog.h"
#include "notestorage.h"
#include "xmppdto.h"

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QTimer>

#include <memory>

namespace AnyKeep {

class XmppBackend;
class XmppDialogPresenter;
class FolderCatalogManager;
class XmppKeyResolutionController;
class XmppSettingsController;
class RemoteCacheStore;

/**
 * @brief AnyKeep storage adapter backed by encrypted XMPP Personal Eventing Protocol nodes.
 *
 * XmppStorage translates between AnyKeep's Note/NoteStorage API and the
 * backend-neutral XmppBackend contract. It owns the backend when no backend is
 * injected, maintains a local index cache, classifies failures, and schedules
 * reconnects for transient failures. Durable write/delete retry remains the
 * responsibility of AnyKeep's draft machinery.
 *
 * All methods and callbacks run in this object's thread. Asynchronous callbacks
 * capture configEpoch_ and discard their result after an account/configuration
 * change, preventing an old operation from mutating the new account's cache.
 */
class XmppStorage final : public NoteStorage {
    Q_OBJECT
    Q_DISABLE_COPY(XmppStorage)

public:
    explicit XmppStorage(QObject *parent = nullptr, XmppBackend *backend = nullptr,
                         FolderCatalogManager *folderCatalogManager = nullptr, StorageInstance instance = {});
    ~XmppStorage() override;
    void shutdown() override;
    void applyBackgroundSuspension(bool suspended);

    bool              init() override;
    StorageInitJob   *initAsync(QObject *owner = nullptr) override;
    const QString     systemName() const override;
    const QString     name() const override;
    QIcon             storageIcon() const override;
    QIcon             noteIcon() const override;
    bool              isAccessible() const override;
    ConnectivityState connectivityState() const override;
    bool              canAcceptWrites() const override;
    bool              supportsDraftSnapshotSave() const override { return true; }
    bool              supportsMedia() const override;
    bool              supportsFavorite() const override { return true; }

    QList<Note::Format> availableFormats() const override;
    qint64              requestedModificationTimeResolutionMs() const override { return 1; }
    QList<Note>         noteList(int limit = 0) override;
    NoteListJob        *refreshNotesAsync(int limit = 0, QObject *owner = nullptr) override;
    Note                note(const QString &id) override;
    NoteLoadJob        *loadNoteAsync(const QString &id, QObject *owner = nullptr) override;
    Note                createNote() override;
    bool                loadNote(Note &note) override;
    void                observeNote(const Note &note, QObject *subscriber) override;
    bool                saveNote(const Note &note) override;
    NoteSaveJob        *saveNoteAsync(const Note &note, QObject *owner = nullptr) override;
    void                removeNote(const QString &noteId) override;
    NoteRemoveJob      *removeNoteAsync(const QString &noteId, QObject *owner = nullptr) override;

    bool                 supportsNativeFolders() const override { return true; }
    NoteFolderChangeJob *changeNoteFolderAsync(const Note &note, QObject *owner = nullptr) override;

    bool                isConfigurable() const override { return true; }
    InstanceSetup       createInstanceSetup(QObject *parent) override;
    QUrl                settingsComponent() const override;
    SettingsController *createSettingsController(QObject *parent = nullptr) override;
    QString             tooltip() override;

    static QString storageId;

private:
    StorageInstance instance_;

signals:
    void encryptionKeyChanged(const QByteArray &keyId, const QString &message);
    void syncProgressChanged(const QString &summary, const QStringList &events, bool busy);

private slots:
    void onRemoteNotePublished(const AnyKeep::XmppRemoteNote &remote);
    void onRemoteNoteRetracted(const QString &id);
    void onRemoteNodeInvalidated();
    void onConnectionChanged(bool connected);
    void onApplicationResumed();

private:
    void applyNoteReorderChanges(QList<NoteReorderChange> changes, NoteReorderJob *job) override;
    class ReorderOperation;

    struct RefreshWaiter {
        QPointer<NoteListJob> job;
        int                   limit { 0 };
    };

    struct RefreshAttempt {
        quint64              epoch { 0 };
        QList<RefreshWaiter> waiters;
    };

    friend class XmppSettingsController;
    friend class IrisProsodyTest;
    XmppConfig           readConfig() const;
    bool                 connectionConfigIsValid(const XmppConfig &config, QString *error) const;
    bool                 configIsValid(const XmppConfig &config, QString *error) const;
    Note                 fromRemote(const XmppRemoteNote &remote);
    Note                 mergeRemoteIndex(const XmppRemoteNote &remote, const Note &cached);
    void                 refreshObservedNotes();
    void                 refreshBodyInBackground(const QString &id);
    void                 checkMediaPublications(const Note &note);
    void                 applyRemote(Note &note, const XmppRemoteNote &remote);
    bool                 toRemote(const Note &note, XmppRemoteNote *remote, QString *error) const;
    bool                 folderPathForFolder(const QUuid &folderId, QStringList *path, QString *error) const;
    bool                 resolveNoteFolder(const Note &note, QStringList &path, QUuid &systemId, QString *error) const;
    void                 reconcileRemoteFolders(const QList<XmppRemoteNote> &notes);
    void                 reconcileCachedFolders();
    void                 scheduleFolderPathSynchronization();
    void                 enqueueFolderPathUpdates();
    void                 publishNextFolderPathUpdate();
    void                 reportError(const QString &error, bool invalidate = false);
    void                 enterErrorState(const QString &error, bool invalidate = false);
    void                 clearErrorState();
    void                 handleTransientFailure(const QString &error, bool invalidate = true);
    void                 scheduleRetry();
    void                 retryInitialization();
    void                 resetRetryBackoff();
    void                 applyConfig(const XmppConfig &config);
    bool                 installReceivedStorageKey(const QString &jid, const QByteArray &key, bool freshStart = false);
    void                 resolveStorageKeys(const QString &jid, XmppSettingsController *settings = nullptr);
    void                 abortKeyResolution();
    XmppProgressCallback recoveryProgressCallback();
    bool                 openPersistentCache(const XmppConfig &config);
    void                 persistCache();
    void                 startBodyPrefetch(const QStringList &ids);
    void                 prefetchNextBody();
    void                 cancelRefreshAttempt();
    void                 addRefreshWaiter(const std::shared_ptr<RefreshAttempt> &attempt, NoteListJob *job, int limit);
    void                 cancelInitJobs();
    void                 stopTransport();
    bool                 transportStopped() const { return shuttingDown_ || backgroundSuspended_; }
    void                 recordSyncStep(const QString &summary, bool busy);

    /// Stable configuration snapshot used by operations until applyConfig().
    XmppConfig config_;
    /// Protocol implementation; parented to this storage when constructed internally.
    XmppBackend *backend_ { nullptr };
    /// Shared global tree used to translate provider folder paths and UUIDs.
    FolderCatalogManager *folderCatalogManager_ { nullptr };
    /// Most recently loaded remote note index, keyed by note ID.
    QHash<QString, Note>              cache_;
    QHash<QObject *, Note>            observedNotes_;
    QHash<QString, quint64>           backgroundBodyRequests_;
    quint64                           nextBackgroundBodyRequest_ { 0 };
    std::unique_ptr<RemoteCacheStore> persistentCache_;
    QString                           persistentCacheInstanceId_;
    bool                              cacheAvailable_ { false };
    QStringList                       bodyPrefetchQueue_;
    bool                              bodyPrefetchRunning_ { false };
    /// Coalesces folder-tree renames/reparents into metadata-only index updates.
    QStringList   folderPathUpdateQueue_;
    QSet<QString> folderPathUpdateQueued_;
    QSet<QString> folderPathUpdateInFlight_;
    bool          folderPathUpdateScheduled_ { false };
    bool          folderPathUpdateRunning_ { false };
    /// One network index refresh shared by simultaneous model/UI callers.
    std::shared_ptr<RefreshAttempt> refreshAttempt_;
    QString                         syncSummary_;
    ActivityLog                     syncEvents_ { 40 };
    bool                            syncBusy_ { false };
    /// Whether cache_ is a complete representation of the current remote index.
    bool cacheValid_ { false };
    /// Storage/note icon resolved while the storage is constructed on the GUI thread.
    QIcon icon_;
    /// Whether normal storage operations may currently be attempted.
    bool accessible_ { false };
    /// Network state is separate from offline cache readability.
    bool transportOnline_ { false };
    /// Wall clock is needed because steady clocks may pause during Android sleep.
    qint64 backgroundSinceMs_ { 0 };
    /// Active asynchronous connection/probe jobs, including the first login.
    /// Kept separate from retryInProgress_ to avoid changing retry ownership.
    QSet<StorageInitJob *> activeInitJobs_;
    /// Set for a terminal error that automatic reconnects cannot repair.
    bool    errorState_ { false };
    QString errorStateMessage_;
    /// Suppresses repeated user notifications containing the same error text.
    QString lastReportedError_;
    /// Presents plugin-internal QML workflows in the active Qt Quick window.
    XmppDialogPresenter *dialogPresenter_ { nullptr };
    /// Active asynchronous key-recovery controller, if any.
    QPointer<XmppKeyResolutionController> keyResolutionController_;
    /// Prevents multiple key-recovery workflows from running concurrently.
    bool keyResolutionInProgress_ { false };
    /// Single-shot timer implementing storage-level reconnect backoff.
    QTimer *retryTimer_ { nullptr };
    /// Current exponential retry delay; reset after successful initialization.
    int retryDelaySeconds_ { 30 };
    /// Guards against overlapping retryInitialization() attempts.
    bool retryInProgress_ { false };
    /// Makes shutdown idempotent and prevents new callbacks from scheduling work.
    bool shuttingDown_ { false };
    bool backgroundSuspended_ { false };
    /**
     * @brief Generation of the active storage configuration.
     *
     * Incremented by applyConfig() and shutdown(). Every asynchronous storage
     * operation captures the current value and compares it before applying its
     * result. A mismatch means that the callback belongs to an obsolete account
     * or backend lifetime and must be ignored/cancelled.
     */
    quint64 configEpoch_ { 0 };
};

} // namespace AnyKeep

#endif // XMPPSTORAGE_H
