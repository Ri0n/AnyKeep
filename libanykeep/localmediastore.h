#ifndef LOCALMEDIASTORE_H
#define LOCALMEDIASTORE_H

#include "mediareference.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QHash>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QVariantList>
#include <chrono>
#include <functional>
#include <memory>
#include <limits>

class QObject;
class QIODevice;

namespace AnyKeep {

class MediaPartialChunkCache;
class MediaSource;
class LocalMediaReachability;

using MarkRemoteMedia = std::function<bool(const MediaReference &, LocalMediaReachability &)>;

class ANYKEEP_EXPORT LocalMediaReachability {
public:
    // False indicates an invalid identity in an otherwise readable manifest.
    bool add(const MediaReference &reference);
    void addAttachmentUris(const QString &body);
    void addPartial(const QString &provider, const QString &immutableSourceId, bool opaque,
                    const MediaReference *reference = nullptr);
    bool inspecting() const { return inspecting_; }
    void setOwner(const QString &owner, const QString &note = {}, const QString &title = {},
                  const QString &storageId = {}, const QString &actionNoteId = {});

private:
    friend class LocalMediaStore;
    void recordOwner(const QString &kind, const QString &id, const QString &name = {}, const QUuid &attachment = {},
                     const MediaReference *reference = nullptr);
    QVariantList                   ownershipRows() const;
    bool                           inspecting_ { false };
    QString                        owner_;
    QString                        note_;
    QString                        title_;
    QString                        storageId_;
    QString                        actionNoteId_;
    QMap<QString, QVariantMap>     owners_;
    QHash<QString, MediaReference> ownerMedia_;
    QMultiHash<QUuid, QString>     mediaTokens_;
    QSet<QByteArray>               blobs_;
    QSet<QUuid>                    attachments_;
    QSet<QByteArray>               partials_;
    MarkRemoteMedia                markRemote_;
    bool                           keepPartial_ { false };
};

// A removal request only accepts fingerprints produced by a previous inventory.
// No filesystem paths or deletion permissions come from the UI.
struct MediaInventoryRequest {
    bool verifyAll = false;
    QHash<QString, QByteArray> selected;
};

struct ANYKEEP_EXPORT LocalMediaCollectionResult {
    qint64                         reclaimedBytes { 0 };
    QString                        error;
    bool                           interrupted { false };
    qint64                         nextEligibleMs { -1 };
    QHash<QString, MediaReference> ownerMedia {};
    QVariantList files {};
    QHash<QString, QByteArray> candidates {};
    int removed = 0;
};

struct ANYKEEP_EXPORT LocalMediaResult {
    MediaReference value;
    QString        error;
    explicit       operator bool() const { return error.isEmpty(); }
};

struct ANYKEEP_EXPORT LocalMediaDataResult {
    QByteArray value;
    QString    error;
    explicit   operator bool() const { return error.isEmpty(); }
};

struct ANYKEEP_EXPORT LocalMediaRangeResult {
    QByteArray value;
    qint64     totalSize { -1 };
    QString    error;
    explicit   operator bool() const { return error.isEmpty(); }
};

struct ANYKEEP_EXPORT LocalMediaExternalSource {
    QString           fileName;
    qint64            size { 0 };
    qint64            modifiedMsecsSinceEpoch { 0 };
    QByteArray        blobId;
    QByteArray        checksum;
    quint32           chunkSize { 0 };
    QList<QByteArray> chunkHashes;

    bool hasFingerprint() const
    {
        return blobId.size() == 32 && checksum.size() == 32 && chunkSize > 0
            && chunkHashes.size() == (size == 0 ? 0 : (size + qint64(chunkSize) - 1) / qint64(chunkSize));
    }
};

struct ANYKEEP_EXPORT LocalMediaExternalSourceResult {
    LocalMediaExternalSource value;
    QString                  error;
    explicit                 operator bool() const { return error.isEmpty(); }
};

class ANYKEEP_EXPORT LocalMediaStore {
    Q_DECLARE_TR_FUNCTIONS(LocalMediaStore)
public:
    explicit LocalMediaStore(const QString &rootPath = {}, const QByteArray &masterKey = {});
    static LocalMediaStore *instance();

