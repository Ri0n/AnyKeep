#include "filedraftstore.h"
#include "fileremotecachestore.h"
#include "foldercatalog.h"
#include "localmediaimageprovider.h"
#include "localmediastore.h"
#include "medialistmodel.h"
#include "mediapartialchunkcache.h"
#include "mediarangeservice.h"
#include "mediasource.h"
#include "mediastream.h"
#include "notedata.h"
#include "secureenvelope.h"
#include "utils.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QMessageAuthenticationCode>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <array>
#include <cstring>
#include <thread>

using namespace AnyKeep;

namespace {
QString managedPath(const QString &root, const QByteArray &blobId)
{
    const auto hex = QString::fromLatin1(blobId.toHex());
    return QDir(root).filePath(hex.left(2) + QLatin1Char('/') + hex.mid(2, 2) + QLatin1Char('/') + hex
                               + QStringLiteral(".blob"));
}

bool ageFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadWrite)
        && file.setFileTime(QDateTime::currentDateTimeUtc().addDays(-2), QFileDevice::FileModificationTime);
}

QString noManifests(LocalMediaReachability &) { return {}; }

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
// Deliberately short, sequential reads, with no seek or reported size.
class GeneratedMediaInput final : public QIODevice {
public:
    GeneratedMediaInput(qint64 size, int seed, qint64 *largestRead) :
        remaining_(size), seed_(seed), largestRead_(largestRead)
    {
        open(QIODevice::ReadOnly | QIODevice::Unbuffered);
    }
    bool isSequential() const override { return true; }

protected:
    qint64 readData(char *data, qint64 maxSize) override
    {
        *largestRead_ = qMax(*largestRead_, maxSize);
        const qint64 count = qMin(qMin(maxSize, remaining_), qint64(8191));
        for (qint64 i = 0; i < count; ++i)
            data[i] = char((position_ + i + seed_) % 251);
        position_ += count;
        remaining_ -= count;
        return count;
    }
    qint64 writeData(const char *, qint64) override { return -1; }

private:
    qint64 remaining_;
    int seed_;
    qint64 *largestRead_;
    qint64 position_ { 0 };
};
} // namespace

class LocalMediaStoreTest : public QObject {
    Q_OBJECT

private slots:
    void downloadMissingMediaInBoundedRanges()
    {
        MediaReference ref;
        ref.id = QUuid::createUuid();
        ref.portableName = QStringLiteral("remote.bin");
        ref.size = 2 * 1024 * 1024 + 17;
        ref.remoteData.insert(QStringLiteral("provider"), QStringLiteral("test"));
        qint64 received = 0;
        QObject provider;
        MediaRangeService::registerResolver(&provider,
            [id = ref.id](const MediaReference &candidate) { return candidate.id == id; },
            [&](MediaReference, qint64 offset, qint64 length, MediaRangeService::Completion done) {
                QCOMPARE(offset, received);
                QVERIFY(length > 0 && length <= 1024 * 1024);
                received += length;
                done(QByteArray(length, 'x'), {});
            });
        MediaListModel model;
        const auto token = QStringLiteral("remote");
        model.replace({ { token, ref, false } });
        QSignalSpy finished(&model, &MediaListModel::downloadFinished);
        model.downloadMissing(token);
        QVERIFY(model.downloading());
        model.cancelDownload();
        QVERIFY(!model.downloading());
        model.downloadMissing(token);
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(finished.first().first().toString().isEmpty());
        QCOMPARE(received, ref.size);
        QVERIFY(!model.downloading());
    }

    void copiedMediaReportsIndependentConsumers()
    {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        LocalMediaStore store(profile.path(), SecureEnvelope::generateMasterKey());
        auto note = store.importData("held", QStringLiteral("file.bin"), {}).value;
        QVERIFY(note.isValid());
        LocalMediaStore::retain(note, QStringLiteral("note"));
        const auto sources = [&] {
            QSet<QString> result;
            store.collectGarbage(noManifests, LocalMediaStore::GarbageGracePeriod, {}, {}, [&](QVariantList rows) {
                for (const auto &value : rows) {
                    const auto row = value.toMap();
                    if (row.value("identity").toString() == QString::fromLatin1(note.blobId.toHex()))
                        result.insert(row.value("source").toString());
                }
            });
            return result;
        };
        const QSet<QString> noteOnly { QStringLiteral("live:note") };
        QCOMPARE(sources(), noteOnly);
        {
            auto viewer = note;
            LocalMediaStore::retain(viewer, QStringLiteral("viewer"));
            LocalMediaStore::retain(viewer);
            auto both = noteOnly;
            both.insert(QStringLiteral("live:viewer"));
            QCOMPARE(sources(), both);
        }
        QCOMPARE(sources(), noteOnly);
    }

    void inventoryRechecksSelectedFiles()
    {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto root = profile.filePath(QStringLiteral("media"));
        LocalMediaStore store(root, SecureEnvelope::generateMasterKey());
        const auto add = [&](const QByteArray &data) {
            return store.importData(data, QStringLiteral("file.bin"), {}).value.blobId;
        };
        const auto bad = add("broken");
        const auto good = add("good");
        const auto fresh = add("recent");
        const auto path = managedPath(root, bad);
        const auto id = QString::fromLatin1(bad.toHex());
        QVERIFY(ageFile(managedPath(root, good)));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.seek(file.size() - 1));
        const auto last = file.read(1);
        QCOMPARE(last.size(), 1);
        QVERIFY(file.seek(file.size() - 1));
        QCOMPARE(file.write(QByteArray(1, char(last.at(0) ^ 1))), 1);
        file.close();
        QVERIFY(ageFile(path));

        MediaInventoryRequest request;
        request.verifyAll = true;
        bool used = false;
        const auto scan = [&] {
            return store.collectGarbage([&](LocalMediaReachability &marked) {
                MediaReference ref;
                ref.id = QUuid::createUuid();
                ref.portableName = QStringLiteral("file.bin");
                ref.blobId = bad;
                return !used || marked.add(ref) ? QString() : QStringLiteral("mark failed");
            }, LocalMediaStore::GarbageGracePeriod, {}, {}, [](QVariantList) {}, &request);
        };
        const auto before = scan();
        QVERIFY2(before.error.isEmpty(), qPrintable(before.error));
        QCOMPARE(before.files.size(), 3);
        QCOMPARE(before.candidates.size(), 2);
        QVERIFY(before.candidates.contains(id));
        QCOMPARE(before.removed, 0);
        int problems = 0;
        for (const auto &value : before.files) {
            const auto card = value.toMap();
            if (card.value("problem").toBool()) {
                QCOMPARE(card.value("id").toString(), id);
                ++problems;
            }
        }
        QCOMPARE(problems, 1);
        request.selected.insert(id, QByteArrayLiteral("stale"));
        QCOMPARE(scan().removed, 0);
        request.selected[id] = before.candidates.value(id);
        used = true;
        QCOMPARE(scan().removed, 0);
        QVERIFY(QFileInfo::exists(path));
        used = false;
        QCOMPARE(scan().removed, 1);
        QVERIFY(!QFileInfo::exists(path));
        QVERIFY(store.containsManagedBlob(good));
        QVERIFY(store.containsManagedBlob(fresh));
    }

    void encryptedRoundTripAndDeduplication();
    void concurrentReadsUseTheCachedKey();
    void garbageCollectionKeepsDraftsAndOfflineRecycledNotes();
    void garbageCollectionSeparatesLocatorsBlobsAndPartialCaches();
    void garbageCollectionRejectsIncompleteOrChangedRoots();
    void mediaStreamReadsAndSeeks();
    void managedChunkedMediaStreamsVerifiedRanges();
    void sequentialImportIsBoundedAndAtomic();
    void legacyManagedEnvelopeRemainsReadable();
    void externalFileReferenceStreamsBeforeFingerprinting();
    void externalSourceIsDetectedWithoutTheKey();
    void movingToAFileRelocatesEveryReference();
    void externalFileFingerprintCachesContentIdentity();
    void externalFileFingerprintInvalidatesOnSourceRevision();
    void externalFileReferenceRejectsChangedChunks();
    void externalAviUsesExtensionMimeType();
    void imageProviderReadsManagedAndExternalImages();
    void completeRemoteCacheIsMaterializedThroughProviderFactory();
    void portableNames();
    void storageOwnershipRoundTripPreservesLazyReferences();
    void markdownDisplayTitle();
    void markdownHtmlImageDisplayTitle();
    void markdownAudioDisplayTitle();
};

