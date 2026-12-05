#include "mediasource.h"

#include "localmediastore.h"
#include "mediareference.h"
#include "mediapartialchunkcache.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>

#include <cstring>
#include <utility>

namespace AnyKeep {
namespace {

    class LocalManagedMediaSource final : public MediaSource {
    public:
        LocalManagedMediaSource(MediaReference reference, LocalMediaStore *store) :
            reference_(std::move(reference)), store_(store ? store : LocalMediaStore::instance())
        {
        }

        bool open(QString *error) override
        {
            if (!store_ || !reference_.isValid() || reference_.blobId.isEmpty()) {
                if (error)
                    *error = QStringLiteral("Invalid local media source");
                return false;
            }

            chunked_ = store_->isChunkedManagedBlob(reference_.blobId);
            if (chunked_) {
                const auto probe = store_->readManagedRange(reference_, 0, 0);
                if (!probe) {
                    if (error)
                        *error = probe.error;
                    return false;
                }
                if (probe.totalSize != reference_.size) {
                    if (error)
                        *error = QStringLiteral("Managed media source size does not match its reference");
                    return false;
                }
                size_               = probe.totalSize;
                verifiedChunkIndex_ = -1;
                verifiedChunk_.clear();
                bytes_.clear();
            } else {
                const auto loaded = store_->data(reference_.blobId);
                if (!loaded) {
                    if (error)
                        *error = loaded.error;
                    return false;
                }
                if (loaded.value.size() != reference_.size
                    || (reference_.checksum.size() == 32
                        && QCryptographicHash::hash(loaded.value, QCryptographicHash::Sha256) != reference_.checksum)) {
                    if (error)
                        *error = QStringLiteral("Managed media source failed its integrity check");
                    return false;
                }
                bytes_ = loaded.value;
                size_  = bytes_.size();
            }
            if (error)
                error->clear();
            return true;
        }

        void close() override
        {
            chunked_            = false;
            size_               = 0;
            verifiedChunkIndex_ = -1;
            verifiedChunk_.clear();
            bytes_.clear();
        }

        qint64 size() const override { return size_; }

        qint64 read(qint64 offset, char *data, qint64 maxSize, QString *error) override
        {
            if (offset < 0 || maxSize < 0 || (!data && maxSize > 0) || offset > size_) {
                if (error)
                    *error = QStringLiteral("Invalid media source read");
                return -1;
            }
            qint64 remaining = qMin(maxSize, size_ - offset);
            if (remaining <= 0) {
                if (error)
                    error->clear();
                return 0;
            }

            if (!chunked_) {
                std::memcpy(data, bytes_.constData() + offset, static_cast<size_t>(remaining));
                if (error)
                    error->clear();
                return remaining;
            }

            qint64 written = 0;
            while (remaining > 0) {
                const qint64 chunkIndex = offset / LocalMediaStore::ManagedChunkSize;
                if (!ensureChunk(chunkIndex, error))
                    return -1;
                const qint64 chunkStart  = chunkIndex * LocalMediaStore::ManagedChunkSize;
                const qint64 chunkOffset = offset - chunkStart;
                const qint64 count       = qMin<qint64>(remaining, verifiedChunk_.size() - chunkOffset);
                if (count <= 0) {
                    if (error)
                        *error = QStringLiteral("Managed media source chunk is invalid");
                    return -1;
                }
                std::memcpy(data + written, verifiedChunk_.constData() + chunkOffset, static_cast<size_t>(count));
                offset += count;
                written += count;
                remaining -= count;
            }
            if (error)
                error->clear();
            return written;
        }

    private:
        bool ensureChunk(qint64 index, QString *error)
        {
            if (index == verifiedChunkIndex_)
                return true;
            if (index < 0) {
                if (error)
                    *error = QStringLiteral("Managed media source chunk is out of range");
                return false;
            }

            const qint64 chunkStart = index * LocalMediaStore::ManagedChunkSize;
            if (chunkStart < 0 || chunkStart >= size_) {
                if (error)
                    *error = QStringLiteral("Managed media source chunk is out of range");
                return false;
            }
            const qint64 expected = qMin(LocalMediaStore::ManagedChunkSize, size_ - chunkStart);
            const auto   loaded   = store_->readManagedRange(reference_, chunkStart, expected);
            if (!loaded) {
                if (error)
                    *error = loaded.error;
                return false;
            }
            if (loaded.totalSize != size_ || loaded.value.size() != expected) {
                if (error)
                    *error = QStringLiteral("Managed media source chunk does not match its reference");
                return false;
            }
            verifiedChunkIndex_ = index;
            verifiedChunk_      = loaded.value;
            return true;
        }