    // Hold the profile lock for the application lifetime, before opening any
    // storage or starting workers. Injected test/portable stores don't use it.
    static bool lockProfile();

    // Protect in-process snapshots and I/O across queued callbacks. Repeated
    // copies share one lease. Refresh the lease when the identities change.
    static void retain(MediaReference &reference);
    // A distinct consumer gets its own lease, without relabelling other copies.
    static void retain(MediaReference &reference, const QString &purpose, const QString &publicationId = {});
    // A manifest transaction can move a root between two files. A scan begun
    // before the transaction must not sweep based on a mixed snapshot.
    static std::shared_ptr<const LocalMediaUse> beginManifestChange();

    using MarkManifests                      = std::function<QString(LocalMediaReachability &)>;
    static constexpr auto GarbageGracePeriod = std::chrono::hours(24);
    // Run on a worker after key initialization. The callback must read only
    // existing local ownership data and report incomplete reads as errors.
    LocalMediaCollectionResult collectGarbage(const MarkManifests                 &markManifests,
                                              std::chrono::seconds                 grace      = GarbageGracePeriod,
                                              MarkRemoteMedia                      markRemote = {},
                                              std::function<void(const QString &)> activity   = {},
                                              std::function<void(QVariantList)>    inspect    = {},
                                              const MediaInventoryRequest         *inventory = nullptr) const;

    // Resolve the keychain-backed encryption key on the application thread.
    // Image providers may call data() from a worker thread, so the first
    // keychain access must never be deferred to requestImage().
    bool initialize(QString *error = nullptr) const;
    // Do not spin a nested event loop while a file-transfer callback is active.
    // The callback runs on context's event loop, or is canceled with context.
    void initializeAsync(QObject *context, std::function<void(QString)> callback) const;

    static constexpr qint64 ManagedChunkSize  = 1024 * 1024;
    static constexpr qint64 ExternalChunkSize = 1024 * 1024;

    // Open a fresh readable device for each pass. The first pass computes the
    // content identity, the second writes authenticated chunks (unless deduplicated).
    // Both passes are bounded to one chunk and may use a sequential device.
    // Progress gets a byte delta; return false to cancel before committing the blob.
    using InputFactory = std::function<std::unique_ptr<QIODevice>()>;
    using ImportProgress = std::function<bool(qint64)>;
    LocalMediaResult importSource(const InputFactory &open, const QString &originalName, const QString &mediaType,
                                  qint64 expectedSize = -1, const QUuid &attachmentId = {},
                                  const ImportProgress &progress = {});
    LocalMediaResult importFile(const QString &fileName, const QUuid &attachmentId = {},
                                const ImportProgress &progress = {});
    // Keep the original file in place. Linking is metadata-only: content
    // fingerprinting is deferred until publication/integrity requires it.
    LocalMediaResult referenceFile(const QString &fileName, const QUuid &attachmentId = {});
    // Return a reference with blobId/checksum populated, reusing the encrypted
    // cached fingerprint when the cheap source revision still matches.
    LocalMediaResult fingerprintExternalFile(const MediaReference &reference);
    LocalMediaResult importData(const QByteArray &data, const QString &originalName, const QString &mediaType,
                                const QUuid &attachmentId = {});
    // Move content out of encrypted storage into a plain file. The store then
    // locates the content at fileName for every reference to it; notes do not
    // change. The file is written and verified before the encrypted copy is
    // removed, which keeps precedence until then.
    LocalMediaResult moveToFile(const MediaReference &reference, const QString &fileName);
    // Promote a verified external source into encrypted storage. The original
    // plain file stays in place; ownership then resolves to the managed copy.
    LocalMediaResult copyIntoStore(const MediaReference &reference);
    LocalMediaResult managedReference(const MediaReference &reference) const;