void LocalMediaStoreTest::completeRemoteCacheIsMaterializedThroughProviderFactory()
{
    QTemporaryDir    directory;
    LocalMediaStore  store(directory.filePath(QStringLiteral("media")), SecureEnvelope::generateMasterKey());
    const QByteArray content = QByteArrayLiteral("synthetic cached remote image bytes");
    MediaReference   reference;
    reference.id           = QUuid::createUuid();
    reference.originalName = QStringLiteral("cached.png");
    reference.portableName = QStringLiteral("cached.png");
    reference.mediaType    = QStringLiteral("image/png");
    reference.size         = content.size();
    reference.checksum     = QCryptographicHash::hash(content, QCryptographicHash::Sha256);
    reference.remoteData.insert(QStringLiteral("test.cache"), true);

    QObject owner;
    int obsoleteCalls = 0;
    LocalMediaStore::registerCachedMediaFactory(QStringLiteral("test.cache"), &owner,
        [&obsoleteCalls](const MediaReference &) -> std::unique_ptr<MediaSource> {
            ++obsoleteCalls;
            return {};
        });
    LocalMediaStore::registerCachedMediaFactory(
        QStringLiteral("test.cache"), &owner, [id = reference.id, content](const MediaReference &candidate) -> std::unique_ptr<MediaSource> {
            if (candidate.id != id)
                return {};
            return std::make_unique<MemoryMediaSource>(content);
        });

    const auto loaded = store.data(reference);
    QVERIFY2(loaded, qPrintable(loaded.error));
    QCOMPARE(loaded.value, content);

    MediaReference missing = reference;
    missing.id             = QUuid::createUuid();
    const auto missingData = store.data(missing);
    QVERIFY(!missingData);
    QVERIFY(!missingData.error.isEmpty());
    QCOMPARE(obsoleteCalls, 0);
    QVERIFY(!store.data(reference, content.size() - 1));
}

void LocalMediaStoreTest::imageProviderReadsManagedAndExternalImages()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    LocalMediaStore         store(directory.filePath(QStringLiteral("media")), SecureEnvelope::generateMasterKey());
    LocalMediaImageProvider provider(&store);
    QImage                  image(64, 32, QImage::Format_RGB32);
    image.fill(Qt::blue);
    const QString fileName = directory.filePath(QStringLiteral("picture.png"));
    QVERIFY(image.save(fileName));

    const auto copied = store.importFile(fileName);
    const auto linked = store.referenceFile(fileName);
    QVERIFY2(copied, qPrintable(copied.error));
    QVERIFY2(linked, qPrintable(linked.error));
    QVERIFY(linked.value.blobId.isEmpty());
    const auto fingerprinted = store.fingerprintExternalFile(linked.value);
    QVERIFY2(fingerprinted, qPrintable(fingerprinted.error));

    const auto readImage = [&provider](const MediaReference &reference) {
        const QString url = LocalMediaImageProvider::imageUrl(reference);
        return provider.requestImage(url.mid(QStringLiteral("image://anykeep-media/").size()), nullptr, {});
    };
    for (const auto &reference : { copied.value, linked.value, fingerprinted.value }) {
        const auto loaded = readImage(reference);
        QVERIFY(!loaded.isNull());
        QCOMPARE(loaded.size(), image.size());
        QCOMPARE(loaded.pixelColor(0, 0), QColor(Qt::blue));
    }
    // Existing blob URLs (including poster sidecars) remain supported.
    QVERIFY(!provider.requestImage(QString::fromLatin1(copied.value.blobId.toHex()), nullptr, {}).isNull());

    // Exercise external lookup even when identical managed content exists.
    const QString movedName = directory.filePath(QStringLiteral("saved.png"));
    const auto    moved     = store.moveToFile(copied.value, movedName);
    QVERIFY2(moved, qPrintable(moved.error));
    for (const auto &reference : { copied.value, linked.value, fingerprinted.value })
        QVERIFY(!readImage(reference).isNull());

    QFile changed(fileName);
    QVERIFY(changed.open(QIODevice::Append));
    QVERIFY(changed.write("changed") > 0);
    changed.close();
    QVERIFY(readImage(linked.value).isNull());
    QVERIFY(readImage(fingerprinted.value).isNull());
}

void LocalMediaStoreTest::storageOwnershipRoundTripPreservesLazyReferences()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto      key = SecureEnvelope::generateMasterKey();
    LocalMediaStore store(directory.filePath(QStringLiteral("store")), key);
    const QString   originalPath = directory.filePath(QStringLiteral("original.wav"));
    QFile           original(originalPath);
    QVERIFY(original.open(QIODevice::WriteOnly));
    const QByteArray payload("immutable source bytes");
    QCOMPARE(original.write(payload), qint64(payload.size()));
    original.close();
    const auto linked = store.referenceFile(originalPath);
    QVERIFY(linked);
    QVERIFY(linked.value.blobId.isEmpty());
    QVERIFY(!store.containsManagedMedia(linked.value));
    const auto copied = store.copyIntoStore(linked.value);
    QVERIFY2(copied, qPrintable(copied.error));
    QVERIFY(QFile::exists(originalPath));
    QVERIFY(store.managedReference(linked.value));
    QVERIFY(store.containsManagedMedia(linked.value));
    QVERIFY(original.remove());
    LocalMediaStore reopened(directory.filePath(QStringLiteral("store")), key);
    QCOMPARE(reopened.data(linked.value).value, payload);
    LocalMediaStore locked(directory.filePath(QStringLiteral("store")));
    QVERIFY(!locked.containsManagedMedia(linked.value));
    // The note and every old history snapshot still carry the original,
    // un-fingerprinted reference. They resolve to the encrypted owned bytes.
    QCOMPARE(store.data(linked.value).value, payload);
    MediaStream managed(createLocalMediaSource(linked.value, &store));
    QVERIFY(managed.open(QIODevice::ReadOnly));
    QCOMPARE(managed.readAll(), payload);
    managed.close();
    const auto publishable = store.fingerprintExternalFile(linked.value);
    QVERIFY(publishable);
    QCOMPARE(publishable.value.blobId, copied.value.blobId);
    const QString savedPath = directory.filePath(QStringLiteral("saved.wav"));
    const auto    moved     = store.moveToFile(linked.value, savedPath);
    QVERIFY2(moved, qPrintable(moved.error));
    QVERIFY(!store.managedReference(linked.value));
    QVERIFY(!store.containsManagedMedia(linked.value));
    QCOMPARE(store.externalSource(linked.value).value.fileName, savedPath);
    QCOMPARE(store.data(linked.value).value, payload);
    QVERIFY(store.copyIntoStore(linked.value));
    QVERIFY(QFile::remove(savedPath));
    QCOMPARE(store.data(linked.value).value, payload);
}