        MediaReference   reference_;
        LocalMediaStore *store_ = nullptr;
        bool             chunked_ { false };
        qint64           size_ { 0 };
        qint64           verifiedChunkIndex_ { -1 };
        QByteArray       verifiedChunk_;
        QByteArray       bytes_;
    };

    class ExternalFileMediaSource final : public MediaSource {
    public:
        ExternalFileMediaSource(MediaReference reference, LocalMediaStore *store) :
            reference_(std::move(reference)), store_(store ? store : LocalMediaStore::instance())
        {
        }

        bool open(QString *error) override
        {
            if (!store_ || !reference_.isValid()) {
                if (error)
                    *error = QStringLiteral("Invalid external media source");
                return false;
            }
            const auto source = store_->externalSource(reference_);
            if (!source) {
                if (error)
                    *error = source.error;
                return false;
            }
            source_ = source.value;
            file_.setFileName(source_.fileName);
            if (!file_.open(QIODevice::ReadOnly)) {
                if (error)
                    *error = file_.errorString();
                return false;
            }
            verifiedChunkIndex_ = -1;
            verifiedChunk_.clear();
            if (error)
                error->clear();
            return true;
        }

        void close() override
        {
            file_.close();
            verifiedChunkIndex_ = -1;
            verifiedChunk_.clear();
            source_ = {};
        }

        qint64 size() const override { return source_.size; }

        qint64 read(qint64 offset, char *data, qint64 maxSize, QString *error) override
        {
            if (offset < 0 || maxSize < 0 || (!data && maxSize > 0) || offset > size()) {
                if (error)
                    *error = QStringLiteral("Invalid media source read");
                return -1;
            }
            qint64 remaining = qMin(maxSize, size() - offset);
            qint64 written   = 0;
            while (remaining > 0) {
                const qint64 chunkIndex = offset / qint64(source_.chunkSize);
                if (!ensureChunk(chunkIndex, error))
                    return -1;
                const qint64 chunkStart  = chunkIndex * qint64(source_.chunkSize);
                const qint64 chunkOffset = offset - chunkStart;
                const qint64 count       = qMin<qint64>(remaining, verifiedChunk_.size() - chunkOffset);
                if (count <= 0) {
                    if (error)
                        *error = QStringLiteral("External media source chunk is invalid");
                    return -1;
                }
                std::memcpy(data + written, verifiedChunk_.constData() + chunkOffset, static_cast<size_t>(count));
                offset += count;
                written += count;
                remaining -= count;
            }
            if (error)
                error->clear();
            return written;
        }

    private:
        bool ensureChunk(qint64 index, QString *error)
        {
            if (index == verifiedChunkIndex_)
                return true;
            const qint64 chunkCount
                = source_.size == 0 ? 0 : (source_.size + qint64(source_.chunkSize) - 1) / qint64(source_.chunkSize);
            if (index < 0 || index >= chunkCount) {
                if (error)
                    *error = QStringLiteral("External media source chunk is out of range");
                return false;
            }

            // SourceRevision is the cheap guard for a cached fingerprint. It also
            // protects lazy, not-yet-fingerprinted playback from silently switching
            // to a different file while the stream is open.
            const QFileInfo current(source_.fileName);
            if (!current.isFile() || current.size() != source_.size
                || current.lastModified().toMSecsSinceEpoch() != source_.modifiedMsecsSinceEpoch) {
                if (error)
                    *error = QStringLiteral("The external media source changed since it was linked");
                return false;
            }

            const qint64 chunkStart = index * qint64(source_.chunkSize);
            const qint64 expected   = qMin<qint64>(source_.chunkSize, source_.size - chunkStart);
            if (!file_.seek(chunkStart)) {
                if (error)
                    *error = file_.errorString();
                return false;
            }
            QByteArray chunk = file_.read(expected);
            if (chunk.size() != expected) {
                if (error)
                    *error = file_.errorString().isEmpty() ? QStringLiteral("Could not read external media source")
                                                           : file_.errorString();
                return false;
            }
            if (source_.hasFingerprint()
                && QCryptographicHash::hash(chunk, QCryptographicHash::Sha256) != source_.chunkHashes.at(index)) {
                if (error)
                    *error = QStringLiteral("The external media source changed since it was fingerprinted");
                return false;
            }
            verifiedChunkIndex_ = index;
            verifiedChunk_      = std::move(chunk);
            return true;
        }

