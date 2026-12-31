#include "localmediastore.h"

#include "localdatakeystore.h"
#include "mediapartialchunkcache.h"
#include "mediasource.h"
#include "secureenvelope.h"
#include "storagefiles.h"
#include "utils.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLockFile>
#include <QMessageAuthenticationCode>
#include <QMimeDatabase>
#include <QMutexLocker>
#include <QObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QtCrypto>

#include <algorithm>
#include <limits>
#include <utility>

namespace AnyKeep {
namespace {

    struct CachedMediaFactoryEntry {
        QObject                            *owner { nullptr };
        LocalMediaStore::CachedMediaFactory factory;
    };

    struct CachedMediaFactoryRegistry {
        QMutex                         mutex;
        QHash<QString, CachedMediaFactoryEntry> factories;
    };

    CachedMediaFactoryRegistry &cachedMediaFactoryRegistry()
    {
        // Clipboard and detached workers may resolve media during application exit.
        static auto *registry = new CachedMediaFactoryRegistry;
        return *registry;
    }

    LocalMediaDataResult completeCachedMediaData(const MediaReference &reference, qint64 maxBytes)
    {
        if (reference.size < 0 || reference.size > maxBytes
            || reference.size > qint64(std::numeric_limits<qsizetype>::max()))
            return { {}, QStringLiteral("The media source exceeds the requested size limit") };
        auto source = LocalMediaStore::cachedMediaSource(reference);
        if (!source)
            return { {}, QStringLiteral("The local media cache is incomplete") };
        QString error;
        if (!source->open(&error))
            return { {}, error.isEmpty() ? QStringLiteral("The local media cache is incomplete") : error };
        if (source->size() != reference.size)
            return { {}, QStringLiteral("The local media cache size does not match its reference") };
        QByteArray result(qsizetype(source->size()), Qt::Uninitialized);
        qint64 position = 0;
        while (position < source->size()) {
            const qint64 requested = qMin<qint64>(LocalMediaStore::ManagedChunkSize, source->size() - position);
            const qint64 count = source->read(position, result.data() + position, requested, &error);
            if (count <= 0 || count > requested)
                return { {}, error.isEmpty() ? QStringLiteral("The local media cache is incomplete") : error };
            position += count;
        }
        if (!reference.checksum.isEmpty()
            && QCryptographicHash::hash(result, QCryptographicHash::Sha256) != reference.checksum)
            return { {}, QStringLiteral("The local media cache failed its integrity check") };
        return { result, {} };
    }

} // namespace

class LocalMediaUse {
public:
    static std::shared_ptr<const LocalMediaUse> acquire(MediaReference reference, QByteArray partial = {},
                                                        bool writing = false, QString purpose = {},
                                                        QString publicationId = {})
    {
        auto lease = std::shared_ptr<const LocalMediaUse>(
            new LocalMediaUse(std::move(reference), std::move(partial), writing,
                              std::move(purpose), std::move(publicationId)), [](const LocalMediaUse *use) {
                {
                    auto              &live = state();
                    const QMutexLocker lock(&live.mutex);
                    if (live.uses.remove(use)) {
                        live.writers -= use->writing;
                        use->changeRoots(live, false);
                    }
                }
                delete use;
            });
        auto              &live = state();
        const QMutexLocker lock(&live.mutex);
        live.uses.insert(lease.get());
        // A root already held at the start of a pass is marked by that pass.
        // Repeated reads of it do not invalidate the snapshot. Remote
        // descriptors and manifest writes remain conservative fences.
        const bool newRoot = lease->changeRoots(live, true);
        if (newRoot || writing || !lease->reference.remoteData.isEmpty())
            ++live.generation;
        live.writers += writing;
        return lease;
    }

    struct State {
        QMutex                       mutex;
        quint64                      generation { 0 };
        qsizetype                    writers { 0 };
        QSet<const LocalMediaUse *>  uses;
        QHash<QUuid, qsizetype>      attachments;
        QHash<QByteArray, qsizetype> blobs, partials;
    };

    static State &state()
    {
        // Clipboard data and detached workers can release a lease during exit.
        static auto *live = new State;
        return *live;
    }

    static bool sameRoots(const MediaReference &a, const MediaReference &b)
    {
        return a.id == b.id && a.blobId == b.blobId && a.posterBlobId == b.posterBlobId && a.remoteData == b.remoteData
            && (a.remoteData.isEmpty() || (a.size == b.size && a.checksum == b.checksum));
    }

    const MediaReference reference;
    const QByteArray     partial;
    const QString        purpose;
    const QString        publicationId;

private:
    bool changeRoots(State &live, bool acquire) const
    {
        bool       added  = false;
        const auto change = [&](auto &counts, const auto &key) {
            if (acquire) {
                if (++counts[key] == 1)
                    added = true;
            } else {
                auto it = counts.find(key);
                if (--it.value() == 0)
                    counts.erase(it);
            }
        };
        if (!reference.id.isNull())
            change(live.attachments, reference.id);
        if (!reference.blobId.isEmpty())
            change(live.blobs, reference.blobId);
        if (!reference.posterBlobId.isEmpty())
            change(live.blobs, reference.posterBlobId);
        if (!partial.isEmpty())
            change(live.partials, partial);
        return added;
    }

    LocalMediaUse(MediaReference reference, QByteArray partial, bool writing, QString purpose, QString publicationId) :
        reference(std::move(reference)), partial(std::move(partial)), purpose(std::move(purpose)),
        publicationId(std::move(publicationId)), writing(writing)
    {
    }
    const bool writing;
};

namespace {
    // Consumer schema passed to SecureEnvelope::associatedData(); see AeadContext::schema.
    constexpr quint32 AeadContextSchema          = 1;
    constexpr quint32 ExternalSourceMagic        = 0x414b4553; // AKES
    constexpr quint16 LegacyExternalSourceFormat = 1;
    constexpr quint16 ExternalSourceFormat       = 2;
    constexpr quint32 ManagedChunkMagic          = 0x414b4d43; // AKMC
    constexpr quint16 ManagedChunkFormat         = 1;
    constexpr quint32 MaxEnvelopeOverhead        = 128 * 1024;

    std::unique_ptr<QLockFile> &profileLock()
    {
        static std::unique_ptr<QLockFile> lock;
        return lock;
    }

    QByteArray partialId(const QString &provider, const QString &source, bool opaque)
    {
        const QString prefix = opaque ? QStringLiteral("opaque-wire-v1\n") : QString();
        return QCryptographicHash::hash((prefix + provider + QLatin1Char('\n') + source).toUtf8(),
                                        QCryptographicHash::Sha256);
    }

    bool isLowerHex(QStringView name, qsizetype size)
    {
        return name.size() == size && std::all_of(name.begin(), name.end(), [](QChar ch) {
                   return (ch >= u'0' && ch <= u'9') || (ch >= u'a' && ch <= u'f');
               });
    }

    // QSaveFile can leave a named temporary file behind after process death.
    QString committedName(const QString &name)
    {
        if (name.endsWith(QLatin1String(".source")))
            return name;
        static const QRegularExpression suffix(QStringLiteral("\\.[a-zA-Z0-9]{6}$"));
        const auto                      match = suffix.match(name);
        return match.hasMatch() ? name.left(match.capturedStart()) : name;
    }

    template <typename Visitor> bool visitShards(const QString &root, int depth, const Visitor &visit)
    {
        return StorageFiles::visit(root, true, [&](const QFileInfo &entry) {
            if (depth == 0)
                return visit(entry);
            if (!isLowerHex(entry.fileName(), 2))
                return true;
            return visitShards(entry.absoluteFilePath(), depth - 1, visit);
        });
    }

    struct ManagedChunkHeader {
        quint32 chunkSize { 0 };
        quint64 plainSize { 0 };
        quint64 chunkCount { 0 };
        quint32 fullEnvelopeSize { 0 };
        qint64  dataOffset { 0 };
    };

    struct Fingerprint {
        QByteArray        blobId;
        QByteArray        checksum;
        qint64            size { 0 };
        QList<QByteArray> chunkHashes;
    };

    AeadContext legacyManagedContext(const QByteArray &blobId)
    {
        return { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media"), QString::fromLatin1(blobId.toHex()),
                 AeadContextSchema, QStringLiteral("attachment") };
    }

    AeadContext managedHeaderContext(const QByteArray &blobId)
    {
        return { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media-chunks"),
                 QString::fromLatin1(blobId.toHex()), ManagedChunkFormat, QStringLiteral("header") };
    }

    qint64 expectedChunkSize(const ManagedChunkHeader &header, quint64 index)
    {
        if (index >= header.chunkCount)
            return -1;
        const quint64 offset = index * quint64(header.chunkSize);
        const quint64 left   = header.plainSize - offset;
        return qint64(qMin<quint64>(header.chunkSize, left));
    }

    QString chunkItemId(const QByteArray &blobId, quint64 index)
    {
        return QString::fromLatin1(blobId.toHex()) + QLatin1Char(':')
            + QStringLiteral("%1").arg(qulonglong(index), 16, 16, QLatin1Char('0'));
    }

    AeadContext managedChunkContext(const QByteArray &blobId, const ManagedChunkHeader &header, quint64 index)
    {
        const auto expected = expectedChunkSize(header, index);
        return { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media-chunks"), chunkItemId(blobId, index),
                 ManagedChunkFormat,
                 QStringLiteral("attachment-chunk:%1:%2:%3:%4")
                     .arg(qulonglong(header.plainSize))
                     .arg(header.chunkSize)
                     .arg(qulonglong(header.chunkCount))
                     .arg(expected) };
    }

    // Where content lives outside encrypted storage, keyed by the content.
    AeadContext contentSourceContext(const QByteArray &blobId)
    {
        return { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media-source"),
                 QString::fromLatin1(blobId.toHex()), AeadContextSchema, QStringLiteral("external-file") };
    }

    AeadContext externalSourceContext(const QUuid &attachmentId)
    {
        return { KeyDomain::LocalMedia, QStringLiteral("anykeep-local-media-source"),
                 attachmentId.toString(QUuid::WithoutBraces), ExternalSourceFormat, QStringLiteral("external-file") };
    }

    bool inlineMediaType(const QString &type)
    {
        return type.startsWith(QLatin1String("image/")) || type.startsWith(QLatin1String("audio/"))
            || type.startsWith(QLatin1String("video/"));
    }

    QString mediaTypeForFile(const QString &fileName)
    {
        QMimeDatabase database;
        const auto    content = database.mimeTypeForFile(fileName, QMimeDatabase::MatchContent);
        const auto    suffix  = database.mimeTypeForFile(fileName, QMimeDatabase::MatchExtension);

        // For user-selected inline media, an explicit media extension is the
        // stable cross-platform hint. Content sniffers can disagree on short or
        // partially downloaded media (for example an AVI being classified as
        // TGA on Linux), which should not silently change the media block kind.
        if (inlineMediaType(suffix.name()))
            return suffix.name();
        if (!content.name().isEmpty())
            return content.name();
        return suffix.name().isEmpty() ? QStringLiteral("application/octet-stream") : suffix.name();
    }

    bool sourceRevisionMatches(const LocalMediaExternalSource &source, const QFileInfo &file)
    {
        return file.isFile() && file.size() == source.size
            && file.lastModified().toMSecsSinceEpoch() == source.modifiedMsecsSinceEpoch;
    }

    QByteArray serializeManagedHeaderDescriptor(const ManagedChunkHeader &header)
    {
        QByteArray  bytes;
        QDataStream out(&bytes, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_5_10);
        out << ManagedChunkMagic << ManagedChunkFormat << header.chunkSize << header.plainSize << header.chunkCount
            << header.fullEnvelopeSize;
        return bytes;
    }