void LocalMediaStoreTest::encryptedRoundTripAndDeduplication()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    LocalMediaStore  store(directory.path(), SecureEnvelope::generateMasterKey());
    const QByteArray plain("not really a png\0but binary", 27);

    const auto first = store.importData(plain, QStringLiteral("Схема: 1.png"), QStringLiteral("image/png"));
    QVERIFY2(first, qPrintable(first.error));
    const auto second = store.importData(plain, QStringLiteral("copy.png"), QStringLiteral("image/png"));
    QVERIFY2(second, qPrintable(second.error));
    QCOMPARE(first.value.blobId, second.value.blobId);
    QVERIFY(first.value.id != second.value.id);
    QCOMPARE(first.value.portableName, QStringLiteral("Схема_ 1.png"));
    QVERIFY(store.isChunkedManagedBlob(first.value.blobId));

    QDirIterator files(directory.path(), QDir::Files, QDirIterator::Subdirectories);
    int          blobCount = 0;
    QString      blobPath;
    while (files.hasNext()) {
        blobPath = files.next();
        ++blobCount;
    }
    QCOMPARE(blobCount, 1);
    QFile encrypted(blobPath);
    QVERIFY(encrypted.open(QIODevice::ReadOnly));
    QVERIFY(!encrypted.readAll().contains(plain));

    const auto opened = store.data(first.value.blobId);
    QVERIFY2(opened, qPrintable(opened.error));
    QCOMPARE(opened.value, plain);
}

void LocalMediaStoreTest::concurrentReadsUseTheCachedKey()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    LocalMediaStore  store(directory.path(), SecureEnvelope::generateMasterKey());
    const QByteArray plain("thread-safe local media");
    const auto       imported = store.importData(plain, QStringLiteral("image.png"), QStringLiteral("image/png"));
    QVERIFY2(imported, qPrintable(imported.error));

    std::array<LocalMediaDataResult, 8> results;
    std::array<std::thread, 8>          workers;
    for (std::size_t index = 0; index < workers.size(); ++index) {
        workers[index]
            = std::thread([&store, &results, &imported, index] { results[index] = store.data(imported.value.blobId); });
    }
    for (auto &worker : workers)
        worker.join();
    for (const auto &result : results) {
        QVERIFY2(result, qPrintable(result.error));
        QCOMPARE(result.value, plain);
    }
}

void LocalMediaStoreTest::garbageCollectionKeepsDraftsAndOfflineRecycledNotes()
{
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto           root = profile.filePath(QStringLiteral("media"));
    const auto           key  = SecureEnvelope::generateMasterKey();
    FileDraftStore       drafts(profile.filePath(QStringLiteral("drafts")), key);
    const auto           scope = QStringLiteral("disabled-account:0123456789abcdef");
    FileRemoteCacheStore cache(
        FileRemoteCacheStore::profileCachePath(profile.path(), QStringLiteral("xmpppubsub"), scope), scope, key);
    const auto draftId = QUuid::createUuid();
    const auto noteId  = QStringLiteral("recycled-note");
    QByteArray sharedId, posterId, orphanId;
    {
        LocalMediaStore store(root, key);
        const auto      first  = store.importData("shared", QStringLiteral("a.bin"), {});
        const auto      second = store.importData("shared", QStringLiteral("b.bin"), {});
        const auto      poster = store.importData("poster", QStringLiteral("poster.jpg"), {});
        const auto      orphan = store.importData("orphan", QStringLiteral("orphan.bin"), {});
        QVERIFY(first && second && poster && orphan);
        QCOMPARE(first.value.blobId, second.value.blobId);
        QVERIFY(first.value.id != second.value.id);
        sharedId = first.value.blobId;
        posterId = poster.value.blobId;
        orphanId = orphan.value.blobId;

        DraftRecord draft;
        draft.id        = draftId;
        draft.state     = DraftRecord::Publishing;
        draft.storageId = QStringLiteral("offline");
        draft.media     = { first.value };
        QVERIFY(!drafts.write(draft));
        RemoteCacheRecord note;
        note.id                         = noteId;
        note.folderId                   = FolderCatalog::recycleBinId();
        note.media                      = { second.value };
        note.media.first().posterBlobId = posterId;
        QVERIFY(!cache.put(note));
    }

    const auto shared = managedPath(root, sharedId);
    const auto poster = managedPath(root, posterId);
    const auto orphan = managedPath(root, orphanId);
    QVERIFY(ageFile(shared) && ageFile(poster) && ageFile(orphan));
    const auto orphanBytes = QFileInfo(orphan).size();
    const auto sharedBytes = QFileInfo(shared).size();
    const auto posterBytes = QFileInfo(poster).size();

    LocalMediaStore reopened(root, key);
    const auto      collect = [&] {
        return reopened.collectGarbage([&](LocalMediaReachability &marked) {
            if (const auto error = drafts.markMedia(marked))
                return error.message;
            return FileRemoteCacheStore::markProfileMedia(profile.path(), key, marked).message;
        });
    };
    const auto startup = collect();
    QVERIFY2(startup.error.isEmpty(), qPrintable(startup.error));
    QCOMPARE(startup.reclaimedBytes, orphanBytes);
    QVERIFY(!QFileInfo::exists(orphan));
    QVERIFY(QFileInfo::exists(shared) && QFileInfo::exists(poster));

    QVERIFY(!drafts.remove(draftId));
    QCOMPARE(collect().reclaimedBytes, 0);
    QVERIFY(reopened.containsManagedBlob(sharedId));
    QVERIFY(!cache.remove(noteId));
    QCOMPARE(collect().reclaimedBytes, sharedBytes + posterBytes);
    QVERIFY(!reopened.containsManagedBlob(sharedId));
}