        MediaReference           reference_;
        LocalMediaStore         *store_ = nullptr;
        LocalMediaExternalSource source_;
        QFile                    file_;
        qint64                   verifiedChunkIndex_ { -1 };
        QByteArray               verifiedChunk_;
    };

} // namespace

std::unique_ptr<MediaSource> createLocalMediaSource(const MediaReference &reference, LocalMediaStore *store)
{
    auto *resolvedStore = store ? store : LocalMediaStore::instance();
    auto  held          = reference;
    LocalMediaStore::retain(held);
    if (resolvedStore) {
        if (const auto managed = resolvedStore->managedReference(held); managed)
            return std::make_unique<LocalManagedMediaSource>(managed.value, resolvedStore);
    }

    // A content fingerprint does not turn an external attachment into a managed
    // blob. When no managed blob exists, preserve the external-source path so
    // revision/integrity errors are reported by the source that owns them rather
    // than falling through to a bogus content-addressed managed lookup.
    return std::make_unique<ExternalFileMediaSource>(std::move(held), resolvedStore);
}

namespace {
    class CompleteCachedMediaSource final : public MediaSource {
    public:
        CompleteCachedMediaSource(std::shared_ptr<MediaPartialChunkCache> cache, qint64 size,
                                  qint64 chunkSize, CachedMediaChunkReader reader) :
            cache_(std::move(cache)), size_(size), chunkSize_(chunkSize), reader_(std::move(reader)) {}

        bool open(QString *error) override
        {
            close();
            if (!cache_->hasAllChunks(quint64((size_ - 1) / chunkSize_ + 1))) {
                if (error)
                    *error = QStringLiteral("The local media cache is incomplete");
                return false;
            }
            return true;
        }

        void close() override { index_ = -1; bytes_.clear(); }
        qint64 size() const override { return size_; }
        qint64 read(qint64 offset, char *data, qint64 maxSize, QString *error) override
        {
            if (offset < 0 || offset > size_ || maxSize < 0 || (!data && maxSize)) {
                if (error)
                    *error = QStringLiteral("Invalid cached media read");
                return -1;
            }
            const auto count = qMin(maxSize, size_ - offset);
            if (!count)
                return 0;
            const auto index = offset / chunkSize_;
            const auto start = index * chunkSize_;
            if (index_ != index) {
                auto bytes = reader_(quint64(index), error);
                if (bytes.size() != qMin(chunkSize_, size_ - start)) {
                    if (error && error->isEmpty())
                        *error = QStringLiteral("Missing or invalid cached media chunk");
                    return -1;
                }
                bytes_ = std::move(bytes);
                index_ = index;
            }
            const auto copied = qMin(count, qint64(bytes_.size()) - (offset - start));
            std::memcpy(data, bytes_.constData() + offset - start, size_t(copied));
            return copied;
        }
    private:
        std::shared_ptr<MediaPartialChunkCache> cache_;
        qint64 size_, chunkSize_, index_ = -1;
        CachedMediaChunkReader reader_;
        QByteArray bytes_;
    };
}

std::unique_ptr<MediaSource> createCompleteCachedMediaSource(std::shared_ptr<MediaPartialChunkCache> cache,
                                                            qint64 size, qint64 chunkSize,
                                                            CachedMediaChunkReader reader)
{
    if (!cache || size <= 0 || chunkSize <= 0 || !reader
        || !cache->hasAllChunks(quint64((size - 1) / chunkSize + 1)))
        return {};
    return std::make_unique<CompleteCachedMediaSource>(std::move(cache), size, chunkSize, std::move(reader));
}

QString exportMediaSource(MediaSource &source, const MediaReference &reference, const QString &path)
{
    QString error;
    if (!source.open(&error))
        return error.isEmpty() ? QStringLiteral("Could not open local media") : error;
    if (source.size() != reference.size)
        return QStringLiteral("Local media size does not match its reference");

    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    QByteArray buffer(1024 * 1024, Qt::Uninitialized);
    for (qint64 position = 0; position < source.size();) {
        const auto requested = qMin<qint64>(buffer.size(), source.size() - position);
        const auto count = source.read(position, buffer.data(), requested, &error);
        if (count <= 0 || count > requested)
            return error.isEmpty() ? QStringLiteral("Local media is incomplete") : error;
        if (file.write(buffer.constData(), count) != count)
            return file.errorString();
        digest.addData(QByteArrayView(buffer.constData(), count));
        position += count;
    }
    if (!reference.checksum.isEmpty() && digest.result() != reference.checksum)
        return QStringLiteral("Local media failed its integrity check");
    return file.commit() ? QString() : file.errorString();
}

} // namespace AnyKeep