    QByteArray serializeExternalSource(const LocalMediaExternalSource &source)
    {
        QByteArray  bytes;
        QDataStream out(&bytes, QIODevice::WriteOnly);
        out.setVersion(QDataStream::Qt_5_10);
        out << ExternalSourceMagic << ExternalSourceFormat << source.fileName << source.size
            << source.modifiedMsecsSinceEpoch << source.blobId << source.checksum << source.chunkSize
            << source.chunkHashes;
        return bytes;
    }

    bool validateExternalFingerprint(const LocalMediaExternalSource &source)
    {
        if (source.blobId.isEmpty() && source.checksum.isEmpty() && source.chunkHashes.isEmpty())
            return source.chunkSize == LocalMediaStore::ExternalChunkSize;
        if (source.blobId.size() != 32 || source.checksum.size() != 32
            || source.chunkSize != LocalMediaStore::ExternalChunkSize) {
            return false;
        }
        const qint64 expectedChunks
            = source.size == 0 ? 0 : (source.size + qint64(source.chunkSize) - 1) / qint64(source.chunkSize);
        if (source.chunkHashes.size() != expectedChunks)
            return false;
        for (const auto &hash : source.chunkHashes) {
            if (hash.size() != 32)
                return false;
        }
        return true;
    }

    bool deserializeExternalSource(const QByteArray &bytes, LocalMediaExternalSource *source,
                                   const QByteArray &contentId = {})
    {
        if (!source)
            return false;
        quint32     magic   = 0;
        quint16     version = 0;
        QDataStream in(bytes);
        in.setVersion(QDataStream::Qt_5_10);
        in >> magic >> version;
        if (magic != ExternalSourceMagic)
            return false;
        if (version == LegacyExternalSourceFormat) {
            in >> source->fileName >> source->size >> source->checksum >> source->modifiedMsecsSinceEpoch
                >> source->chunkSize >> source->chunkHashes;
            // V1 locators were keyed by content, with its identity bound to the
            // authenticated envelope context rather than repeated in the payload.
            if (contentId.size() != 32)
                return false;
            source->blobId = contentId;
        } else if (version == ExternalSourceFormat) {
            in >> source->fileName >> source->size >> source->modifiedMsecsSinceEpoch >> source->blobId
                >> source->checksum >> source->chunkSize >> source->chunkHashes;
        } else {
            return false;
        }
        if (in.status() != QDataStream::Ok || !in.atEnd() || source->fileName.isEmpty() || source->size < 0
            || !validateExternalFingerprint(*source)
            || (!contentId.isEmpty() && !source->blobId.isEmpty() && source->blobId != contentId)) {
            return false;
        }
        return true;
    }

    // QIODevice::read(maxSize) may return a short read on a sequential
    // provider. Fill the chunk or reach EOF, and never confuse an I/O error
    // with an empty file.
    bool readInputChunk(QIODevice &device, qint64 size, QByteArray *chunk, QString *error)
    {
        chunk->resize(qsizetype(size));
        qint64 total = 0;
        while (total < size) {
            const auto count = device.read(chunk->data() + total, size - total);
            if (count < 0) {
                if (error)
                    *error = device.errorString().isEmpty() ? QStringLiteral("Could not read media source")
                                                           : device.errorString();
                return false;
            }
            if (!count)
                break;
            total += count;
        }
        chunk->resize(qsizetype(total));
        return true;
    }

    bool fingerprintDevice(QIODevice &device, const QByteArray &idKey, Fingerprint *fingerprint, QString *error,
                           bool keepChunkHashes = false, const LocalMediaStore::ImportProgress &progress = {})
    {
        if (!fingerprint || idKey.isEmpty()) {
            if (error)
                *error = QStringLiteral("Invalid media fingerprint request");
            return false;
        }
        QMessageAuthenticationCode blobHash(QCryptographicHash::Sha256, idKey);
        QCryptographicHash         checksumHash(QCryptographicHash::Sha256);
        // Use QCA's accelerated provider for large files, retaining the Qt
        // implementation when this process has no SHA-256/HMAC provider.
        const bool                                      accelerated = QCA::isSupported("sha256,hmac(sha256)");
        std::unique_ptr<QCA::Hash>                      fastChecksum, fastChunk;
        std::unique_ptr<QCA::MessageAuthenticationCode> fastBlob;
        if (accelerated) {
            fastChecksum = std::make_unique<QCA::Hash>(QStringLiteral("sha256"));
            fastChunk    = std::make_unique<QCA::Hash>(QStringLiteral("sha256"));
            fastBlob     = std::make_unique<QCA::MessageAuthenticationCode>(QStringLiteral("hmac(sha256)"),
                                                                            QCA::SymmetricKey(idKey));
        }
        qint64 total = 0;
        for (;;) {
            if (progress && !progress(0)) {
                if (error)
                    *error = QStringLiteral("Media import cancelled");
                return false;
            }
            QByteArray chunk;
            if (!readInputChunk(device, LocalMediaStore::ManagedChunkSize, &chunk, error))
                return false;
            if (chunk.isEmpty())
                break;
            if (progress && !progress(chunk.size())) {
                if (error)
                    *error = QStringLiteral("Media import cancelled");
                return false;
            }
            if (total > std::numeric_limits<qint64>::max() - chunk.size()) {
                if (error)
                    *error = QStringLiteral("Media source is too large");
                return false;
            }
            total += chunk.size();
            if (accelerated) {
                fastBlob->update(chunk);
                fastChecksum->update(chunk);
                if (keepChunkHashes) {
                    fastChunk->clear();
                    fastChunk->update(chunk);
                    fingerprint->chunkHashes.append(fastChunk->final().toByteArray());
                }
            } else {
                blobHash.addData(chunk);
                checksumHash.addData(chunk);
                if (keepChunkHashes)
                    fingerprint->chunkHashes.append(QCryptographicHash::hash(chunk, QCryptographicHash::Sha256));
            }
        }
        fingerprint->blobId   = accelerated ? fastBlob->final().toByteArray() : blobHash.result();
        fingerprint->checksum = accelerated ? fastChecksum->final().toByteArray() : checksumHash.result();
        fingerprint->size     = total;
        if (error)
            error->clear();
        return true;
    }

    bool writeEnvelope(QDataStream &out, const QByteArray &envelope)
    {
        if (envelope.isEmpty() || envelope.size() > std::numeric_limits<quint32>::max())
            return false;
        out << quint32(envelope.size());
        return out.status() == QDataStream::Ok
            && out.writeRawData(envelope.constData(), envelope.size()) == envelope.size();
    }

    bool readEnvelope(QDataStream &in, quint32 maxSize, QByteArray *envelope)
    {
        if (!envelope)
            return false;
        quint32 size = 0;
        in >> size;
        if (in.status() != QDataStream::Ok || size == 0 || size > maxSize
            || size > quint32(std::numeric_limits<int>::max())) {
            return false;
        }
        envelope->resize(int(size));
        return in.readRawData(envelope->data(), int(size)) == int(size);
    }

    QString writeManagedChunkedBlob(QIODevice &plain, qint64 plainSize, QIODevice &output, const QByteArray &masterKey,
                                    const QByteArray &idKey, const QByteArray &expectedBlobId,
                                    const QByteArray &expectedChecksum, const LocalMediaStore::ImportProgress &progress = {})
    {
        if (plainSize < 0 || masterKey.size() != SecureEnvelope::MasterKeySize || idKey.isEmpty()
            || expectedBlobId.size() != 32 || expectedChecksum.size() != 32) {
            return QStringLiteral("Invalid chunked media write request");
        }

        ManagedChunkHeader header;
        header.chunkSize = quint32(LocalMediaStore::ManagedChunkSize);
        header.plainSize = quint64(plainSize);
        header.chunkCount
            = plainSize == 0 ? 0 : (quint64(plainSize) + quint64(header.chunkSize) - 1) / quint64(header.chunkSize);

        QMessageAuthenticationCode blobHash(QCryptographicHash::Sha256, idKey);
        QCryptographicHash         checksumHash(QCryptographicHash::Sha256);

        QByteArray firstEnvelope;
        if (header.chunkCount > 0) {
            const qint64     expected = expectedChunkSize(header, 0);
            QByteArray chunk;
            QString error;
            if (progress && !progress(0))
                return QStringLiteral("Media import cancelled");
            if (!readInputChunk(plain, expected, &chunk, &error) || chunk.size() != expected)
                return error.isEmpty() ? QStringLiteral("Could not read media source") : error;
            if (progress && !progress(chunk.size()))
                return QStringLiteral("Media import cancelled");
            blobHash.addData(chunk);
            checksumHash.addData(chunk);
            const auto sealed = SecureEnvelope::seal(chunk, masterKey, managedChunkContext(expectedBlobId, header, 0));
            if (!sealed)
                return sealed.error.message;
            if (sealed.value.size() > std::numeric_limits<quint32>::max())
                return QStringLiteral("Encrypted media chunk is too large");
            firstEnvelope           = sealed.value;
            header.fullEnvelopeSize = quint32(firstEnvelope.size());
        }

        const QByteArray descriptor = serializeManagedHeaderDescriptor(header);
        const auto headerEnvelope   = SecureEnvelope::seal(descriptor, masterKey, managedHeaderContext(expectedBlobId));
        if (!headerEnvelope)
            return headerEnvelope.error.message;
        if (headerEnvelope.value.size() > MaxEnvelopeOverhead)
            return QStringLiteral("Encrypted media header is unexpectedly large");

        QDataStream out(&output);
        out.setVersion(QDataStream::Qt_5_10);
        out << ManagedChunkMagic << ManagedChunkFormat << header.chunkSize << header.plainSize << header.chunkCount
            << header.fullEnvelopeSize;
        if (out.status() != QDataStream::Ok || !writeEnvelope(out, headerEnvelope.value))
            return output.errorString().isEmpty() ? QStringLiteral("Could not write media header")
                                                  : output.errorString();
        if (header.chunkCount > 0 && !writeEnvelope(out, firstEnvelope))
            return output.errorString().isEmpty() ? QStringLiteral("Could not write media chunk")
                                                  : output.errorString();

        for (quint64 index = 1; index < header.chunkCount; ++index) {
            const qint64     expected = expectedChunkSize(header, index);
            QByteArray chunk;
            QString error;
            if (progress && !progress(0))
                return QStringLiteral("Media import cancelled");
            if (!readInputChunk(plain, expected, &chunk, &error) || chunk.size() != expected)
                return error.isEmpty() ? QStringLiteral("Could not read media source") : error;
            if (progress && !progress(chunk.size()))
                return QStringLiteral("Media import cancelled");
            blobHash.addData(chunk);
            checksumHash.addData(chunk);
            const auto sealed
                = SecureEnvelope::seal(chunk, masterKey, managedChunkContext(expectedBlobId, header, index));
            if (!sealed)
                return sealed.error.message;
            if (index + 1 < header.chunkCount && sealed.value.size() != header.fullEnvelopeSize)
                return QStringLiteral("Encrypted media chunk framing is not stable");
            if (sealed.value.size() > header.fullEnvelopeSize)
                return QStringLiteral("Encrypted media tail chunk is unexpectedly large");
            if (!writeEnvelope(out, sealed.value))
                return output.errorString().isEmpty() ? QStringLiteral("Could not write media chunk")
                                                      : output.errorString();
        }

        QByteArray extra;
        QString readError;
        if (!readInputChunk(plain, 1, &extra, &readError))
            return readError;
        if (!extra.isEmpty())
            return QStringLiteral("Media source changed while it was being imported");
        if (blobHash.result() != expectedBlobId || checksumHash.result() != expectedChecksum)
            return QStringLiteral("Media source changed while it was being imported");
        if (out.status() != QDataStream::Ok)
            return output.errorString().isEmpty() ? QStringLiteral("Could not write encrypted media")
                                                  : output.errorString();
        return {};
    }