void LocalMediaStoreTest::garbageCollectionSeparatesLocatorsBlobsAndPartialCaches()
{
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto      root = profile.filePath(QStringLiteral("media"));
    const auto      key  = SecureEnvelope::generateMasterKey();
    LocalMediaStore store(root, key);
    const auto      externalPath = profile.filePath(QStringLiteral("original.bin"));
    QFile           external(externalPath);
    QVERIFY(external.open(QIODevice::WriteOnly));
    QCOMPARE(external.write("external"), 8);
    external.close();
    MediaReference alias;
    QByteArray     blobId;
    {
        const auto linked = store.referenceFile(externalPath);
        QVERIFY(linked);
        const auto managed = store.copyIntoStore(linked.value);
        QVERIFY(managed);
        alias.id           = linked.value.id;
        alias.portableName = linked.value.portableName;
        alias.size         = linked.value.size;
        blobId             = managed.value.blobId;
    }
    // V1 content locators have no blob ID in the payload. The authenticated
    // context carries it instead; old profiles must remain readable and collectible.
    const auto hex        = QString::fromLatin1(blobId.toHex());
    const auto legacyPath = QDir(root).filePath(QStringLiteral("external/") + hex.left(2) + QLatin1Char('/')
                                                + hex.mid(2, 2) + QLatin1Char('/') + hex + QStringLiteral(".source"));
    QVERIFY(QDir().mkpath(QFileInfo(legacyPath).absolutePath()));
    const auto  checksum = QCryptographicHash::hash(QByteArrayLiteral("external"), QCryptographicHash::Sha256);
    QByteArray  payload;
    QDataStream stream(&payload, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_5_10);
    stream << quint32(0x414b4553) << quint16(1) << externalPath << qint64(8) << checksum
           << QFileInfo(externalPath).lastModified().toMSecsSinceEpoch() << quint32(LocalMediaStore::ExternalChunkSize)
           << QList<QByteArray> { checksum };
    const AeadContext context { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media-source"), hex, 1,
                                QStringLiteral("external-file") };
    const auto        legacy = SecureEnvelope::seal(payload, key, context);
    QVERIFY(legacy);
    QFile locator(legacyPath);
    QVERIFY(locator.open(QIODevice::WriteOnly));
    QCOMPARE(locator.write(legacy.value), legacy.value.size());
    locator.close();
    MediaReference legacyReference = alias;
    legacyReference.id             = QUuid::createUuid();
    legacyReference.blobId         = blobId;
    const auto legacySource        = store.externalSource(legacyReference);
    QVERIFY2(legacySource, qPrintable(legacySource.error));
    QCOMPARE(legacySource.value.blobId, blobId);

    const auto provider = QStringLiteral("provider");
    const auto source   = QStringLiteral("immutable");
    auto       sealed   = store.partialMediaCache(provider, source, 4);
    QVERIFY(sealed);
    const auto reader = [cache = sealed.get()](quint64 index, QString *error) {
        return cache->readOnly(index, cache->expectedPlainSize(index), {}, error);
    };
    QVERIFY(!createCompleteCachedMediaSource(sealed, 4, LocalMediaStore::ManagedChunkSize, reader));
    QVERIFY(sealed->write(0, QByteArrayLiteral("http"), 4));
    {
        auto local = createCompleteCachedMediaSource(sealed, 4, LocalMediaStore::ManagedChunkSize, reader);
        QVERIFY(local);
        QString error;
        QVERIFY2(local->open(&error), qPrintable(error));
        QByteArray bytes(4, Qt::Uninitialized);
        QCOMPARE(local->read(0, bytes.data(), bytes.size(), &error), qint64(4));
        QCOMPARE(bytes, QByteArrayLiteral("http"));
        QCOMPARE(local->read(1, bytes.data(), 2, &error), qint64(2));
        QCOMPARE(bytes.first(2), QByteArrayLiteral("tt"));
    }
    QVERIFY(!sealed->hasAllChunks(2));
    const auto verify = [](quint64, const QByteArray &bytes) { return bytes == QByteArrayLiteral("wire"); };
    {
        const auto opaque = store.opaqueMediaCache(provider, source);
        QVERIFY(opaque && opaque->write(0, QByteArrayLiteral("wire"), 4, verify));
    }
    const auto interruptedWrite = managedPath(root, blobId) + QStringLiteral(".ab12Cd");
    QVERIFY(QFile::copy(managedPath(root, blobId), interruptedWrite));
    QFile userFile(managedPath(root, blobId) + QStringLiteral(".us12Er"));
    QVERIFY(userFile.open(QIODevice::WriteOnly));
    QCOMPARE(userFile.write("user-owned"), 10);
    userFile.close();
    QVERIFY(store.referenceFile(userFile.fileName()));
    QDirIterator files(root, QDir::Files, QDirIterator::Subdirectories);
    while (files.hasNext())
        QVERIFY(ageFile(files.next()));
    const auto recentId = store.importData("recent", QStringLiteral("recent.bin"), {}).value.blobId;
    QVERIFY(!recentId.isEmpty());

    const auto held = store.collectGarbage([&](LocalMediaReachability &marked) {
        marked.addAttachmentUris(alias.uri());
        marked.addPartial(provider, source, true);
        return QString();
    });
    QVERIFY2(held.error.isEmpty(), qPrintable(held.error));
    QCOMPARE(held.reclaimedBytes, 0);
    QVERIFY(QFileInfo::exists(legacyPath));
    QVERIFY(held.nextEligibleMs > 0);
    QCOMPARE(store.data(alias).value, QByteArray("external"));
    QCOMPARE(sealed->read(0, 4), QByteArray("http"));
    sealed.reset();

    const auto orphanId = store.importData("unowned", QStringLiteral("unowned.bin"), {}).value.blobId;
    QVERIFY(!orphanId.isEmpty());
    QVERIFY(ageFile(managedPath(root, orphanId)));
    QVariantList owners;
    const auto   inspected = store.collectGarbage(
        [&](LocalMediaReachability &marked) {
            marked.setOwner(QStringLiteral("test-draft"), QStringLiteral("note-1"), {}, QStringLiteral("test-storage"),
                            QStringLiteral("note-1"));
            if (!marked.add(alias))
                return QStringLiteral("Invalid attachment");
            marked.setOwner(QStringLiteral("test-cache"), QStringLiteral("note-2"));
            if (!marked.add(alias))
                return QStringLiteral("Invalid attachment");
            return QString();
        },
        LocalMediaStore::GarbageGracePeriod, {}, {}, [&](QVariantList rows) { owners = std::move(rows); });
    QVERIFY2(inspected.error.isEmpty(), qPrintable(inspected.error));
    QVERIFY(!inspected.interrupted);
    QCOMPARE(inspected.reclaimedBytes, 0);
    QCOMPARE(std::count_if(inspected.ownerMedia.cbegin(), inspected.ownerMedia.cend(),
                           [&](const auto &reference) { return reference == alias; }),
             1);
    QSet<QString> tokens;
    for (const auto &row : owners) {
        const auto value = row.toMap();
        if (value.value(QStringLiteral("identity")).toString() == alias.id.toString(QUuid::WithoutBraces))
            tokens.insert(value.value(QStringLiteral("mediaToken")).toString());
    }
    QCOMPARE(tokens.size(), 1);
    QVERIFY(!tokens.cbegin()->isEmpty());
    QVERIFY(store.containsManagedBlob(blobId));
    QVERIFY(store.containsManagedBlob(orphanId));
    QCOMPARE(std::count_if(owners.cbegin(), owners.cend(),
                           [&](const QVariant &row) {
                               return row.toMap().value(QStringLiteral("identity")).toString()
                                   == alias.id.toString(QUuid::WithoutBraces);
                           }),
             2);
    QVERIFY(std::any_of(owners.cbegin(), owners.cend(), [&](const QVariant &row) {
        const auto value = row.toMap();
        return value.value(QStringLiteral("source")).toString() == QStringLiteral("test-draft")
            && value.value(QStringLiteral("note")).toString() == QStringLiteral("note-1")
            && value.value(QStringLiteral("storageId")).toString() == QStringLiteral("test-storage")
            && value.value(QStringLiteral("actionNoteId")).toString() == QStringLiteral("note-1")
            && value.value(QStringLiteral("attachmentId")).toString() == alias.id.toString(QUuid::WithoutBraces);
    }));
    QVERIFY(std::any_of(owners.cbegin(), owners.cend(), [&](const QVariant &row) {
        const auto value = row.toMap();
        return value.value(QStringLiteral("source")).toString() == QStringLiteral("locator")
            && value.value(QStringLiteral("identity")).toString() == QString::fromLatin1(blobId.toHex());
    }));

    const auto released = store.collectGarbage(noManifests);
    QVERIFY2(released.error.isEmpty(), qPrintable(released.error));
    QVERIFY(released.reclaimedBytes > 0);
    QVERIFY(!store.containsManagedBlob(blobId));
    QVERIFY(!store.hasExternalSource(alias));
    QVERIFY(!QFileInfo::exists(legacyPath));
    QVERIFY(!QFileInfo::exists(interruptedWrite));
    QVERIFY(userFile.open(QIODevice::ReadOnly));
    QCOMPARE(userFile.readAll(), QByteArray("user-owned"));
    QVERIFY(store.containsManagedBlob(recentId));
    QVERIFY(store.partialMediaCache(provider, source, 4)->storedChunkNames().isEmpty());
    QVERIFY(store.opaqueMediaCache(provider, source)->storedChunkNames().isEmpty());
    QVERIFY(external.open(QIODevice::ReadOnly));
    QCOMPARE(external.readAll(), QByteArray("external"));
}