    // Return the complete decrypted object only when it is already fully
    // available locally: a managed blob, an external file, or a complete
    // downloaded remote cache. Partial remote caches return an error; this
    // method never starts network I/O.
    LocalMediaDataResult  data(const QByteArray &blobId, qint64 maxBytes = std::numeric_limits<qint64>::max()) const;
    LocalMediaDataResult  data(const MediaReference &reference,
                                qint64 maxBytes = std::numeric_limits<qint64>::max()) const;
    LocalMediaRangeResult readManagedRange(const QByteArray &blobId, qint64 offset, qint64 maxSize) const;
    LocalMediaRangeResult readManagedRange(const MediaReference &reference, qint64 offset, qint64 maxSize) const;
    LocalMediaExternalSourceResult externalSource(const MediaReference &reference) const;
    bool                           contains(const QByteArray &blobId) const;
    bool                           contains(const MediaReference &reference) const;
    bool                           containsManagedBlob(const QByteArray &blobId) const;
    // UI membership checks must not initialize the keychain. Attachment aliases
    // can be resolved once initialize() has supplied the cached media key.
    bool containsManagedMedia(const MediaReference &reference) const;
    bool isChunkedManagedBlob(const QByteArray &blobId) const;

    // Whether a file kept in place is registered for the reference on this
    // device. Only checks that its encrypted locator exists, so it needs no
    // media key; externalSource() reads it.
    bool hasExternalSource(const MediaReference &reference) const;

    // Cache *incomplete* media without making it appear as a complete managed
    // blob. Resolve the same profile master key as AKMC, on the calling
    // application thread, before the returned cache is used by a worker.
    std::shared_ptr<MediaPartialChunkCache> partialMediaCache(const QString &provider, const QString &immutableSourceId,
                                                              qint64 plainSize, QString *error = nullptr) const;

    // XMPP records already contain authenticated remote ciphertext. Store
    // their verified wire representation in the same profile-wide partial
    // cache namespace, without encrypting it again or depending on plugin
    // paths. Obsolete nightly media-ranges/ entries are not imported.
    std::shared_ptr<MediaPartialChunkCache> opaqueMediaCache(const QString &provider, const QString &immutableSourceId,
                                                             QString *error = nullptr) const;

    // Providers register complete, already-authenticated cache readers for
    // data(reference). Factories may run on the caller's thread (including
    // workers), must be thread-safe, must not perform network I/O, and return
    // null when the cache is incomplete or the reference is not theirs.
    using CachedMediaFactory = std::function<std::unique_ptr<MediaSource>(const MediaReference &)>;
    static void registerCachedMediaFactory(const QString &provider, QObject *owner, CachedMediaFactory factory);
    static std::unique_ptr<MediaSource> cachedMediaSource(const MediaReference &reference);

private:
    friend class IrisProgressiveMediaLiveTest;
    friend class NoteEditorClipboardTestAccess;
    QString                        rootPath() const;
    QByteArray                     masterKey(QString *error) const;
    QString                        blobPath(const QByteArray &blobId) const;
    QString                        externalSourcePath(const QUuid &attachmentId) const;
    QString                        contentSourcePath(const QByteArray &blobId) const;
    LocalMediaRangeResult          readManagedRangeImpl(const QByteArray &blobId, qint64 offset, qint64 maxSize) const;
    LocalMediaExternalSourceResult loadExternalSource(const MediaReference &reference) const;
    QString writeExternalSource(const QUuid &attachmentId, const LocalMediaExternalSource &source) const;
    QString writeContentSource(const QByteArray &blobId, const LocalMediaExternalSource &source) const;

    QString            rootPath_;
    mutable QMutex     masterKeyMutex_;
    mutable QByteArray masterKey_;
};

} // namespace AnyKeep

#endif // LOCALMEDIASTORE_H