    bool readManagedHeader(QFile &file, const QByteArray &masterKey, const QByteArray &blobId,
                           ManagedChunkHeader *header, QString *error)
    {
        if (!header || !file.seek(0)) {
            if (error)
                *error = file.errorString().isEmpty() ? QStringLiteral("Could not seek encrypted media")
                                                      : file.errorString();
            return false;
        }

        quint32     magic   = 0;
        quint16     version = 0;
        QByteArray  headerEnvelope;
        QDataStream in(&file);
        in.setVersion(QDataStream::Qt_5_10);
        in >> magic >> version >> header->chunkSize >> header->plainSize >> header->chunkCount
            >> header->fullEnvelopeSize;
        if (in.status() != QDataStream::Ok || magic != ManagedChunkMagic || version != ManagedChunkFormat
            || !readEnvelope(in, MaxEnvelopeOverhead, &headerEnvelope)) {
            if (error)
                *error = QStringLiteral("Invalid chunked media header");
            return false;
        }
        header->dataOffset = file.pos();

        if (header->chunkSize != LocalMediaStore::ManagedChunkSize
            || header->plainSize > quint64(std::numeric_limits<qint64>::max())) {
            if (error)
                *error = QStringLiteral("Unsupported chunked media geometry");
            return false;
        }
        const quint64 expectedCount = header->plainSize == 0
            ? 0
            : (header->plainSize + quint64(header->chunkSize) - 1) / quint64(header->chunkSize);
        if (header->chunkCount != expectedCount || (header->chunkCount == 0 && header->fullEnvelopeSize != 0)
            || (header->chunkCount > 0
                && (header->fullEnvelopeSize == 0
                    || header->fullEnvelopeSize > header->chunkSize + MaxEnvelopeOverhead))) {
            if (error)
                *error = QStringLiteral("Invalid chunked media geometry");
            return false;
        }

        const QByteArray descriptor = serializeManagedHeaderDescriptor(*header);
        const auto       opened     = SecureEnvelope::open(headerEnvelope, masterKey, managedHeaderContext(blobId));
        if (!opened || opened.value != descriptor) {
            if (error)
                *error = opened ? QStringLiteral("Chunked media header authentication failed") : opened.error.message;
            return false;
        }

        if (header->chunkCount == 0) {
            if (file.size() != header->dataOffset) {
                if (error)
                    *error = QStringLiteral("Invalid empty chunked media container");
                return false;
            }
        } else {
            const quint64 recordSpan    = quint64(sizeof(quint32)) + header->fullEnvelopeSize;
            const quint64 prefixRecords = header->chunkCount - 1;
            if (prefixRecords > quint64(std::numeric_limits<qint64>::max() - header->dataOffset) / recordSpan) {
                if (error)
                    *error = QStringLiteral("Chunked media container is too large");
                return false;
            }
            const qint64 lastOffset = header->dataOffset + qint64(prefixRecords * recordSpan);
            if (!file.seek(lastOffset)) {
                if (error)
                    *error = QStringLiteral("Invalid chunked media tail offset");
                return false;
            }
            quint32     lastSize = 0;
            QDataStream tail(&file);
            tail.setVersion(QDataStream::Qt_5_10);
            tail >> lastSize;
            if (tail.status() != QDataStream::Ok || lastSize == 0 || lastSize > header->fullEnvelopeSize
                || lastOffset > std::numeric_limits<qint64>::max() - qint64(sizeof(quint32)) - lastSize
                || lastOffset + qint64(sizeof(quint32)) + lastSize != file.size()) {
                if (error)
                    *error = QStringLiteral("Invalid chunked media container length");
                return false;
            }
        }

        if (error)
            error->clear();
        return true;
    }

    LocalMediaDataResult readManagedChunk(QFile &file, const QByteArray &masterKey, const QByteArray &blobId,
                                          const ManagedChunkHeader &header, quint64 index)
    {
        if (index >= header.chunkCount)
            return { {}, QStringLiteral("Media chunk is out of range") };
        const quint64 recordSpan = quint64(sizeof(quint32)) + header.fullEnvelopeSize;
        if (index > quint64(std::numeric_limits<qint64>::max() - header.dataOffset) / recordSpan)
            return { {}, QStringLiteral("Media chunk offset overflow") };
        const qint64 offset = header.dataOffset + qint64(index * recordSpan);
        if (!file.seek(offset))
            return { {},
                     file.errorString().isEmpty() ? QStringLiteral("Could not seek media chunk") : file.errorString() };

        QByteArray  envelope;
        QDataStream in(&file);
        in.setVersion(QDataStream::Qt_5_10);
        if (!readEnvelope(in, header.fullEnvelopeSize, &envelope))
            return { {}, QStringLiteral("Invalid encrypted media chunk") };
        const qint64 expected = expectedChunkSize(header, index);
        if ((index + 1 < header.chunkCount || expected == header.chunkSize)
            && envelope.size() != header.fullEnvelopeSize) {
            return { {}, QStringLiteral("Invalid encrypted media chunk size") };
        }

        const auto opened = SecureEnvelope::open(envelope, masterKey, managedChunkContext(blobId, header, index));
        if (!opened)
            return { {}, opened.error.message };
        if (opened.value.size() != expected)
            return { {}, QStringLiteral("Invalid decrypted media chunk size") };
        return { opened.value, {} };
    }