void LocalMediaStoreTest::garbageCollectionRejectsIncompleteOrChangedRoots()
{
    QTemporaryDir profile;
    QVERIFY(profile.isValid());
    const auto      root = profile.filePath(QStringLiteral("media"));
    const auto      key  = SecureEnvelope::generateMasterKey();
    LocalMediaStore store(root, key);
    const auto      name     = QStringLiteral("staged.bin");
    const auto      blobId   = store.importData("staged", name, {}).value.blobId;
    const auto      blobPath = managedPath(root, blobId);
    QVERIFY(!blobId.isEmpty() && ageFile(blobPath));

    const auto draftsPath = profile.filePath(QStringLiteral("drafts"));
    QVERIFY(QDir().mkpath(draftsPath));
    QFile damaged(QDir(draftsPath).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".draft"));
    QVERIFY(damaged.open(QIODevice::WriteOnly));
    QCOMPARE(damaged.write("damaged"), 7);
    damaged.close();
    FileDraftStore drafts(draftsPath, key);
    const auto     unreadable
        = store.collectGarbage([&](LocalMediaReachability &marked) { return drafts.markMedia(marked).message; });
    QVERIFY(!unreadable.error.isEmpty());
    QCOMPARE(unreadable.reclaimedBytes, 0);
    QVERIFY(store.containsManagedBlob(blobId));
    QVERIFY(damaged.remove());
    LocalMediaStore wrongKey(root, SecureEnvelope::generateMasterKey());
    QVERIFY(!wrongKey.collectGarbage(noManifests).error.isEmpty());
    QVERIFY(store.containsManagedBlob(blobId));

    QSemaphore                 marking, resume;
    LocalMediaCollectionResult raced;
    std::thread                sweep([&] {
        raced = store.collectGarbage([&](LocalMediaReachability &) {
            marking.release();
            resume.acquire();
            return QString();
        });
    });
    marking.acquire();
    // The same bytes reuse the old on-disk blob, so the mtime grace period
    // cannot protect this in-flight import or the concurrently written draft.
    auto        reused = store.importData("staged", name, {});
    DraftRecord draft;
    draft.id              = QUuid::createUuid();
    draft.media           = { reused.value };
    const auto writeError = drafts.write(draft);
    resume.release();
    sweep.join();
    QVERIFY(reused);
    QVERIFY(!writeError);
    QVERIFY(raced.interrupted);
    QCOMPARE(raced.reclaimedBytes, 0);
    QCOMPARE(store.data(reused.value).value, QByteArray("staged"));

    {
        const auto writer = LocalMediaStore::beginManifestChange();
        QVERIFY(store.collectGarbage(noManifests).interrupted);
    }
    // Reading a blob already held by a live note must not restart GC.
    const auto orphan = store.importData("orphan", name, {}).value.blobId;
    QVERIFY(!orphan.isEmpty() && ageFile(managedPath(root, orphan)));
    LocalMediaRangeResult read;
    const auto            repeatedRead = store.collectGarbage([&](LocalMediaReachability &) {
        read = store.readManagedRange(blobId, 0, 6);
        return QString();
    });
    QCOMPARE(read.value, QByteArray("staged"));
    QVERIFY2(repeatedRead.error.isEmpty(), qPrintable(repeatedRead.error));
    QVERIFY(!repeatedRead.interrupted);
    QVERIFY(repeatedRead.reclaimedBytes > 0);
    QVERIFY(!store.containsManagedBlob(orphan));
    QVERIFY(store.containsManagedBlob(blobId));

    QVERIFY(!drafts.remove(draft.id));
    draft.media.clear();
    reused               = {};
    const auto collected = store.collectGarbage(noManifests);
    QVERIFY2(collected.error.isEmpty(), qPrintable(collected.error));
    QVERIFY(collected.reclaimedBytes > 0);
    QVERIFY(!QFileInfo::exists(blobPath));
}

void LocalMediaStoreTest::mediaStreamReadsAndSeeks()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    LocalMediaStore  store(directory.path(), SecureEnvelope::generateMasterKey());
    const QByteArray plain("0123456789abcdef");
    const auto       imported = store.importData(plain, QStringLiteral("clip.bin"), QStringLiteral("video/mp4"));
    QVERIFY2(imported, qPrintable(imported.error));

    MediaStream stream(createLocalMediaSource(imported.value, &store));
    QVERIFY2(stream.open(QIODevice::ReadOnly), qPrintable(stream.errorString()));
    QCOMPARE(stream.size(), qint64(plain.size()));
    QCOMPARE(stream.read(4), QByteArray("0123"));
    QCOMPARE(stream.pos(), qint64(4));

    QVERIFY(stream.seek(10));
    QCOMPARE(stream.read(99), QByteArray("abcdef"));
    QCOMPARE(stream.pos(), qint64(plain.size()));
    QVERIFY(stream.atEnd());

    QVERIFY(stream.seek(2));
    QCOMPARE(stream.read(5), QByteArray("23456"));
    QVERIFY(!stream.seek(plain.size() + 1));
    QCOMPARE(stream.pos(), qint64(7));

    stream.close();
    QVERIFY(!stream.isOpen());
}

void LocalMediaStoreTest::sequentialImportIsBoundedAndAtomic()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto root = directory.filePath(QStringLiteral("media"));
    LocalMediaStore store(root, SecureEnvelope::generateMasterKey());
    const qint64 size = LocalMediaStore::ManagedChunkSize * 2 + 137;
    qint64 largestRead = 0;
    int opens = 0;
    const LocalMediaStore::InputFactory open = [&] {
        ++opens;
        return std::make_unique<GeneratedMediaInput>(size, 1, &largestRead);
    };
    const auto imported = store.importSource(open, QStringLiteral("video.mp4"), QStringLiteral("video/mp4"));
    QVERIFY2(imported, qPrintable(imported.error));
    QCOMPARE(opens, 2);
    QCOMPARE(imported.value.size, size);
    QVERIFY(largestRead <= LocalMediaStore::ManagedChunkSize);
    const qint64 offset = LocalMediaStore::ManagedChunkSize - 7;
    const auto range = store.readManagedRange(imported.value, offset, 32);
    QVERIFY2(range, qPrintable(range.error));
    QByteArray expected;
    for (qint64 i = 0; i < 32; ++i)
        expected.append(char((offset + i + 1) % 251));
    QCOMPARE(range.value, expected);
    QVERIFY(!store.data(imported.value, size - 1));

    opens = 0;
    const auto deduplicated = store.importSource(open, QStringLiteral("same.mp4"), QStringLiteral("video/mp4"), size);
    QVERIFY2(deduplicated, qPrintable(deduplicated.error));
    QCOMPARE(deduplicated.value.blobId, imported.value.blobId);
    QCOMPARE(opens, 1);

    // Do not install a partially written blob when the provider changes, the
    // user cancels the second pass, or advertised length differs.
    const auto changed = store.importSource([&]() -> std::unique_ptr<QIODevice> {
        return std::make_unique<GeneratedMediaInput>(size, ++opens + 5, &largestRead);
    }, QStringLiteral("changed.bin"), QStringLiteral("application/octet-stream"));
    QVERIFY(!changed);
    opens = 0;
    const auto cancelled = store.importSource([&]() -> std::unique_ptr<QIODevice> {
        ++opens;
        return std::make_unique<GeneratedMediaInput>(size, 12, &largestRead);
    }, QStringLiteral("cancelled.bin"), QStringLiteral("application/octet-stream"), size, {},
        [&](qint64 delta) { return opens < 2 || delta == 0; });
    QVERIFY(!cancelled);
    QCOMPARE(opens, 2);
    QVERIFY(!store.importSource(open, QStringLiteral("wrong-size.bin"), QStringLiteral("application/octet-stream"), size + 1));

    QDirIterator blobs(root, QStringList() << QStringLiteral("*.blob"), QDir::Files, QDirIterator::Subdirectories);
    int count = 0;
    while (blobs.hasNext()) {
        blobs.next();
        ++count;
    }
    QCOMPARE(count, 1);

    // A 3 GiB advertised source must not allocate from its reported size.
    // Cancel after the first chunk rather than making every test write 3 GiB.
    const qint64 movieSize = 3LL * 1024 * 1024 * 1024;
    qint64 processed = 0;
    const auto large = store.importSource([&]() -> std::unique_ptr<QIODevice> {
        return std::make_unique<GeneratedMediaInput>(movieSize, 9, &largestRead);
    }, QStringLiteral("movie.mp4"), QStringLiteral("video/mp4"), movieSize, {},
        [&](qint64 delta) { processed += delta; return !processed; });
    QVERIFY(!large);
    QCOMPARE(processed, LocalMediaStore::ManagedChunkSize);
    QVERIFY(largestRead <= LocalMediaStore::ManagedChunkSize);

    const auto empty = store.importSource([&]() -> std::unique_ptr<QIODevice> {
        return std::make_unique<GeneratedMediaInput>(0, 0, &largestRead);
    }, QStringLiteral("empty.txt"), QStringLiteral("text/plain"), 0);
    QVERIFY2(empty, qPrintable(empty.error));
    QVERIFY(empty.value.isValid());
    QCOMPARE(empty.value.size, qint64(0));
    const auto emptyData = store.data(empty.value);
    QVERIFY2(emptyData, qPrintable(emptyData.error));
    QVERIFY(emptyData.value.isEmpty());
}

void LocalMediaStoreTest::managedChunkedMediaStreamsVerifiedRanges()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QByteArray masterKey = SecureEnvelope::generateMasterKey();
    LocalMediaStore  store(QDir(directory.path()).filePath(QStringLiteral("store")), masterKey);

    QByteArray plain(int(LocalMediaStore::ManagedChunkSize * 2 + 137), Qt::Uninitialized);
    for (int i = 0; i < plain.size(); ++i)
        plain[i] = char('A' + (i % 19));

    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("large-video.bin"));
    QFile         source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(plain), qint64(plain.size()));
    source.close();

    const auto imported = store.importFile(sourcePath);
    QVERIFY2(imported, qPrintable(imported.error));
    QVERIFY(store.isChunkedManagedBlob(imported.value.blobId));
    QCOMPARE(imported.value.size, qint64(plain.size()));

    const qint64 boundary = LocalMediaStore::ManagedChunkSize;
    const auto   range    = store.readManagedRange(imported.value.blobId, boundary - 31, 96);
    QVERIFY2(range, qPrintable(range.error));
    QCOMPARE(range.totalSize, qint64(plain.size()));
    QCOMPARE(range.value, plain.mid(int(boundary - 31), 96));

    MediaStream stream(createLocalMediaSource(imported.value, &store));
    QVERIFY2(stream.open(QIODevice::ReadOnly), qPrintable(stream.errorString()));
    QVERIFY(stream.seek(boundary * 2 - 11));
    QCOMPARE(stream.read(64), plain.mid(int(boundary * 2 - 11), 64));
    stream.close();

    QDirIterator files(QDir(directory.path()).filePath(QStringLiteral("store")),
                       QStringList() << QStringLiteral("*.blob"), QDir::Files, QDirIterator::Subdirectories);
    QVERIFY(files.hasNext());
    const QString blobPath = files.next();
    QVERIFY(!files.hasNext());

    QFile encrypted(blobPath);
    QVERIFY(encrypted.open(QIODevice::ReadWrite));
    QVERIFY(encrypted.size() > 32);
    QVERIFY(encrypted.seek(encrypted.size() - 1));
    char tail = 0;
    QCOMPARE(encrypted.read(&tail, 1), qint64(1));
    tail = char(uchar(tail) ^ 0x01);
    QVERIFY(encrypted.seek(encrypted.size() - 1));
    QCOMPARE(encrypted.write(&tail, 1), qint64(1));
    encrypted.close();

    MediaStream corrupted(createLocalMediaSource(imported.value, &store));
    QVERIFY2(corrupted.open(QIODevice::ReadOnly), qPrintable(corrupted.errorString()));
    QCOMPARE(corrupted.read(32), plain.left(32));
    QVERIFY(corrupted.seek(boundary * 2));
    QVERIFY(corrupted.read(16).isEmpty());
    QVERIFY(!corrupted.errorString().isEmpty());
}

void LocalMediaStoreTest::legacyManagedEnvelopeRemainsReadable()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QByteArray masterKey = SecureEnvelope::generateMasterKey();
    LocalMediaStore  store(directory.path(), masterKey);
    const QByteArray plain  = QByteArray("legacy whole-envelope media") + QByteArray(1024 * 1024, 'l');
    const QByteArray idKey  = SecureEnvelope::deriveKey(masterKey, KeyDomain::LocalMedia);
    const QByteArray blobId = QMessageAuthenticationCode::hash(plain, idKey, QCryptographicHash::Sha256);
    const QByteArray hex    = blobId.toHex();
    const QString blobPath  = directory.path() + QLatin1Char('/') + QString::fromLatin1(hex.left(2)) + QLatin1Char('/')
        + QString::fromLatin1(hex.mid(2, 2)) + QLatin1Char('/') + QString::fromLatin1(hex) + QStringLiteral(".blob");
    QVERIFY(QDir().mkpath(QFileInfo(blobPath).absolutePath()));

    const AeadContext context { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media"),
                                QString::fromLatin1(blobId.toHex()), 1, QStringLiteral("attachment") };
    const auto        sealed = SecureEnvelope::seal(plain, masterKey, context);
    QVERIFY2(sealed, qPrintable(sealed.error.message));
    QFile file(blobPath);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(sealed.value), qint64(sealed.value.size()));
    file.close();
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(SecureEnvelope::verify(file, masterKey, context));
    QVERIFY(file.seek(0));
    QString verificationError;
    QVERIFY(!SecureEnvelope::verify(file, SecureEnvelope::generateMasterKey(), context, &verificationError));
    QVERIFY(!verificationError.isEmpty());
    QVERIFY(file.seek(0));
    auto differentContext = context;
    differentContext.itemId += QStringLiteral("-other");
    QVERIFY(!SecureEnvelope::verify(file, masterKey, differentContext, &verificationError));
    QCOMPARE(verificationError, QStringLiteral("Encryption context or payload framing mismatch"));
    file.close();

    QVERIFY(store.containsManagedBlob(blobId));
    QVERIFY(!store.isChunkedManagedBlob(blobId));
    QVERIFY(ageFile(blobPath));
    LocalMediaStore wrongKey(directory.path(), SecureEnvelope::generateMasterKey());
    MediaInventoryRequest request;
    const auto inventory = wrongKey.collectGarbage(noManifests, LocalMediaStore::GarbageGracePeriod,
                                                   {}, {}, [](QVariantList) {}, &request);
    QCOMPARE(inventory.files.size(), 1);
    const auto card = inventory.files.first().toMap();
    QCOMPARE(card.value("format").toString(), QStringLiteral("QNSE"));
    QCOMPARE(card.value("state").toString(), QStringLiteral("authentication"));
    QVERIFY(card.value("removable").toBool());
    QCOMPARE(inventory.removed, 0);
    QVERIFY(QFileInfo::exists(blobPath));
    const auto opened = store.data(blobId);
    QVERIFY2(opened, qPrintable(opened.error));
    QCOMPARE(opened.value, plain);

    MediaReference reference;
    reference.id           = QUuid::createUuid();
    reference.blobId       = blobId;
    reference.originalName = QStringLiteral("legacy.bin");
    reference.portableName = QStringLiteral("legacy.bin");
    reference.mediaType    = QStringLiteral("application/octet-stream");
    reference.size         = plain.size();
    reference.checksum     = QCryptographicHash::hash(plain, QCryptographicHash::Sha256);
    MediaStream stream(createLocalMediaSource(reference, &store));
    QVERIFY2(stream.open(QIODevice::ReadOnly), qPrintable(stream.errorString()));
    QVERIFY(stream.seek(7));
    QCOMPARE(stream.read(5), plain.mid(7, 5));
}