    LocalMediaDataResult openLegacyManagedBlob(QFile &file, const QByteArray &masterKey, const QByteArray &blobId)
    {
        if (!file.seek(0))
            return { {}, file.errorString() };
        const auto opened = SecureEnvelope::open(file.readAll(), masterKey, legacyManagedContext(blobId));
        if (!opened)
            return { {}, opened.error.message };
        return { opened.value, {} };
    }
}

LocalMediaStore::LocalMediaStore(const QString &rootPath, const QByteArray &masterKey) :
    rootPath_(rootPath), masterKey_(masterKey)
{
}

LocalMediaStore *LocalMediaStore::instance()
{
    static LocalMediaStore store;
    return &store;
}

bool LocalMediaStore::lockProfile()
{
    if (profileLock())
        return true;
    const QDir profile(Utils::anykeepDataDir());
    if (!QDir().mkpath(profile.absolutePath()))
        return false;
    auto lock = std::make_unique<QLockFile>(profile.filePath(QStringLiteral("profile.lock")));
    lock->setStaleLockTime(0);
    if (!lock->tryLock())
        return false;
    profileLock() = std::move(lock);
    return true;
}

void LocalMediaStore::retain(MediaReference &reference)
{
    if (const auto &lease = reference.localUse_)
        retain(reference, lease->purpose, lease->publicationId);
    else
        retain(reference, QStringLiteral("read"));
}

void LocalMediaStore::retain(MediaReference &reference, const QString &purpose, const QString &publicationId)
{
    if (reference.id.isNull() && reference.blobId.isEmpty() && reference.posterBlobId.isEmpty())
        return;
    if (reference.localUse_ && reference.localUse_->purpose == purpose
        && reference.localUse_->publicationId == publicationId
        && LocalMediaUse::sameRoots(reference.localUse_->reference, reference))
        return;
    MediaReference ids;
    ids.id              = reference.id;
    ids.blobId          = reference.blobId;
    ids.posterBlobId    = reference.posterBlobId;
    ids.originalName    = reference.originalName;
    ids.portableName    = reference.portableName;
    ids.mediaType       = reference.mediaType;
    ids.remoteData      = reference.remoteData;
    ids.size            = reference.size;
    ids.checksum        = reference.checksum;
    reference.localUse_ = LocalMediaUse::acquire(std::move(ids), {}, false, purpose, publicationId);
}

std::shared_ptr<const LocalMediaUse> LocalMediaStore::beginManifestChange()
{
    return LocalMediaUse::acquire({}, {}, true);
}

void LocalMediaReachability::setOwner(const QString &owner, const QString &note, const QString &title,
                                      const QString &storageId, const QString &actionNoteId)
{
    if (inspecting_) {
        owner_        = owner;
        note_         = note;
        title_        = title;
        storageId_    = storageId;
        actionNoteId_ = actionNoteId;
    }
}

void LocalMediaReachability::recordOwner(const QString &kind, const QString &id, const QString &name,
                                         const QUuid &attachment, const MediaReference *reference)
{
    if (!inspecting_)
        return;
    QVariantMap row { { QStringLiteral("kind"), kind },
                      { QStringLiteral("identity"), id },
                      { QStringLiteral("source"), owner_ },
                      { QStringLiteral("note"), note_ },
                      { QStringLiteral("title"), title_ },
                      { QStringLiteral("name"), name },
                      { QStringLiteral("storageId"), storageId_ },
                      { QStringLiteral("actionNoteId"), actionNoteId_ },
                      { QStringLiteral("attachmentId"),
                        attachment.isNull() ? QString() : attachment.toString(QUuid::WithoutBraces) } };
    // Keep all distinct owners, including a second owner of an already marked blob.
    const auto key = QStringList { kind,   id,         owner_,        note_,
                                   title_, storageId_, actionNoteId_, attachment.toString(QUuid::WithoutBraces) }
                         .join(QChar(0));
    if (reference && reference->isValid()) {
        QString token;
        // A shared attachment can have many ownership rows. Keep one
        // descriptor per exact revision, not one per blob/locator/owner row.
        const auto candidates = mediaTokens_.values(reference->id);
        for (const auto &candidate : candidates) {
            if (ownerMedia_.value(candidate) == *reference) {
                token = candidate;
                break;
            }
        }
        if (token.isEmpty()) {
            token = QUuid::createUuid().toString(QUuid::WithoutBraces);
            mediaTokens_.insert(reference->id, token);
            ownerMedia_.insert(token, *reference);
        }
        row.insert(QStringLiteral("mediaToken"), token);
    } else if (const auto old = owners_.constFind(key); old != owners_.cend()) {
        // A bare URI observation must not discard an authenticated descriptor.
        if (old->contains(QStringLiteral("mediaToken")))
            row.insert(QStringLiteral("mediaToken"), old->value(QStringLiteral("mediaToken")));
    }
    if (!owners_.contains(key) || !name.isEmpty() || reference)
        owners_.insert(key, row);
}

QVariantList LocalMediaReachability::ownershipRows() const
{
    QVariantList rows;
    for (const auto &row : owners_)
        rows.append(row);
    return rows;
}

bool LocalMediaReachability::add(const MediaReference &reference)
{
    for (const auto &id : { reference.blobId, reference.posterBlobId }) {
        if (!id.isEmpty()) {
            if (id.size() != 32)
                return false;
            blobs_.insert(id);
            if (inspecting_)
                recordOwner(id == reference.blobId ? QStringLiteral("blob") : QStringLiteral("poster"),
                            QString::fromLatin1(id.toHex()), reference.originalName, reference.id,
                            id == reference.blobId ? &reference : nullptr);
        }
    }
    if (!reference.id.isNull()) {
        attachments_.insert(reference.id);
        if (inspecting_)
            recordOwner(QStringLiteral("attachment"), reference.id.toString(QUuid::WithoutBraces),
                        reference.originalName, reference.id, &reference);
    }
    if (!reference.remoteData.isEmpty() && (!keepPartial_ || inspecting_)
        && (!markRemote_ || !markRemote_(reference, *this)))
        keepPartial_ = true;
    return true;
}

void LocalMediaReachability::addAttachmentUris(const QString &body)
{
    static const QRegularExpression uri(
        QStringLiteral("(?:anykeep|qtnote)-media:/([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})/"),
        QRegularExpression::CaseInsensitiveOption);
    auto matches = uri.globalMatch(body);
    while (matches.hasNext()) {
        const QUuid id(matches.next().capturedView(1));
        if (!id.isNull()) {
            attachments_.insert(id);
            if (inspecting_)
                recordOwner(QStringLiteral("attachment"), id.toString(QUuid::WithoutBraces), {}, id);
        }
    }
}

void LocalMediaReachability::addPartial(const QString &provider, const QString &immutableSourceId, bool opaque,
                                        const MediaReference *reference)
{
    const auto id = partialId(provider, immutableSourceId, opaque);
    partials_.insert(id);
    if (inspecting_)
        recordOwner(QStringLiteral("partial"), QString::fromLatin1(id.toHex()),
                    reference ? reference->originalName : QString(), reference ? reference->id : QUuid(), reference);
}

QString LocalMediaStore::rootPath() const
{
    return rootPath_.isEmpty() ? Utils::anykeepDataDir() + QStringLiteral("/media") : rootPath_;
}

QString LocalMediaStore::blobPath(const QByteArray &blobId) const
{
    const auto hex  = blobId.toHex();
    const auto root = rootPath();
    return root + QLatin1Char('/') + QString::fromLatin1(hex.left(2)) + QLatin1Char('/')
        + QString::fromLatin1(hex.mid(2, 2)) + QLatin1Char('/') + QString::fromLatin1(hex) + QStringLiteral(".blob");
}

QString LocalMediaStore::externalSourcePath(const QUuid &attachmentId) const
{
    const auto id   = attachmentId.toString(QUuid::WithoutBraces);
    const auto root = rootPath();
    return root + QStringLiteral("/external/by-id/") + id.left(2) + QLatin1Char('/') + id.mid(2, 2) + QLatin1Char('/')
        + id + QStringLiteral(".source");
}

QString LocalMediaStore::contentSourcePath(const QByteArray &blobId) const
{
    const auto hex  = blobId.toHex();
    const auto root = rootPath();
    return root + QStringLiteral("/external/") + QString::fromLatin1(hex.left(2)) + QLatin1Char('/')
        + QString::fromLatin1(hex.mid(2, 2)) + QLatin1Char('/') + QString::fromLatin1(hex) + QStringLiteral(".source");
}

LocalMediaCollectionResult LocalMediaStore::collectGarbage(const MarkManifests &markManifests,
                                                           std::chrono::seconds grace, MarkRemoteMedia markRemote,
                                                           std::function<void(const QString &)> activity,
                                                           std::function<void(QVariantList)>    inspect,
                                                           const MediaInventoryRequest *inventory) const
{
    if (inventory && !inspect)
        return { 0, tr("Media inventory requires an ownership scan.") };
    const auto report = [&](const QString &text) {
        if (activity)
            activity(text);
    };
    if (!markManifests || (rootPath_.isEmpty() && !profileLock()))
        return { 0, tr("Exclusive access to the media profile is unavailable.") };
    QByteArray key;
    {
        const QMutexLocker lock(&masterKeyMutex_);
        key = masterKey_;
    }
    if (key.isEmpty() && rootPath_.isEmpty())
        key = LocalDataKeyStore::cachedMasterKey();
    if (key.size() != SecureEnvelope::MasterKeySize)
        return { 0, tr("The local media key is unavailable.") };

    const QFileInfo rootInfo(rootPath());
    const bool missingRoot = !rootInfo.exists() && !rootInfo.isSymLink();
    if (missingRoot && !inventory)
        return {};
    const QDir root(rootInfo.absoluteFilePath());
    const auto physicalRoot = rootInfo.canonicalFilePath();
    if (!missingRoot && (rootInfo.isSymLink() || !rootInfo.isDir() || physicalRoot.isEmpty()))
        return { 0, tr("The media directory is unavailable or unsafe.") };

    LocalMediaReachability marked;
    marked.inspecting_ = bool(inspect);
    marked.markRemote_         = std::move(markRemote);
    auto                 &live = LocalMediaUse::state();
    quint64               generation;
    struct ActiveReference {
        MediaReference reference;
        QString purpose;
        QString publicationId;
    };
    QList<ActiveReference> activeReferences;
    {
        const QMutexLocker lock(&live.mutex);
        if (live.writers)
            return { 0, {}, true };
        generation = live.generation;
        for (const auto *use : std::as_const(live.uses)) {
            if (!use->partial.isEmpty()) {
                marked.partials_.insert(use->partial);
                if (marked.inspecting()) {
                    marked.setOwner(QStringLiteral("live:cache"));
                    marked.recordOwner(QStringLiteral("partial"), QString::fromLatin1(use->partial.toHex()));
                }
            } else
                activeReferences.append(ActiveReference { use->reference, use->purpose, use->publicationId });
        }
    }
    for (const auto &active : std::as_const(activeReferences)) {
        if (marked.inspecting())
            marked.setOwner(QStringLiteral("live:") + active.purpose, {}, active.publicationId);
        if (!marked.add(active.reference))
            return { 0, tr("An active attachment has invalid media metadata.") };
    }
    marked.setOwner(QStringLiteral("live"));
    const auto snapshotChanged = [&] {
        const QMutexLocker lock(&live.mutex);
        return live.generation != generation || QThread::currentThread()->isInterruptionRequested();
    };
    report(tr("Reading note, draft and provider ownership manifests."));
    const auto error = markManifests(marked);
    if (snapshotChanged())
        return { 0, {}, true };
    if (!error.isEmpty())
        return { 0, error };

    if (missingRoot) {
        // A remote-only profile can have owners before the first download.
        LocalMediaCollectionResult result;
        inspect(marked.ownershipRows());
        for (auto &reference : marked.ownerMedia_)
            reference.localUse_.reset();
        result.ownerMedia = std::move(marked.ownerMedia_);
        result.interrupted = snapshotChanged() || QFileInfo::exists(rootPath());
        return result;
    }

    // A locator is also ownership information. In particular an old reference
    // can have only an attachment UUID, with its blob ID stored in the locator.
    QSet<QString> protectedPaths;
    QString       locatorError;
    const auto    readLocators = [&](const QString &directory, bool byAttachment) {
        return visitShards(directory, 2, [&](const QFileInfo &entry) {
            if (!entry.fileName().endsWith(QLatin1String(".source")))
                return true;
            const auto failLocator = [&](const QString &reason) {
                locatorError = tr("Could not read external media locator %1: %2")
                                   .arg(root.relativeFilePath(entry.absoluteFilePath()), reason);
                return false;
            };
            const auto  name         = entry.completeBaseName();
            const QUuid attachmentId = byAttachment ? QUuid(name) : QUuid();
            const auto  blobId       = byAttachment ? QByteArray() : QByteArray::fromHex(name.toLatin1());
            if (byAttachment ? attachmentId.isNull() || attachmentId.toString(QUuid::WithoutBraces) != name
                             : !isLowerHex(name, 64))
                return failLocator(tr("Invalid locator identity."));
            const auto expectedPath = byAttachment ? externalSourcePath(attachmentId) : contentSourcePath(blobId);
            if (entry.absoluteFilePath() != QFileInfo(expectedPath).absoluteFilePath() || !entry.isFile()
                || entry.isSymLink())
                return failLocator(tr("Unexpected locator path or file type."));
            QFile file(entry.absoluteFilePath());
            if (!file.open(QIODevice::ReadOnly))
                return failLocator(file.errorString());
            const auto sealed = file.readAll();
            if (file.error() != QFileDevice::NoError)
                return failLocator(file.errorString());
            const auto context = byAttachment ? externalSourceContext(attachmentId) : contentSourceContext(blobId);
            const auto opened  = SecureEnvelope::open(sealed, key, context);
            if (!opened)
                return failLocator(opened.error.message);
            LocalMediaExternalSource source;
            if (!deserializeExternalSource(opened.value, &source, blobId))
                return failLocator(tr("Invalid authenticated locator metadata."));
            if (byAttachment && marked.attachments_.contains(attachmentId) && !source.blobId.isEmpty()) {
                marked.blobs_.insert(source.blobId);
                if (marked.inspecting()) {
                    marked.setOwner(QStringLiteral("locator"), attachmentId.toString(QUuid::WithoutBraces));
                    MediaReference reference;
                    reference.id           = attachmentId;
                    reference.blobId       = source.blobId;
                    reference.size         = source.size;
                    reference.checksum     = source.checksum;
                    reference.originalName = QFileInfo(source.fileName).fileName();
                    reference.portableName
                        = Utils::portableFileName(reference.originalName, QStringLiteral("attachment"));
                    reference.mediaType
                        = QMimeDatabase().mimeTypeForFile(reference.portableName, QMimeDatabase::MatchExtension).name();
                    marked.recordOwner(QStringLiteral("blob"), QString::fromLatin1(source.blobId.toHex()),
                                       reference.originalName, attachmentId, &reference);
                }
            }

            // Even an orphan locator may protect a user file saved inside the
            // private media directory. Retain the locator in that unusual case.
            // Writers store the canonical filename when they create a
            // locator. Checking it here does not probe external volumes.
            const auto path = QDir::cleanPath(QFileInfo(source.fileName).absoluteFilePath());
            if (path.startsWith(physicalRoot + QLatin1Char('/'))
                || path.startsWith(root.absolutePath() + QLatin1Char('/'))) {
                protectedPaths.insert(path);
                protectedPaths.insert(entry.absoluteFilePath());
                if (marked.inspecting()) {
                    marked.setOwner(QStringLiteral("external"));
                    marked.recordOwner(QStringLiteral("path"), root.relativeFilePath(path));
                }
            }
            return true;
        });
    };
    const auto external     = root.filePath(QStringLiteral("external"));
    const auto byAttachment = QDir(external).filePath(QStringLiteral("by-id"));
    report(tr("Reading authenticated external media locators."));
    const bool locatorsRead = readLocators(external, false) && readLocators(byAttachment, true);
    if (snapshotChanged())
        return { 0, {}, true };
    if (!locatorsRead)
        return { 0,
                 locatorError.isEmpty() ? tr("An external media locator directory could not be scanned.")
                                        : locatorError };

    LocalMediaCollectionResult result;
    const auto cutoff = QDateTime::currentDateTimeUtc().addSecs(-qMax<qint64>(0, grace.count()));
    const auto protectedFile = [&](const QFileInfo &entry) {
        const auto path = entry.absoluteFilePath();
        return !entry.isFile() || entry.isSymLink() || protectedPaths.contains(path)
            || protectedPaths.contains(physicalRoot + QLatin1Char('/') + root.relativeFilePath(path))
            || !entry.lastModified().isValid();
    };
    const auto unlinkChecked = [&](const QFileInfo &entry) {
        const auto path = entry.absoluteFilePath();
        const QFileInfo current(path);
        if (current.isSymLink() || !current.isFile() || current.lastModified() != entry.lastModified()
            || current.size() != entry.size()
            || current.dir().canonicalPath()
                != QDir::cleanPath(physicalRoot + QLatin1Char('/') + root.relativeFilePath(current.absolutePath())))
            return true;
        std::error_code error;
        if (std::filesystem::hard_link_count(StorageFiles::nativePath(path), error) != 1 || error)
            return true;
        // Hold the fence for a single unlink. New leases and manifest writers
        // can continue immediately, and invalidate the rest of this pass.
        const QMutexLocker lock(&live.mutex);
        if (live.generation != generation || QThread::currentThread()->isInterruptionRequested()) {
            result.interrupted = true;
            return false;
        }
        if (QFile::remove(path)) {
            result.reclaimedBytes += entry.size();
            ++result.removed;
        } else
            result.error = tr("Some unused media files could not be removed.");
        return true;
    };

    if (inspect) {
        if (marked.keepPartial_) {
            marked.setOwner(QStringLiteral("remote"));
            marked.recordOwner(QStringLiteral("partial-all"), {});
        }
        inspect(marked.ownershipRows());
        if (inventory) {
            // The inventory is independent from automatic collection. Even
            // when deleting a selection, nothing else may be swept.
            const bool scanned = visitShards(root.absolutePath(), 2, [&](const QFileInfo &entry) {
                const auto name = entry.completeBaseName();
                if (entry.suffix() != QLatin1String("blob") || !isLowerHex(name, 64) || protectedFile(entry))
                    return true;
                const auto id = QByteArray::fromHex(name.toLatin1());
                if (entry.absoluteFilePath() != QFileInfo(blobPath(id)).absoluteFilePath())
                    return true;
                const bool used = marked.blobs_.contains(id);
                const bool recent = entry.lastModified() >= cutoff;
                const bool full = inventory->verifyAll || inventory->selected.contains(name);
                QFile file(entry.absoluteFilePath());
                QString reason;
                QByteArray magic;
                QString state = QStringLiteral("unchecked");
                if (!file.open(QIODevice::ReadOnly)) {
                    state = QStringLiteral("unreadable");
                    reason = file.errorString();
                } else {
                    magic = file.peek(4);
                    if (magic == "AKMC") {
                        ManagedChunkHeader header;
                        if (readManagedHeader(file, key, id, &header, &reason)) {
                            if (full) {
                                state = QStringLiteral("verified");
                                for (quint64 i = 0; i < header.chunkCount; ++i) {
                                    if (QThread::currentThread()->isInterruptionRequested())
                                        return false;
                                    const auto chunk = readManagedChunk(file, key, id, header, i);
                                    if (!chunk) {
                                        reason = chunk.error;
                                        state = QStringLiteral("damaged");
                                        break;
                                    }
                                }
                            }
                        } else {
                            state = reason.contains(QStringLiteral("authenticat"), Qt::CaseInsensitive)
                                ? QStringLiteral("authentication") : QStringLiteral("invalid");
                        }
                    } else if (magic == "QNSE") {
                        if (full || !used) {
                            if (SecureEnvelope::verify(file, key, legacyManagedContext(id), &reason))
                                state = QStringLiteral("verified");
                            else
                                state = reason.contains(QStringLiteral("authenticat"), Qt::CaseInsensitive)
                                    ? QStringLiteral("authentication") : QStringLiteral("invalid");
                        }
                    } else {
                        state = QStringLiteral("unknown");
                    }
                    if (file.error() != QFileDevice::NoError) {
                        state = QStringLiteral("unreadable");
                        reason = file.errorString();
                    }
                }
                const bool problem = state != QLatin1String("verified") && state != QLatin1String("unchecked");
                const auto format = magic == "AKMC" || magic == "QNSE" ? QString::fromLatin1(magic) : QString();
                QByteArray stamp;
                // Never authorize external paths, unknown files or I/O errors.
                // Bind consent to the actual encrypted bytes, not just a filename.
                std::error_code ec;
                if (!used && !recent && !format.isEmpty() && state != QLatin1String("unreadable")
                    && std::filesystem::hard_link_count(StorageFiles::nativePath(entry.absoluteFilePath()), ec) == 1
                    && !ec && file.seek(0)) {
                    QCryptographicHash hash(QCryptographicHash::Sha256);
                    hash.addData(QByteArray::number(entry.lastModified().toMSecsSinceEpoch()));
                    hash.addData(problem ? QByteArrayLiteral("problem") : QByteArrayLiteral("normal"));
                    while (!file.atEnd()) {
                        if (QThread::currentThread()->isInterruptionRequested())
                            return false;
                        const auto bytes = file.read(1024 * 1024);
                        if (bytes.isEmpty())
                            break;
                        hash.addData(bytes);
                    }
                    if (file.error() == QFileDevice::NoError && file.pos() == entry.size())
                        stamp = hash.result();
                }
                file.close();
                if (!stamp.isEmpty() && inventory->selected.value(name) == stamp) {
                    const auto count = result.removed;
                    if (!unlinkChecked(entry))
                        return false;
                    if (result.removed != count)
                        return true;
                }
                if (!stamp.isEmpty())
                    result.candidates.insert(name, stamp);
                result.files.append(QVariantMap {
                    { "id", name }, { "format", format }, { "bytes", entry.size() },
                    { "modified", entry.lastModified() }, { "used", used }, { "recent", recent },
                    { "problem", problem }, { "state", state }, { "reason", reason },
                    { "removable", !stamp.isEmpty() }
                });
                return true;
            });
            const bool cached = scanned && visitShards(root.filePath(QStringLiteral("partial")), 1,
                [&](const QFileInfo &folder) {
                    const auto id = folder.fileName();
                    if (!isLowerHex(id, 64) || folder.dir().dirName() != id.left(2))
                        return true;
                    qint64 bytes = 0;
                    QDateTime modified;
                    if (!StorageFiles::visit(folder.absoluteFilePath(), true, [&](const QFileInfo &entry) {
                            if (!protectedFile(entry) && MediaPartialChunkCache::isChunkName(entry.fileName())) {
                                bytes += entry.size();
                                modified = qMax(modified, entry.lastModified());
                            }
                            return true;
                        }))
                        return false;
                    if (modified.isValid())
                        result.files.append(QVariantMap {
                            { "id", QStringLiteral("partial:") + id }, { "partial", true },
                            { "used", marked.keepPartial_ || marked.partials_.contains(QByteArray::fromHex(id.toLatin1())) },
                            { "bytes", bytes }, { "modified", modified }, { "state", QStringLiteral("cache") }
                        });
                    return true;
                });
            if (!cached && result.error.isEmpty())
                result.error = tr("Some media directories could not be scanned.");
        }
        result.interrupted = snapshotChanged();
        if (!result.interrupted) {
            // The inspector is a snapshot, not a live owner. Do not pin media
            // until an explicit open/export operation obtains its own lease.
            for (auto &reference : marked.ownerMedia_)
                reference.localUse_.reset();
            result.ownerMedia = std::move(marked.ownerMedia_);
        }
        return result;
    }

    report(tr("Checking unused media: %1 live blobs, %2 attachment identities.")
               .arg(marked.blobs_.size())
               .arg(marked.attachments_.size()));
    QElapsedTimer              progressClock;
    progressClock.start();
    qsizetype  checked     = 0;
    qsizetype  failedBlobs = 0;
    QString    firstBlobError;
    const auto now          = QDateTime::currentDateTimeUtc();
    const auto graceSeconds = qMax<qint64>(0, grace.count());
    const auto remove       = [&](const QFileInfo &entry, const QByteArray &managedId = {}) {
        const auto path = entry.absoluteFilePath();
        ++checked;
        if (progressClock.elapsed() >= 1000) {
            report(tr("Checked %1 unused entries; reclaimed %2 bytes.").arg(checked).arg(result.reclaimedBytes));
            progressClock.restart();
        }
        if (protectedFile(entry))
            return true;
        if (entry.lastModified() >= cutoff) {
            const auto wait = now.msecsTo(entry.lastModified().addSecs(graceSeconds)) + 1;
            if (result.nextEligibleMs < 0 || wait < result.nextEligibleMs)
                result.nextEligibleMs = wait;
            return true;
        }
        if (!managedId.isEmpty()) {
            // Verify owned containers before deleting them. A recreated key
            // or unrelated file with a matching name must never authorize
            // deletion. Modern containers only need their small header.
            QFile      file(path);
            QString    reason;
            QByteArray magic;
            bool       authenticated = false;
            if (file.open(QIODevice::ReadOnly)) {
                magic = file.peek(4);
                ManagedChunkHeader header;
                if (magic == "AKMC") {
                    authenticated = readManagedHeader(file, key, managedId, &header, &reason);
                } else {
                    authenticated = SecureEnvelope::verify(file, key, legacyManagedContext(managedId), &reason);
                }
            } else {
                reason = file.errorString();
            }
            if (!authenticated) {
                if (QThread::currentThread()->isInterruptionRequested()) {
                    result.interrupted = true;
                    return false;
                }
                ++failedBlobs;
                const auto detail = tr("Blob %1 (%2 bytes, magic %3): %4")
                                        .arg(QString::fromLatin1(managedId.toHex()))
                                        .arg(entry.size())
                                        .arg(QString::fromLatin1(magic.toHex()), reason);
                if (firstBlobError.isEmpty())
                    firstBlobError = detail;
                if (failedBlobs <= 100)
                    report(detail);
                return true;
            }
        }

        return unlinkChecked(entry);
    };

    const auto sweepBlobs = [&](const QString &directory, const QString &extension, bool locator) {
        return visitShards(directory, 2, [&](const QFileInfo &entry) {
            const auto committed = committedName(entry.fileName());
            if (!committed.endsWith(extension))
                return true;
            const auto name = QStringView(committed).chopped(extension.size());
            if (!isLowerHex(name, 64))
                return true;
            const auto id   = QByteArray::fromHex(name.toLatin1());
            const auto path = locator ? contentSourcePath(id) : blobPath(id);
            return entry.dir().filePath(committed) != QFileInfo(path).absoluteFilePath() || marked.blobs_.contains(id)
                || remove(entry, !locator && committed == entry.fileName() ? id : QByteArray());
        });
    };
    const bool swept = sweepBlobs(root.absolutePath(), QStringLiteral(".blob"), false)
        && sweepBlobs(external, QStringLiteral(".source"), true)
        && visitShards(byAttachment, 2,
                       [&](const QFileInfo &entry) {
                           const auto committed = committedName(entry.fileName());
                           if (!committed.endsWith(QLatin1String(".source")))
                               return true;
                           const QUuid id(QStringView(committed).chopped(7));
                           return id.isNull() || marked.attachments_.contains(id)
                               || entry.dir().filePath(committed)
                               != QFileInfo(externalSourcePath(id)).absoluteFilePath()
                               || remove(entry);
                       })
        && (marked.keepPartial_
            || visitShards(root.filePath(QStringLiteral("partial")), 1, [&](const QFileInfo &entry) {
                   const auto name = entry.fileName();
                   if (!isLowerHex(name, 64) || entry.dir().dirName() != name.left(2)
                       || marked.partials_.contains(QByteArray::fromHex(name.toLatin1())))
                       return true;
                   return StorageFiles::visit(entry.absoluteFilePath(), true, [&](const QFileInfo &chunk) {
                       return !MediaPartialChunkCache::isChunkName(committedName(chunk.fileName())) || remove(chunk);
                   });
               }));
    if (QThread::currentThread()->isInterruptionRequested())
        result.interrupted = true;
    if (!swept && !result.interrupted && result.error.isEmpty())
        result.error = tr("Some media directories could not be scanned.");
    report(tr("Checked %1 unused entries; reclaimed %2 bytes.").arg(checked).arg(result.reclaimedBytes));
    if (failedBlobs) {
        if (!result.error.isEmpty())
            result.error += QLatin1Char(' ');
        result.error += tr("Could not authenticate %1 unused media blobs. %2").arg(failedBlobs).arg(firstBlobError);
    }
    return result;
}

bool LocalMediaStore::initialize(QString *error) const
{
    {
        const QMutexLocker locker(&masterKeyMutex_);
        if (!masterKey_.isEmpty()) {
            if (error)
                error->clear();
            return true;
        }
    }

    auto *application = QCoreApplication::instance();
    if (application && QThread::currentThread() != application->thread()) {
        if (error) {
            *error = QCoreApplication::translate(
                "LocalMediaStore", "The local media store must be initialized on the application thread.");
        }
        return false;
    }

    QString keyError;
    auto    key = LocalDataKeyStore::loadOrCreateMasterKey(&keyError);
    if (key.isEmpty()) {
        if (error)
            *error = keyError;
        return false;
    }

    {
        const QMutexLocker locker(&masterKeyMutex_);
        if (masterKey_.isEmpty())
            masterKey_ = std::move(key);
    }
    if (error)
        error->clear();
    return true;
}

void LocalMediaStore::initializeAsync(QObject *context, std::function<void(QString)> callback) const
{
    if (!context || !callback)
        return;
    auto deliver = [guard = QPointer<QObject>(context), callback = std::move(callback)](QString error) mutable {
        if (guard) {
            QMetaObject::invokeMethod(
                guard,
                [callback = std::move(callback), error = std::move(error)]() mutable { callback(std::move(error)); },
                Qt::QueuedConnection);
        }
    };
    {
        const QMutexLocker locker(&masterKeyMutex_);
        if (!masterKey_.isEmpty()) {
            deliver({});
            return;
        }
    }
    auto *app = QCoreApplication::instance();
    if (app && QThread::currentThread() != app->thread()) {
        deliver(QCoreApplication::translate("LocalMediaStore",
                                            "The local media store must be initialized on the application thread."));
        return;
    }
    LocalDataKeyStore::loadOrCreateMasterKeyAsync(
        context, [this, deliver = std::move(deliver)](QByteArray key, QString error) mutable {
            if (key.size() == LocalDataKeyStore::MasterKeySize) {
                const QMutexLocker locker(&masterKeyMutex_);
                if (masterKey_.isEmpty())
                    masterKey_ = std::move(key);
                else if (masterKey_ != key)
                    error = QStringLiteral("The local media key changed during initialization");
            } else if (error.isEmpty()) {
                error = QStringLiteral("Could not resolve the local media master key");
            }
            deliver(std::move(error));
        });
}

QByteArray LocalMediaStore::masterKey(QString *error) const
{
    {
        const QMutexLocker locker(&masterKeyMutex_);
        if (!masterKey_.isEmpty()) {
            if (error)
                error->clear();
            return masterKey_;
        }
    }

    if (!initialize(error))
        return {};

    const QMutexLocker locker(&masterKeyMutex_);
    return masterKey_;
}

std::shared_ptr<MediaPartialChunkCache> LocalMediaStore::partialMediaCache(const QString &provider,
                                                                           const QString &immutableSourceId,
                                                                           qint64 plainSize, QString *error) const
{
    if (provider.isEmpty() || immutableSourceId.isEmpty() || plainSize <= 0) {
        if (error)
            *error = QStringLiteral("Invalid immutable partial-media source");
        return {};
    }
    // Do not use source paths or ETags as directory names. The digest also
    // binds the cache to the remote revision, without exposing note names.
    const auto    id         = partialId(provider, immutableSourceId, false);
    const auto    sourceHash = id.toHex();
    const QString directory  = rootPath() + QStringLiteral("/partial/") + QString::fromLatin1(sourceHash.left(2))
        + QLatin1Char('/') + QString::fromLatin1(sourceHash);
    const auto key = masterKey(error);
    if (key.size() != SecureEnvelope::MasterKeySize)
        return {};
    auto lease = LocalMediaUse::acquire({}, id);
    auto cache
        = std::make_shared<MediaPartialChunkCache>(MediaPartialChunkCache::Format::LocallySealed, directory,
                                                   QString::fromLatin1(sourceHash), plainSize, ManagedChunkSize, key);
    cache->localUse_ = std::move(lease);
    return cache->isValid() ? cache : std::shared_ptr<MediaPartialChunkCache> {};
}

std::shared_ptr<MediaPartialChunkCache>
LocalMediaStore::opaqueMediaCache(const QString &provider, const QString &immutableSourceId, QString *error) const
{
    if (provider.isEmpty() || immutableSourceId.isEmpty()) {
        if (error)
            *error = QStringLiteral("Invalid immutable opaque-media source");
        return {};
    }
    // Domain-separate already authenticated remote wire records from locally
    // sealed plaintext records, even if a provider reuses the same source ID.
    const auto    id        = partialId(provider, immutableSourceId, true);
    const auto    digest    = id.toHex();
    const QString directory = rootPath() + QStringLiteral("/partial/") + QString::fromLatin1(digest.left(2))
        + QLatin1Char('/') + QString::fromLatin1(digest);
    auto lease = LocalMediaUse::acquire({}, id);
    auto cache = std::make_shared<MediaPartialChunkCache>(MediaPartialChunkCache::Format::VerifiedOpaque, directory);
    cache->localUse_ = std::move(lease);
    if (!cache->isValid() && error)
        *error = QStringLiteral("Cannot initialize opaque partial-media cache");
    else if (error)
        error->clear();
    return cache->isValid() ? cache : std::shared_ptr<MediaPartialChunkCache> {};
}

LocalMediaResult LocalMediaStore::importFile(const QString &fileName, const QUuid &attachmentId,
                                             const ImportProgress &progress)
{
    const QFileInfo before(fileName);
    if (!before.isFile())
        return { {}, QStringLiteral("The selected media source is not a regular file") };
    const QString path = before.absoluteFilePath();
    const auto open = [before, path]() -> std::unique_ptr<QIODevice> {
        const QFileInfo current(path);
        if (!current.isFile() || current.size() != before.size() || current.lastModified() != before.lastModified())
            return {};
        auto file = std::make_unique<QFile>(path);
        return file->open(QIODevice::ReadOnly) ? std::move(file) : nullptr;
    };
    auto result = importSource(open, before.fileName(), mediaTypeForFile(path), before.size(), attachmentId, progress);
    const QFileInfo after(path);
    if (result && (after.size() != before.size() || after.lastModified() != before.lastModified()))
        return { {}, QStringLiteral("The selected media source changed while it was being imported") };
    return result;
}

LocalMediaResult LocalMediaStore::importSource(const InputFactory &open, const QString &originalName,
                                               const QString &mediaType, qint64 expectedSize,
                                               const QUuid &attachmentId, const ImportProgress &progress)
{
    if (!open || (progress && !progress(0)))
        return { {}, QStringLiteral("Media import cancelled") };
    QString keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, keyError };
    const auto idKey = SecureEnvelope::deriveKey(key, KeyDomain::LocalMedia);
    auto input = open();
    if (!input || !input->isReadable())
        return { {}, QStringLiteral("Could not open media source") };
    Fingerprint fingerprint;
    QString error;
    if (!fingerprintDevice(*input, idKey, &fingerprint, &error, false, progress))
        return { {}, error };
    input.reset();
    if (expectedSize >= 0 && fingerprint.size != expectedSize)
        return { {}, QStringLiteral("The media source size changed while it was being imported") };