void LocalMediaStoreTest::externalFileReferenceStreamsBeforeFingerprinting()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(QDir(directory.path()).mkpath(QStringLiteral("store")));

    QByteArray plain(int(LocalMediaStore::ExternalChunkSize + 64), 'a');
    for (int i = 0; i < plain.size(); ++i)
        plain[i] = char('a' + (i % 23));

    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("large-video.bin"));
    QFile         source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(plain), qint64(plain.size()));
    source.close();

    LocalMediaStore store(QDir(directory.path()).filePath(QStringLiteral("store")),
                          SecureEnvelope::generateMasterKey());
    const auto      referenced = store.referenceFile(sourcePath);
    QVERIFY2(referenced, qPrintable(referenced.error));
    QVERIFY(referenced.value.isValid());
    QVERIFY(!referenced.value.hasContentFingerprint());
    QVERIFY(referenced.value.blobId.isEmpty());
    QVERIFY(referenced.value.checksum.isEmpty());
    QCOMPARE(referenced.value.size, qint64(plain.size()));
    QVERIFY(store.contains(referenced.value));

    const auto external = store.externalSource(referenced.value);
    QVERIFY2(external, qPrintable(external.error));
    QVERIFY(!external.value.hasFingerprint());
    QCOMPARE(external.value.chunkSize, quint32(LocalMediaStore::ExternalChunkSize));
    QVERIFY(external.value.chunkHashes.isEmpty());

    MediaStream stream(createLocalMediaSource(referenced.value, &store));
    QVERIFY2(stream.open(QIODevice::ReadOnly), qPrintable(stream.errorString()));
    const qint64 boundary = LocalMediaStore::ExternalChunkSize;
    QVERIFY(stream.seek(boundary - 16));
    QCOMPARE(stream.read(48), plain.mid(int(boundary - 16), 48));
    QVERIFY(stream.seek(12345));
    QCOMPARE(stream.read(777), plain.mid(12345, 777));

    const auto materialized = store.data(referenced.value);
    QVERIFY2(materialized, qPrintable(materialized.error));
    QCOMPARE(materialized.value, plain);
}

void LocalMediaStoreTest::externalSourceIsDetectedWithoutTheKey()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString root = QDir(directory.path()).filePath(QStringLiteral("store"));
    QVERIFY(QDir().mkpath(root));
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("report.pdf"));
    QFile         source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(QByteArrayLiteral("kept in place")), qint64(13));
    source.close();

    LocalMediaStore store(root, SecureEnvelope::generateMasterKey());
    const auto      kept = store.referenceFile(sourcePath);
    QVERIFY2(kept, qPrintable(kept.error));
    QVERIFY(store.hasExternalSource(kept.value));
    const auto copied
        = store.importData(QByteArrayLiteral("copied"), QStringLiteral("copy.txt"), QStringLiteral("text/plain"));
    QVERIFY2(copied, qPrintable(copied.error));
    QVERIFY(!store.hasExternalSource(copied.value));

    // Only the locator's presence matters: another key cannot open it.
    LocalMediaStore otherKey(root, SecureEnvelope::generateMasterKey());
    QVERIFY(otherKey.hasExternalSource(kept.value));
    QVERIFY(!otherKey.externalSource(kept.value));
}

void LocalMediaStoreTest::movingToAFileRelocatesEveryReference()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString root = QDir(directory.path()).filePath(QStringLiteral("store"));
    QVERIFY(QDir().mkpath(root));
    LocalMediaStore store(root, SecureEnvelope::generateMasterKey());

    // Several managed chunks, so the move streams the encrypted blob.
    QByteArray plain(int(2 * LocalMediaStore::ManagedChunkSize + 4321), '\0');
    for (int i = 0; i < plain.size(); ++i)
        plain[i] = char((i * 31) % 251);
    const auto imported
        = store.importData(plain, QStringLiteral("report.bin"), QStringLiteral("application/octet-stream"));
    QVERIFY2(imported, qPrintable(imported.error));
    // Another note referring to the same content.
    MediaReference other = imported.value;
    other.id             = QUuid::createUuid();

    const QString target = QDir(directory.path()).filePath(QStringLiteral("Documents/report.bin"));
    QVERIFY(QDir().mkpath(QFileInfo(target).absolutePath()));
    const auto moved = store.moveToFile(imported.value, target);
    QVERIFY2(moved, qPrintable(moved.error));

    QFile saved(target);
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(saved.readAll(), plain);
    QVERIFY(!store.containsManagedBlob(imported.value.blobId));
    for (const MediaReference &reference : { imported.value, other }) {
        QVERIFY(store.hasExternalSource(reference));
        QVERIFY(store.contains(reference));
        const auto source = store.externalSource(reference);
        QVERIFY2(source, qPrintable(source.error));
        QCOMPARE(source.value.fileName, QFileInfo(target).canonicalFilePath());
        const auto data = store.data(reference);
        QVERIFY2(data, qPrintable(data.error));
        QCOMPARE(data.value, plain);
    }

    // Nothing is left in encrypted storage to move.
    QVERIFY(!store.moveToFile(imported.value, QDir(directory.path()).filePath(QStringLiteral("again.bin"))));
}

void LocalMediaStoreTest::externalFileFingerprintCachesContentIdentity()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QByteArray plain(int(LocalMediaStore::ExternalChunkSize + 64), 'q');
    const QString    sourcePath = QDir(directory.path()).filePath(QStringLiteral("lazy-video.bin"));
    QFile            source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(plain), qint64(plain.size()));
    source.close();

    const auto      masterKey = SecureEnvelope::generateMasterKey();
    LocalMediaStore store(QDir(directory.path()).filePath(QStringLiteral("store")), masterKey);
    auto            linked = store.referenceFile(sourcePath);
    QVERIFY2(linked, qPrintable(linked.error));
    QVERIFY(!linked.value.hasContentFingerprint());
    linked.value.posterFrameMs      = 1000;
    linked.value.videoThumbnailJpeg = QByteArrayLiteral("preview of unchanged source");
    linked.value.posterBlobId       = QByteArray(32, 'p');

    const auto fingerprinted = store.fingerprintExternalFile(linked.value);
    QVERIFY2(fingerprinted, qPrintable(fingerprinted.error));
    QVERIFY(fingerprinted.value.hasContentFingerprint());
    QCOMPARE(fingerprinted.value.videoThumbnailJpeg, linked.value.videoThumbnailJpeg);
    QCOMPARE(fingerprinted.value.posterBlobId, linked.value.posterBlobId);
    QCOMPARE(fingerprinted.value.id, linked.value.id);
    QCOMPARE(fingerprinted.value.checksum, QCryptographicHash::hash(plain, QCryptographicHash::Sha256));
    QCOMPARE(fingerprinted.value.blobId,
             QMessageAuthenticationCode::hash(plain, SecureEnvelope::deriveKey(masterKey, KeyDomain::LocalMedia),
                                              QCryptographicHash::Sha256));

    const auto cached = store.externalSource(fingerprinted.value);
    QVERIFY2(cached, qPrintable(cached.error));
    QVERIFY(cached.value.hasFingerprint());
    QCOMPARE(cached.value.chunkHashes.size(), 2);
    QCOMPARE(cached.value.blobId, fingerprinted.value.blobId);

    // An unchanged source reuses the encrypted cached fingerprint.
    const auto reused = store.fingerprintExternalFile(linked.value);
    QVERIFY2(reused, qPrintable(reused.error));
    QCOMPARE(reused.value.blobId, fingerprinted.value.blobId);
    QCOMPARE(reused.value.checksum, fingerprinted.value.checksum);

    const auto managed = store.importData(plain, QStringLiteral("managed-video.bin"), QStringLiteral("video/mp4"));
    QVERIFY2(managed, qPrintable(managed.error));
    QCOMPARE(managed.value.blobId, fingerprinted.value.blobId);
}