    MediaReference reference;
    reference.id = attachmentId.isNull() ? QUuid::createUuid() : attachmentId;
    reference.blobId = fingerprint.blobId;
    reference.originalName = QFileInfo(originalName).fileName();
    reference.portableName = Utils::portableFileName(reference.originalName, QStringLiteral("attachment"));
    reference.mediaType = mediaType;
    reference.size = fingerprint.size;
    reference.checksum = fingerprint.checksum;
    retain(reference, QStringLiteral("import"));
    if (progress && !progress(0))
        return { {}, QStringLiteral("Media import cancelled") };
    const auto path = blobPath(reference.blobId);
    if (!QFileInfo::exists(path)) {
        input = open();
        if (!input || !input->isReadable())
            return { {}, QStringLiteral("Could not reopen media source") };
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return { {}, QStringLiteral("Failed to create local media directory") };
        QSaveFile output(path);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly))
            return { {}, output.errorString() };
        output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        error = writeManagedChunkedBlob(*input, fingerprint.size, output, key, idKey,
                                        fingerprint.blobId, fingerprint.checksum, progress);
        if (!error.isEmpty())
            return { {}, error };
        if (progress && !progress(0))
            return { {}, QStringLiteral("Media import cancelled") };
        if (!output.commit())
            return { {}, output.errorString() };
    }
    return { reference, {} };
}

LocalMediaResult LocalMediaStore::referenceFile(const QString &fileName, const QUuid &attachmentId)
{
    const auto      change = beginManifestChange();
    const QFileInfo file(fileName);
    if (!file.isFile())
        return { {}, QStringLiteral("The selected media source is not a regular file") };

    MediaReference reference;
    reference.id           = attachmentId.isNull() ? QUuid::createUuid() : attachmentId;
    reference.originalName = file.fileName();
    reference.portableName = Utils::portableFileName(reference.originalName, QStringLiteral("attachment"));
    reference.mediaType    = mediaTypeForFile(file.absoluteFilePath());
    reference.size         = file.size();
    retain(reference, QStringLiteral("import"));

    LocalMediaExternalSource source;
    source.fileName = file.canonicalFilePath().isEmpty() ? file.absoluteFilePath() : file.canonicalFilePath();
    source.size     = file.size();
    source.modifiedMsecsSinceEpoch = file.lastModified().toMSecsSinceEpoch();
    source.chunkSize               = quint32(ExternalChunkSize);
    if (const QString sourceError = writeExternalSource(reference.id, source); !sourceError.isEmpty())
        return { {}, sourceError };
    return { reference, {} };
}

LocalMediaResult LocalMediaStore::fingerprintExternalFile(const MediaReference &reference)
{
    auto held = reference;
    retain(held);
    if (const auto managed = managedReference(reference); managed)
        return managed;
    if (!reference.isValid())
        return { {}, QStringLiteral("Invalid media reference") };
    auto loaded = loadExternalSource(reference);
    if (!loaded)
        return { {}, loaded.error };

    auto      source = loaded.value;
    QFileInfo before(source.fileName);
    if (!before.isFile())
        return { {}, QStringLiteral("The external media source is no longer available") };

    // A changed source revision invalidates cached hashes. Re-fingerprint the
    // current file rather than trusting hashes computed for an older revision.
    const bool sameRevision      = sourceRevisionMatches(source, before);
    const auto enrichedReference = [&reference, sameRevision](const LocalMediaExternalSource &current) {
        auto       enriched    = reference;
        const bool sameContent = reference.hasContentFingerprint()
            ? reference.blobId == current.blobId && reference.checksum == current.checksum
            : sameRevision;
        if (!sameContent) {
            enriched.posterFrameMs = -1;
            enriched.videoThumbnailJpeg.clear();
            enriched.posterBlobId.clear();
        }
        enriched.size     = current.size;
        enriched.blobId   = current.blobId;
        enriched.checksum = current.checksum;
        retain(enriched);
        return enriched;
    };
    if (sameRevision && source.hasFingerprint())
        return { enrichedReference(source), {} };

    QFile file(before.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return { {}, file.errorString() };

    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, keyError };
    const auto idKey = SecureEnvelope::deriveKey(key, KeyDomain::LocalMedia);

    Fingerprint fingerprint;
    QString     fingerprintError;
    if (!fingerprintDevice(file, idKey, &fingerprint, &fingerprintError, true))
        return { {}, fingerprintError };
    const QFileInfo after(before.absoluteFilePath());
    if (fingerprint.size != before.size() || after.size() != before.size()
        || after.lastModified() != before.lastModified()) {
        return { {}, QStringLiteral("The external media source changed while it was being fingerprinted") };
    }

    source.fileName = after.canonicalFilePath().isEmpty() ? after.absoluteFilePath() : after.canonicalFilePath();
    source.size     = fingerprint.size;
    source.modifiedMsecsSinceEpoch = after.lastModified().toMSecsSinceEpoch();
    source.blobId                  = fingerprint.blobId;
    source.checksum                = fingerprint.checksum;
    source.chunkSize               = quint32(ExternalChunkSize);
    source.chunkHashes             = std::move(fingerprint.chunkHashes);
    const auto enriched            = enrichedReference(source);
    if (const QString sourceError = writeExternalSource(reference.id, source); !sourceError.isEmpty())
        return { {}, sourceError };

    return { enriched, {} };
}