void LocalMediaStoreTest::externalFileFingerprintInvalidatesOnSourceRevision()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QByteArray    plain(4096, 'a');
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("revision-video.bin"));
    QFile         source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(plain), qint64(plain.size()));
    source.close();

    LocalMediaStore store(QDir(directory.path()).filePath(QStringLiteral("store")),
                          SecureEnvelope::generateMasterKey());
    auto            linked = store.referenceFile(sourcePath);
    QVERIFY2(linked, qPrintable(linked.error));
    linked.value.posterFrameMs      = 1000;
    linked.value.videoThumbnailJpeg = QByteArrayLiteral("preview of original source");
    linked.value.posterBlobId       = QByteArray(32, 'p');
    const auto first                = store.fingerprintExternalFile(linked.value);
    QVERIFY2(first, qPrintable(first.error));

    QVERIFY(source.open(QIODevice::ReadWrite));
    QVERIFY(source.seek(17));
    QCOMPARE(source.write("b", 1), qint64(1));
    QVERIFY(source.flush());
    QVERIFY(source.setFileTime(QDateTime::currentDateTimeUtc().addSecs(2), QFileDevice::FileModificationTime));
    source.close();

    const auto stale = store.externalSource(first.value);
    QVERIFY(!stale);
    QVERIFY(stale.error.contains(QStringLiteral("changed")));

    MediaStream staleStream(createLocalMediaSource(first.value, &store));
    QVERIFY(!staleStream.open(QIODevice::ReadOnly));
    QVERIFY2(staleStream.errorString().contains(QStringLiteral("changed")), qPrintable(staleStream.errorString()));

    const auto refreshed = store.fingerprintExternalFile(linked.value);
    QVERIFY2(refreshed, qPrintable(refreshed.error));
    QVERIFY(refreshed.value.hasContentFingerprint());
    QVERIFY(refreshed.value.checksum != first.value.checksum);
    QVERIFY(refreshed.value.blobId != first.value.blobId);
    QCOMPARE(refreshed.value.posterFrameMs, qint64(-1));
    QVERIFY(refreshed.value.videoThumbnailJpeg.isEmpty());
    QVERIFY(refreshed.value.posterBlobId.isEmpty());
    const auto cached = store.fingerprintExternalFile(first.value);
    QVERIFY(cached);
    QVERIFY(cached.value.videoThumbnailJpeg.isEmpty());
    QVERIFY(cached.value.posterBlobId.isEmpty());
}

void LocalMediaStoreTest::externalFileReferenceRejectsChangedChunks()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QByteArray    plain(int(LocalMediaStore::ExternalChunkSize + 32), 'x');
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("mutable-video.bin"));
    QFile         source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(plain), qint64(plain.size()));
    source.close();

    // Normalize the source revision to whole-second precision before linking.
    // Some CI filesystems cannot restore arbitrary millisecond mtimes exactly,
    // but they can preserve this representable timestamp across a content edit.
    auto stableMtime = QDateTime::currentDateTimeUtc().addSecs(-5);
    stableMtime.setMSecsSinceEpoch((stableMtime.toMSecsSinceEpoch() / 1000) * 1000);
    QVERIFY(source.open(QIODevice::ReadWrite));
    QVERIFY(source.flush());
    QVERIFY(source.setFileTime(stableMtime, QFileDevice::FileModificationTime));
    source.close();

    LocalMediaStore store(QDir(directory.path()).filePath(QStringLiteral("store")),
                          SecureEnvelope::generateMasterKey());
    const auto      linked = store.referenceFile(sourcePath);
    QVERIFY2(linked, qPrintable(linked.error));
    const auto fingerprinted = store.fingerprintExternalFile(linked.value);
    QVERIFY2(fingerprinted, qPrintable(fingerprinted.error));
    const auto originalMtime = QFileInfo(sourcePath).lastModified();

    // Preserve both cheap revision fields deliberately. The cached per-chunk
    // SHA-256 must still detect this same-size/same-mtime content replacement.
    QVERIFY(source.open(QIODevice::ReadWrite));
    QVERIFY(source.seek(LocalMediaStore::ExternalChunkSize + 7));
    QCOMPARE(source.write("z", 1), qint64(1));
    QVERIFY(source.flush());
    QVERIFY(source.flush());
    QVERIFY(source.setFileTime(originalMtime, QFileDevice::FileModificationTime));
    source.close();
    QCOMPARE(QFileInfo(sourcePath).lastModified().toMSecsSinceEpoch(), originalMtime.toMSecsSinceEpoch());

    MediaStream stream(createLocalMediaSource(fingerprinted.value, &store));
    QVERIFY2(stream.open(QIODevice::ReadOnly), qPrintable(stream.errorString()));
    QVERIFY(stream.seek(LocalMediaStore::ExternalChunkSize));
    QVERIFY(stream.read(16).isEmpty());
    QVERIFY(!stream.errorString().isEmpty());

    const auto materialized = store.data(fingerprinted.value);
    QVERIFY(!materialized);
    QVERIFY(materialized.error.contains(QStringLiteral("changed")));
}

void LocalMediaStoreTest::externalAviUsesExtensionMimeType()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("movie.avi"));
    QFile         source(sourcePath);
    QVERIFY(source.open(QIODevice::WriteOnly));
    QCOMPARE(source.write(QByteArray(128, '\x01')), qint64(128));
    source.close();

    LocalMediaStore store(QDir(directory.path()).filePath(QStringLiteral("store")),
                          SecureEnvelope::generateMasterKey());
    const auto      linked = store.referenceFile(sourcePath);
    QVERIFY2(linked, qPrintable(linked.error));
    QVERIFY2(linked.value.mediaType.startsWith(QStringLiteral("video/")), qPrintable(linked.value.mediaType));
}

void LocalMediaStoreTest::portableNames()
{
    QCOMPARE(Utils::portableFileName(QStringLiteral("CON.txt")), QStringLiteral("_CON.txt"));
    QCOMPARE(Utils::portableFileName(QFileInfo(QStringLiteral("folder/name?.jpg")).fileName()),
             QStringLiteral("name_.jpg"));
    QCOMPARE(Utils::portableFileName(QStringLiteral("trailing. ")), QStringLiteral("trailing"));
}

void LocalMediaStoreTest::markdownDisplayTitle()
{
    Note note(new NoteData(nullptr));
    note.setFormat(Note::Markdown);
    note.setTitle(
        QStringLiteral("![Screenshot_20240724_180235.png](%21%5BScreenshot_20240724_180235.png%5D%28anykeep-media__"
                       "e8338b20-71c6-45ed-aa25-425fc2e497e5_Screenshot_20240724_180235.png%20_Screenshot_20240724_"
                       "180235.png_%29/Screenshot_20240724_180235.png \"Screenshot_20240724_180235.png\")"));
    QCOMPARE(note.displayTitle(), QStringLiteral("Screenshot_20240724_180235.png"));
    QVERIFY(note.title().startsWith(QStringLiteral("![")));
}

void LocalMediaStoreTest::markdownHtmlImageDisplayTitle()
{
    Note note(new NoteData(nullptr));
    note.setFormat(Note::Markdown);
    note.setTitle(
        QStringLiteral("<p align=\"center\"><img src=\"anykeep-media:/11111111-1111-1111-1111-111111111111/photo.png\" "
                       "alt=\"Holiday photo\" width=\"320\" /></p>"));
    QCOMPARE(note.displayTitle(), QStringLiteral("Holiday photo"));
}

void LocalMediaStoreTest::markdownAudioDisplayTitle()
{
    Note note(new NoteData(nullptr));
    note.setFormat(Note::Markdown);
    note.setTitle(
        QStringLiteral("<audio controls src=\"anykeep-media:/11111111-1111-1111-1111-111111111111/audio_20260814.m4a\" "
                       "title=\"Voice &amp; memo\" data-anykeep-duration-ms=\"2500\"></audio>"));
    QCOMPARE(note.displayTitle(), QStringLiteral("Voice & memo"));

    note.setTitle(
        QStringLiteral("<audio controls src=\"anykeep-media:/11111111-1111-1111-1111-111111111111/audio_20260814.m4a\" "
                       "title=\"\" data-anykeep-duration-ms=\"2500\"></audio>"));
    QCOMPARE(note.displayTitle(), QStringLiteral("audio_20260814.m4a"));
}

QTEST_MAIN(LocalMediaStoreTest)
#include "localmediastore_test.moc"