LocalMediaResult LocalMediaStore::importData(const QByteArray &plain, const QString &originalName,
                                             const QString &mediaType, const QUuid &attachmentId)
{
    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, keyError };
    const auto     idKey    = SecureEnvelope::deriveKey(key, KeyDomain::LocalMedia);
    const auto     blobId   = QMessageAuthenticationCode::hash(plain, idKey, QCryptographicHash::Sha256);
    const auto     checksum = QCryptographicHash::hash(plain, QCryptographicHash::Sha256);
    MediaReference reference;
    reference.id           = attachmentId.isNull() ? QUuid::createUuid() : attachmentId;
    reference.blobId       = blobId;
    reference.originalName = QFileInfo(originalName).fileName();
    reference.portableName = Utils::portableFileName(reference.originalName, QStringLiteral("attachment"));
    reference.mediaType    = mediaType;
    reference.size         = plain.size();
    reference.checksum     = checksum;
    retain(reference, QStringLiteral("import"));
    const auto path = blobPath(blobId);
    if (!QFileInfo::exists(path)) {
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return { {}, QStringLiteral("Failed to create local media directory") };
        QBuffer input;
        input.setData(plain);
        if (!input.open(QIODevice::ReadOnly))
            return { {}, input.errorString() };
        QSaveFile output(path);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly))
            return { {}, output.errorString() };
        output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const QString writeError = writeManagedChunkedBlob(input, plain.size(), output, key, idKey, blobId, checksum);
        if (!writeError.isEmpty())
            return { {}, writeError };
        if (!output.commit())
            return { {}, output.errorString() };
    }

    return { reference, {} };
}

namespace {
    QString writeSealedSource(const QString &path, const QByteArray &key, const AeadContext &context,
                              const LocalMediaExternalSource &source)
    {
        const auto sealed = SecureEnvelope::seal(serializeExternalSource(source), key, context);
        if (!sealed)
            return sealed.error.message;
        if (!QDir().mkpath(QFileInfo(path).absolutePath()))
            return QStringLiteral("Failed to create local media source directory");
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly))
            return file.errorString();
        file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (file.write(sealed.value) != sealed.value.size() || !file.commit())
            return file.errorString();
        return {};
    }
} // namespace

QString LocalMediaStore::writeExternalSource(const QUuid &attachmentId, const LocalMediaExternalSource &source) const
{
    const auto change = beginManifestChange();
    if (attachmentId.isNull())
        return QStringLiteral("Invalid external media attachment id");
    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return keyError;
    return writeSealedSource(externalSourcePath(attachmentId), key, externalSourceContext(attachmentId), source);
}

QString LocalMediaStore::writeContentSource(const QByteArray &blobId, const LocalMediaExternalSource &source) const
{
    const auto change = beginManifestChange();
    if (blobId.isEmpty())
        return QStringLiteral("Invalid media content id");
    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return keyError;
    return writeSealedSource(contentSourcePath(blobId), key, contentSourceContext(blobId), source);
}

LocalMediaResult LocalMediaStore::copyIntoStore(const MediaReference &reference)
{
    auto held = reference;
    retain(held);
    if (const auto managed = managedReference(reference); managed)
        return managed;
    const auto source = externalSource(reference);
    if (!source)
        return { {}, source.error };
    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, keyError };
    QFile plain(source.value.fileName);
    if (!plain.open(QIODevice::ReadOnly))
        return { {}, plain.errorString() };
    Fingerprint fingerprint;
    QString     fingerprintError;
    if (!fingerprintDevice(plain, SecureEnvelope::deriveKey(key, KeyDomain::LocalMedia), &fingerprint,
                           &fingerprintError, true))
        return { {}, fingerprintError };
    plain.close();
    if (!sourceRevisionMatches(source.value, QFileInfo(source.value.fileName)))
        return { {}, QStringLiteral("The external media source changed while it was being imported") };
    const auto copied = importFile(source.value.fileName, reference.id);
    if (!copied)
        return copied;
    // Recheck the pinned locator after import; a concurrent external edit
    // must not silently replace the attachment described by the note.
    const auto unchanged = externalSource(reference);
    if (!unchanged || copied.value.checksum != fingerprint.checksum
        || (source.value.hasFingerprint() && source.value.checksum != copied.value.checksum))
        return { {}, QStringLiteral("The external media source changed while it was being imported") };
    // Cache the content identity behind the encrypted attachment locator. Old
    // un-fingerprinted note/history references now resolve to the managed blob
    // without rewriting the document, draft or publication transaction.
    auto locator        = source.value;
    locator.blobId      = fingerprint.blobId;
    locator.checksum    = fingerprint.checksum;
    locator.chunkSize   = quint32(ExternalChunkSize);
    locator.chunkHashes = std::move(fingerprint.chunkHashes);
    if (const auto error = writeExternalSource(reference.id, locator); !error.isEmpty())
        return { {}, error };
    auto enriched     = reference;
    enriched.blobId   = copied.value.blobId;
    enriched.checksum = copied.value.checksum;
    enriched.size     = copied.value.size;
    retain(enriched);
    return { enriched, {} };
}

LocalMediaResult LocalMediaStore::managedReference(const MediaReference &reference) const
{
    if (!reference.isValid())
        return { {}, QStringLiteral("Invalid media reference") };
    auto enriched = reference;
    retain(enriched);
    if (!reference.blobId.isEmpty() && containsManagedBlob(reference.blobId))
        return { enriched, {} };
    if (!hasExternalSource(reference))
        return { {}, QStringLiteral("The media is not in encrypted storage") };
    const auto source = loadExternalSource(reference);
    if (!source || source.value.size != reference.size || !source.value.hasFingerprint()
        || !containsManagedBlob(source.value.blobId)
        || (!reference.blobId.isEmpty() && reference.blobId != source.value.blobId)
        || (!reference.checksum.isEmpty() && reference.checksum != source.value.checksum))
        return { {}, QStringLiteral("The media is not in encrypted storage") };
    enriched.blobId   = source.value.blobId;
    enriched.checksum = source.value.checksum;
    retain(enriched);
    return { enriched, {} };
}

LocalMediaResult LocalMediaStore::moveToFile(const MediaReference &unresolved, const QString &fileName)
{
    const auto change  = beginManifestChange();
    const auto managed = managedReference(unresolved);
    if (!managed)
        return { {}, QStringLiteral("The media is not in encrypted storage") };
    const auto &reference = managed.value;
    QString     keyError;
    const auto  key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, keyError };

    QSaveFile output(fileName);
    output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly))
        return { {}, output.errorString() };
    qint64 totalSize = -1;
    for (qint64 offset = 0; totalSize < 0 || offset < totalSize;) {
        const auto range = readManagedRange(reference, offset, ManagedChunkSize);
        if (!range)
            return { {}, range.error };
        totalSize = range.totalSize;
        if (range.value.isEmpty() && offset < totalSize)
            return { {}, QStringLiteral("The encrypted media ended unexpectedly") };
        if (output.write(range.value) != range.value.size())
            return { {}, output.errorString() };
        offset += range.value.size();
    }
    if (!output.commit())
        return { {}, output.errorString() };

    // Fingerprint what is on disk: it must be the same content, and the
    // chunk hashes let later reads verify the file.
    QFile written(fileName);
    if (!written.open(QIODevice::ReadOnly))
        return { {}, written.errorString() };
    Fingerprint fingerprint;
    QString     fingerprintError;
    if (!fingerprintDevice(written, SecureEnvelope::deriveKey(key, KeyDomain::LocalMedia), &fingerprint,
                           &fingerprintError, true))
        return { {}, fingerprintError };
    if (fingerprint.blobId != reference.blobId
        || (!reference.checksum.isEmpty() && fingerprint.checksum != reference.checksum))
        return { {}, QStringLiteral("The saved file does not match the encrypted media") };

    const QFileInfo          info(fileName);
    LocalMediaExternalSource source;
    source.fileName = info.canonicalFilePath().isEmpty() ? info.absoluteFilePath() : info.canonicalFilePath();
    source.size     = fingerprint.size;
    source.modifiedMsecsSinceEpoch = info.lastModified().toMSecsSinceEpoch();
    source.blobId                  = fingerprint.blobId;
    source.checksum                = fingerprint.checksum;
    source.chunkSize               = quint32(ExternalChunkSize);
    source.chunkHashes             = std::move(fingerprint.chunkHashes);
    if (const QString sourceError = writeContentSource(reference.blobId, source); !sourceError.isEmpty())
        return { {}, sourceError };
    if (hasExternalSource(unresolved)) {
        if (const auto error = writeExternalSource(reference.id, source); !error.isEmpty())
            return { {}, error };
    }

    if (!QFile::remove(blobPath(reference.blobId)))
        return { {}, QStringLiteral("The file was saved, but its encrypted copy could not be removed") };
    return { reference, {} };
}

LocalMediaExternalSourceResult LocalMediaStore::loadExternalSource(const MediaReference &reference) const
{
    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, keyError };

    if (!reference.id.isNull()) {
        QFile file(externalSourcePath(reference.id));
        if (file.open(QIODevice::ReadOnly)) {
            const auto opened = SecureEnvelope::open(file.readAll(), key, externalSourceContext(reference.id));
            if (!opened)
                return { {}, opened.error.message };
            LocalMediaExternalSource source;
            if (!deserializeExternalSource(opened.value, &source))
                return { {}, QStringLiteral("Invalid external media source metadata") };
            return { source, {} };
        }
    }

    // Otherwise the content itself may live outside encrypted storage, e.g.
    // after moveToFile(), for every reference to it.
    if (reference.blobId.isEmpty())
        return { {}, QStringLiteral("External media source metadata is unavailable") };
    QFile content(contentSourcePath(reference.blobId));
    if (!content.open(QIODevice::ReadOnly))
        return { {}, content.errorString() };
    const auto opened = SecureEnvelope::open(content.readAll(), key, contentSourceContext(reference.blobId));
    if (!opened)
        return { {}, opened.error.message };
    LocalMediaExternalSource source;
    if (!deserializeExternalSource(opened.value, &source, reference.blobId))
        return { {}, QStringLiteral("Invalid external media source metadata") };
    if (source.blobId.isEmpty())
        source.blobId = reference.blobId;
    return { source, {} };
}

LocalMediaExternalSourceResult LocalMediaStore::externalSource(const MediaReference &reference) const
{
    if (!reference.isValid() || reference.size < 0)
        return { {}, QStringLiteral("Invalid media reference") };
    auto held = reference;
    retain(held);
    auto source = loadExternalSource(reference);
    if (!source)
        return source;
    if (source.value.size != reference.size)
        return { {}, QStringLiteral("External media source does not match its reference") };
    if (!reference.blobId.isEmpty() && !source.value.blobId.isEmpty() && source.value.blobId != reference.blobId)
        return { {}, QStringLiteral("External media source identity does not match its reference") };
    if (!reference.checksum.isEmpty() && !source.value.checksum.isEmpty()
        && source.value.checksum != reference.checksum) {
        return { {}, QStringLiteral("External media source checksum does not match its reference") };
    }

    const QFileInfo file(source.value.fileName);
    if (!file.isFile())
        return { {}, QStringLiteral("The external media source is no longer available") };
    if (!sourceRevisionMatches(source.value, file))
        return { {}, QStringLiteral("The external media source changed since it was linked") };
    return source;
}

bool LocalMediaStore::isChunkedManagedBlob(const QByteArray &blobId) const
{
    QFile file(blobPath(blobId));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    quint32     magic = 0;
    QDataStream in(&file);
    in.setVersion(QDataStream::Qt_5_10);
    in >> magic;
    return in.status() == QDataStream::Ok && magic == ManagedChunkMagic;
}

LocalMediaRangeResult LocalMediaStore::readManagedRange(const QByteArray &blobId, qint64 offset, qint64 maxSize) const
{
    MediaReference reference;
    reference.blobId = blobId;
    return readManagedRange(reference, offset, maxSize);
}

LocalMediaRangeResult LocalMediaStore::readManagedRange(const MediaReference &reference, qint64 offset,
                                                        qint64 maxSize) const
{
    auto held = reference;
    retain(held);
    return readManagedRangeImpl(reference.blobId, offset, maxSize);
}

LocalMediaRangeResult LocalMediaStore::readManagedRangeImpl(const QByteArray &blobId, qint64 offset,
                                                            qint64 maxSize) const
{
    if (blobId.isEmpty() || offset < 0 || maxSize < 0)
        return { {}, -1, QStringLiteral("Invalid managed media range") };
    QString    keyError;
    const auto key = masterKey(&keyError);
    if (key.isEmpty())
        return { {}, -1, keyError };

    QFile file(blobPath(blobId));
    if (!file.open(QIODevice::ReadOnly))
        return { {}, -1, file.errorString() };

    quint32     magic = 0;
    QDataStream probe(&file);
    probe.setVersion(QDataStream::Qt_5_10);
    probe >> magic;
    if (probe.status() != QDataStream::Ok)
        return { {}, -1, QStringLiteral("Invalid encrypted media blob") };

    if (magic != ManagedChunkMagic) {
        const auto legacy = openLegacyManagedBlob(file, key, blobId);
        if (!legacy)
            return { {}, -1, legacy.error };
        if (offset > legacy.value.size())
            return { {}, legacy.value.size(), QStringLiteral("Managed media range is out of bounds") };
        const qint64 count = qMin(maxSize, qint64(legacy.value.size()) - offset);
        return { legacy.value.mid(qsizetype(offset), qsizetype(count)), legacy.value.size(), {} };
    }

    ManagedChunkHeader header;
    QString            headerError;
    if (!readManagedHeader(file, key, blobId, &header, &headerError))
        return { {}, -1, headerError };
    const qint64 totalSize = qint64(header.plainSize);
    if (offset > totalSize)
        return { {}, totalSize, QStringLiteral("Managed media range is out of bounds") };
    const qint64 count = qMin(maxSize, totalSize - offset);
    if (count == 0)
        return { {}, totalSize, {} };
    if (count > qint64(std::numeric_limits<qsizetype>::max()))
        return { {}, totalSize, QStringLiteral("Managed media range is too large to materialize") };

    QByteArray result;
    result.reserve(qsizetype(count));
    qint64 cursor    = offset;
    qint64 remaining = count;
    while (remaining > 0) {
        const quint64 chunkIndex = quint64(cursor) / header.chunkSize;
        const auto    chunk      = readManagedChunk(file, key, blobId, header, chunkIndex);
        if (!chunk)
            return { {}, totalSize, chunk.error };
        const qint64 chunkStart  = qint64(chunkIndex * quint64(header.chunkSize));
        const qint64 chunkOffset = cursor - chunkStart;
        const qint64 copySize    = qMin(remaining, qint64(chunk.value.size()) - chunkOffset);
        if (copySize <= 0)
            return { {}, totalSize, QStringLiteral("Invalid decrypted media range") };
        result.append(chunk.value.constData() + chunkOffset, qsizetype(copySize));
        cursor += copySize;
        remaining -= copySize;
    }
    return { result, totalSize, {} };
}

bool LocalMediaStore::hasExternalSource(const MediaReference &reference) const
{
    if (!reference.id.isNull() && QFileInfo::exists(externalSourcePath(reference.id)))
        return true;
    return !reference.blobId.isEmpty() && QFileInfo::exists(contentSourcePath(reference.blobId));
}

void LocalMediaStore::registerCachedMediaFactory(const QString &provider, QObject *owner, CachedMediaFactory factory)
{
    if (provider.isEmpty() || !owner || !factory)
        return;
    auto &registry = cachedMediaFactoryRegistry();
    {
        const QMutexLocker lock(&registry.mutex);
        const auto previous = registry.factories.constFind(provider);
        const bool alreadyConnected = previous != registry.factories.cend() && previous->owner == owner;
        registry.factories.insert(provider, { owner, std::move(factory) });
        if (alreadyConnected)
            return;
    }
    QObject::connect(owner, &QObject::destroyed, [provider, owner] {
        auto &registry = cachedMediaFactoryRegistry();
        const QMutexLocker lock(&registry.mutex);
        const auto found = registry.factories.find(provider);
        if (found != registry.factories.end() && found->owner == owner)
            registry.factories.erase(found);
    });
}

std::unique_ptr<MediaSource> LocalMediaStore::cachedMediaSource(const MediaReference &reference)
{
    if (reference.remoteData.isEmpty())
        return {};
    QList<CachedMediaFactory> factories;
    {
        auto &registry = cachedMediaFactoryRegistry();
        const QMutexLocker lock(&registry.mutex);
        for (const auto &entry : registry.factories)
            factories.append(entry.factory);
    }
    for (const auto &factory : factories) {
        auto source = factory(reference);
        if (!source)
            continue;
        QString error;
        if (source->open(&error) && source->size() == reference.size) {
            source->close();
            return source;
        }
    }
    return {};
}

LocalMediaDataResult LocalMediaStore::data(const MediaReference &reference, qint64 maxBytes) const
{
    auto held = reference;
    retain(held);
    if (const auto managed = managedReference(reference); managed)
        return data(managed.value.blobId, maxBytes);

    const auto source = externalSource(reference);
    if (!source) {
        if (!reference.remoteData.isEmpty())
            return completeCachedMediaData(reference, maxBytes);
        return { {}, source.error };
    }
    if (source.value.size > maxBytes || source.value.size > qint64(std::numeric_limits<qsizetype>::max()))
        return { {}, QStringLiteral("The external media source is too large to materialize in memory") };

    QFile file(source.value.fileName);
    if (!file.open(QIODevice::ReadOnly))
        return { {}, file.errorString() };
    QByteArray result;
    result.reserve(qsizetype(source.value.size));
    QCryptographicHash checksum(QCryptographicHash::Sha256);
    qsizetype          index = 0;
    qint64             total = 0;
    while (total < source.value.size) {
        const qint64     expected = qMin<qint64>(ExternalChunkSize, source.value.size - total);
        const QByteArray chunk    = file.read(expected);
        if (chunk.size() != expected)
            return { {},
                     file.errorString().isEmpty() ? QStringLiteral("Could not read external media source")
                                                  : file.errorString() };
        if (source.value.hasFingerprint()
            && QCryptographicHash::hash(chunk, QCryptographicHash::Sha256) != source.value.chunkHashes.at(index)) {
            return { {}, QStringLiteral("The external media source changed since it was fingerprinted") };
        }
        checksum.addData(chunk);
        result.append(chunk);
        total += chunk.size();
        ++index;
    }
    const QFileInfo after(source.value.fileName);
    if (!sourceRevisionMatches(source.value, after))
        return { {}, QStringLiteral("The external media source changed while it was being read") };
    if (source.value.hasFingerprint() && checksum.result() != source.value.checksum)
        return { {}, QStringLiteral("The external media source failed its integrity check") };
    return { result, {} };
}

LocalMediaDataResult LocalMediaStore::data(const QByteArray &blobId, qint64 maxBytes) const
{
    MediaReference held;
    held.blobId = blobId;
    retain(held);
    QFile managed(blobPath(blobId));
    if (managed.exists()) {
        if (isChunkedManagedBlob(blobId)) {
            const auto probe = readManagedRangeImpl(blobId, 0, 0);
            if (!probe)
                return { {}, probe.error };
            if (probe.totalSize > maxBytes || probe.totalSize > qint64(std::numeric_limits<qsizetype>::max()))
                return { {}, QStringLiteral("The local media source is too large to materialize in memory") };
            const auto all = readManagedRangeImpl(blobId, 0, probe.totalSize);
            return all ? LocalMediaDataResult { all.value, {} } : LocalMediaDataResult { {}, all.error };
        }

        QString    keyError;
        const auto key = masterKey(&keyError);
        if (key.isEmpty())
            return { {}, keyError };
        if (!managed.open(QIODevice::ReadOnly))
            return { {}, managed.errorString() };
        // The legacy envelope is materialized as a whole; check its encrypted
        // size before reading (conservatively includes the envelope overhead).
        if (managed.size() > maxBytes)
            return { {}, QStringLiteral("The media source exceeds the requested size limit") };
        auto loaded = openLegacyManagedBlob(managed, key, blobId);
        if (loaded && loaded.value.size() > maxBytes)
            return { {}, QStringLiteral("The media source exceeds the requested size limit") };
        return loaded;
    }

    // Legacy external sources were content-addressed. New lazy external sources
    // require the MediaReference overload because their attachment id is the
    // local locator key before a blob id exists.
    MediaReference legacyReference;
    legacyReference.id           = QUuid::createUuid();
    legacyReference.blobId       = blobId;
    legacyReference.portableName = QStringLiteral("legacy-external");
    auto source                  = loadExternalSource(legacyReference);
    if (!source)
        return { {}, source.error };
    legacyReference.size     = source.value.size;
    legacyReference.checksum = source.value.checksum;
    return data(legacyReference, maxBytes);
}

bool LocalMediaStore::containsManagedBlob(const QByteArray &blobId) const
{
    return !blobId.isEmpty() && QFileInfo::exists(blobPath(blobId));
}

bool LocalMediaStore::contains(const MediaReference &reference) const
{
    if (managedReference(reference))
        return true;
    return bool(externalSource(reference));
}

bool LocalMediaStore::containsManagedMedia(const MediaReference &reference) const
{
    if (!reference.isValid())
        return false;
    if (!reference.blobId.isEmpty() && containsManagedBlob(reference.blobId))
        return true;
    {
        QMutexLocker lock(&masterKeyMutex_);
        if (masterKey_.isEmpty())
            return false;
    }
    return bool(managedReference(reference));
}

bool LocalMediaStore::contains(const QByteArray &blobId) const
{
    if (containsManagedBlob(blobId))
        return true;
    if (blobId.isEmpty())
        return false;
    MediaReference legacyReference;
    legacyReference.id           = QUuid::createUuid();
    legacyReference.blobId       = blobId;
    legacyReference.portableName = QStringLiteral("legacy-external");
    const auto source            = loadExternalSource(legacyReference);
    return source && QFileInfo(source.value.fileName).isFile()
        && QFileInfo(source.value.fileName).size() == source.value.size;
}

} // namespace AnyKeep
