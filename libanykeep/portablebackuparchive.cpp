#include "portablebackuparchive.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTemporaryDir>

#include <archive.h>
#include <archive_entry.h>

#include <cstdio>
#include <locale.h>
#include <memory>

namespace AnyKeep {
namespace {
    constexpr qint64 MaximumExpandedBytes = 64LL * 1024 * 1024 * 1024;
    constexpr qsizetype MaximumEntries = 100000;
    constexpr qsizetype BufferSize = 64 * 1024;

    PortableBackupInspection fail(const QString &error)
    {
        PortableBackupInspection result;
        result.error = error;
        return result;
    }

    bool running(const PortableBackup::Continue &callback) { return !callback || callback(); }

    QString archiveError(archive *handle, const QString &message)
    {
        const auto *detail = archive_error_string(handle);
        return detail ? message + QStringLiteral(": ") + QString::fromUtf8(detail) : message;
    }

    // libarchive converts ZIP names through the current C locale. Use a
    // UTF-8 locale only on this worker thread, never change the process locale.
    class ArchiveLocale {
    public:
        ArchiveLocale()
        {
#ifdef Q_OS_WIN
            previousMode_ = _configthreadlocale(_ENABLE_PER_THREAD_LOCALE);
            if (previousMode_ == -1)
                return;
            if (const auto *current = setlocale(LC_CTYPE, nullptr))
                previousName_ = current;
            valid_ = !previousName_.isEmpty() && setlocale(LC_CTYPE, ".UTF8");
#else
            previous_ = uselocale(nullptr);
            if (!previous_)
                return;
            auto base = duplocale(previous_);
            if (!base)
                return;
            for (const auto *name : { "C.UTF-8", "en_US.UTF-8", "UTF-8" }) {
                locale_ = newlocale(LC_CTYPE_MASK, name, base);
                if (locale_)
                    break;
            }
            if (!locale_) {
                freelocale(base);
                return;
            }
            valid_ = uselocale(locale_) != nullptr;
#endif
        }
        ~ArchiveLocale()
        {
#ifdef Q_OS_WIN
            if (previousMode_ != -1) {
                if (!previousName_.isEmpty())
                    setlocale(LC_CTYPE, previousName_.constData());
                _configthreadlocale(previousMode_);
            }
#else
            if (locale_) {
                if (valid_)
                    uselocale(previous_);
                freelocale(locale_);
            }
#endif
        }
        explicit operator bool() const { return valid_; }

    private:
        bool valid_ = false;
#ifdef Q_OS_WIN
        int previousMode_ = -1;
        QByteArray previousName_;
#else
        locale_t previous_ = nullptr;
        locale_t locale_ = nullptr;
#endif
    };

    struct Io {
        QIODevice &file;
        const PortableBackup::Continue &keepGoing;
        QByteArray buffer;
    };

    la_ssize_t readArchive(archive *handle, void *opaque, const void **buffer)
    {
        auto &io = *static_cast<Io *>(opaque);
        if (!running(io.keepGoing)) {
            archive_set_error(handle, 0, "ZIP reading cancelled");
            return -1;
        }
        const auto count = io.file.read(io.buffer.data(), io.buffer.size());
        if (count < 0)
            archive_set_error(handle, 0, "ZIP read failed");
        *buffer = io.buffer.constData();
        return count;
    }

    la_int64_t seekArchive(archive *handle, void *opaque, la_int64_t offset, int whence)
    {
        auto &io = *static_cast<Io *>(opaque);
        qint64 base = 0;
        switch (whence) {
        case SEEK_SET: break;
        case SEEK_CUR: base = io.file.pos(); break;
        case SEEK_END: base = io.file.size(); break;
        default: return ARCHIVE_FATAL;
        }
        if (!running(io.keepGoing) || base < 0 || offset < -base || offset > io.file.size() - base
            || !io.file.seek(base + offset)) {
            archive_set_error(handle, 0, "ZIP seek failed");
            return ARCHIVE_FATAL;
        }
        return io.file.pos();
    }

    la_ssize_t writeArchive(archive *handle, void *opaque, const void *buffer, size_t size)
    {
        auto &io = *static_cast<Io *>(opaque);
        if (!running(io.keepGoing) || io.file.write(static_cast<const char *>(buffer), qint64(size)) != qint64(size)) {
            archive_set_error(handle, 0, "ZIP write failed or cancelled");
            return -1;
        }
        return la_ssize_t(size);
    }

    bool newPath(const QString &path)
    {
        const QFileInfo info(path);
        return QDir::isAbsolutePath(path) && !info.exists() && !info.isSymLink()
            && QDir(info.absolutePath()).exists();
    }

    // Read only the manifest before creating paths. Every subsequent entry
    // must match one of the validated inventory entries exactly.
    PortableBackupInspection inspectZip(QIODevice &file, const QString &output,
                                        const PortableBackup::Continue &keepGoing)
    {
        ArchiveLocale locale;
        if (!locale)
            return fail(QStringLiteral("Could not select a UTF-8 locale for ZIP reading"));
        if (!file.isReadable() || file.isSequential() || !file.seek(0))
            return fail(QStringLiteral("A seekable ZIP source is required"));
        Io io { file, keepGoing, QByteArray(BufferSize, Qt::Uninitialized) };
        std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
        auto *zip = reader.get();
        if (!zip)
            return fail(QStringLiteral("Could not allocate ZIP reader"));
        // Require the central directory, not a streamable reader that could
        // accept an archive truncated after its last local entry.
        if (archive_read_support_format_zip_seekable(zip) != ARCHIVE_OK
            || archive_read_set_seek_callback(zip, seekArchive) != ARCHIVE_OK
            || archive_read_open(zip, &io, nullptr, readArchive, nullptr) != ARCHIVE_OK)
            return fail(archiveError(zip, QStringLiteral("Invalid ZIP archive")));

        archive_entry *entry = nullptr;
        auto regular = [](archive_entry *e) {
            return archive_entry_filetype(e) == AE_IFREG && !archive_entry_symlink(e)
                && !archive_entry_hardlink(e) && archive_entry_is_encrypted(e) == 0
                && archive_entry_size_is_set(e) && archive_entry_size(e) >= 0;
        };
        const auto manifestName = QStringLiteral("manifest.json");
        if (archive_read_next_header(zip, &entry) != ARCHIVE_OK || !regular(entry)
            || QByteArray(archive_entry_pathname_utf8(entry)) != manifestName.toUtf8()
            || archive_entry_size(entry) > PortableBackup::MaximumManifestBytes)
            return fail(QStringLiteral("ZIP backup must start with a bounded manifest"));

        QByteArray buffer(BufferSize, Qt::Uninitialized);
        QByteArray manifest;
        auto readEntry = [&](qint64 expected, auto consume) {
            qint64 remaining = expected;
            while (running(keepGoing)) {
                const auto count = archive_read_data(zip, buffer.data(), size_t(buffer.size()));
                if (count < 0 || count > remaining)
                    return false;
                if (!count)
                    return remaining == 0;
                if (!consume(buffer.constData(), qsizetype(count)))
                    return false;
                remaining -= count;
            }
            return false;
        };
        if (!readEntry(archive_entry_size(entry), [&](const char *data, qsizetype size) {
                manifest.append(data, size);
                return true;
            }))
            return fail(archiveError(zip, QStringLiteral("Could not read ZIP backup manifest")));
        auto result = PortableBackup::inspectManifest(manifest, keepGoing);
        if (!result)
            return result;
        if (result.files.size() >= MaximumEntries)
            return fail(QStringLiteral("Too many ZIP backup entries"));

        QHash<QString, qsizetype> pending;
        qint64 total = manifest.size();
        for (qsizetype i = 0; i < result.files.size(); ++i) {
            const auto &expected = result.files.at(i);
            if (expected.size > MaximumExpandedBytes - total)
                return fail(QStringLiteral("ZIP backup expanded size exceeds limit"));
            total += expected.size;
            pending.insert(expected.path, i);
        }

        const QDir root(output);
        if (!output.isEmpty()) {
            QFile out(root.filePath(manifestName));
            if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly) || out.write(manifest) != manifest.size()
                || !out.flush())
                return fail(QStringLiteral("Could not write staged manifest"));
            for (const auto &storage : result.storages)
                if (!root.mkpath(storage.directory))
                    return fail(QStringLiteral("Could not create staged storage"));
        }

        int status = ARCHIVE_FATAL;
        while (running(keepGoing) && (status = archive_read_next_header(zip, &entry)) == ARCHIVE_OK) {
            const auto *name = archive_entry_pathname_utf8(entry);
            const auto path = QString::fromUtf8(name ? name : "");
            const auto it = pending.constFind(path);
            if (!name || path.toUtf8() != QByteArray(name) || it == pending.cend() || !regular(entry))
                return fail(QStringLiteral("Unexpected, duplicate or unsupported ZIP entry: %1").arg(path));
            const auto &expected = result.files.at(it.value());
            if (archive_entry_size(entry) != expected.size)
                return fail(QStringLiteral("ZIP entry size does not match: %1").arg(path));

            QFile out;
            if (!output.isEmpty()) {
                out.setFileName(root.filePath(expected.path));
                if (!root.mkpath(QFileInfo(out.fileName()).absolutePath())
                    || !out.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                    return fail(QStringLiteral("Could not create staged file: %1").arg(path));
            }
            QCryptographicHash hash(QCryptographicHash::Sha256);
            if (!readEntry(expected.size, [&](const char *data, qsizetype size) {
                    hash.addData(QByteArrayView(data, size));
                    return output.isEmpty() || out.write(data, size) == size;
                }) || hash.result() != expected.sha256 || (!output.isEmpty() && !out.flush()))
                return fail(archiveError(zip, QStringLiteral("ZIP file verification failed: %1").arg(path)));
            pending.remove(path);
        }
        if (!running(keepGoing) || status != ARCHIVE_EOF || !pending.isEmpty()
            || archive_read_close(zip) != ARCHIVE_OK)
            return fail(archiveError(zip, QStringLiteral("ZIP reading interrupted or inventory incomplete")));
        return result;
    }

    bool writeZip(const QString &source, const QString &destination, const PortableBackupInspection &inspection,
                  const PortableBackup::Continue &keepGoing, QString &error)
    {
        ArchiveLocale locale;
        if (!locale) {
            error = QStringLiteral("Could not select a UTF-8 locale for ZIP writing");
            return false;
        }
        QFile file(destination);
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            error = file.errorString();
            return false;
        }
        Io io { file, keepGoing, {} };
        std::unique_ptr<archive, decltype(&archive_write_free)> writer(archive_write_new(), archive_write_free);
        auto *zip = writer.get();
        if (!zip) {
            error = QStringLiteral("Could not allocate ZIP writer");
            return false;
        }
        if (archive_write_set_format_zip(zip) != ARCHIVE_OK
            || archive_write_set_format_option(zip, "zip", "compression", "deflate") != ARCHIVE_OK
            || archive_write_set_format_option(zip, "zip", "hdrcharset", "UTF-8") != ARCHIVE_OK
            || archive_write_set_bytes_per_block(zip, 0) != ARCHIVE_OK
            || archive_write_open(zip, &io, nullptr, writeArchive, nullptr) != ARCHIVE_OK) {
            error = archiveError(zip, QStringLiteral("Could not initialize ZIP writer"));
            return false;
        }
        QByteArray buffer(BufferSize, Qt::Uninitialized);
        auto add = [&](const QString &path) {
            QFile input(QDir(source).filePath(path));
            if (!running(keepGoing) || !input.open(QIODevice::ReadOnly))
                return false;
            std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
            if (!entry)
                return false;
            archive_entry_set_pathname_utf8(entry.get(), path.toUtf8().constData());
            archive_entry_set_filetype(entry.get(), AE_IFREG);
            archive_entry_set_perm(entry.get(), 0600);
            archive_entry_set_size(entry.get(), input.size());
            if (archive_write_header(zip, entry.get()) != ARCHIVE_OK)
                return false;
            qint64 remaining = input.size();
            while (remaining && running(keepGoing)) {
                const auto count = input.read(buffer.data(), qMin<qint64>(remaining, buffer.size()));
                if (count <= 0 || archive_write_data(zip, buffer.constData(), size_t(count)) != count)
                    return false;
                remaining -= count;
            }
            return running(keepGoing) && !remaining && input.atEnd() && archive_write_finish_entry(zip) == ARCHIVE_OK;
        };
        if (!add(QStringLiteral("manifest.json"))) {
            error = archiveError(zip, QStringLiteral("Could not archive manifest"));
            return false;
        }
        for (const auto &entry : inspection.files)
            if (!add(entry.path)) {
                error = archiveError(zip, QStringLiteral("Could not archive file: %1").arg(entry.path));
                return false;
            }
        if (archive_write_close(zip) != ARCHIVE_OK || !file.flush()) {
            error = archiveError(zip, QStringLiteral("Could not finalize ZIP archive"));
            return false;
        }
        return true;
    }
} // namespace

PortableBackupInspection PortableBackupArchive::create(const QString &source, const QString &destination,
                                                        const PortableBackup::Continue &keepGoing,
                                                        const PortableBackup::Continue &beforePublish)
{
    auto result = PortableBackup::inspectDirectory(source, {}, keepGoing);
    if (!result)
        return result;
    if (!newPath(destination))
        return fail(QStringLiteral("ZIP destination must be a new absolute path"));
    if (result.files.size() >= MaximumEntries)
        return fail(QStringLiteral("Too many ZIP backup entries"));
    qint64 total = QFileInfo(QDir(source).filePath(QStringLiteral("manifest.json"))).size();
    for (const auto &entry : result.files) {
        if (entry.size > MaximumExpandedBytes - total)
            return fail(QStringLiteral("ZIP backup expanded size exceeds limit"));
        total += entry.size;
    }
    QTemporaryDir staging(QFileInfo(destination).absolutePath() + QStringLiteral("/.anykeep-zip-XXXXXX"));
    if (!staging.isValid())
        return fail(QStringLiteral("Could not create ZIP staging directory"));
    const auto stagedPath = staging.filePath(QStringLiteral("backup.zip"));
    QString error;
    if (!writeZip(source, stagedPath, result, keepGoing, error))
        return fail(error);
    QFile stagedFile(stagedPath);
    if (!stagedFile.open(QIODevice::ReadOnly))
        return fail(stagedFile.errorString());
    auto verified = inspectZip(stagedFile, {}, keepGoing);
    stagedFile.close();
    if (!verified)
        return verified;
    if (verified.manifestSha256 != result.manifestSha256)
        return fail(QStringLiteral("Source manifest changed while archiving"));
    if (!running(keepGoing) || !running(beforePublish) || !QFile::rename(stagedPath, destination))
        return fail(QStringLiteral("Could not publish ZIP archive"));
    return verified;
}

PortableBackupInspection PortableBackupArchive::extract(const QString &source, const QString &privateDestination,
                                                         const PortableBackup::Continue &keepGoing,
                                                         const PortableBackup::Continue &beforePublish)
{
    QFile file(source);
    if (!file.open(QIODevice::ReadOnly))
        return fail(file.errorString());
    return extract(file, privateDestination, keepGoing, beforePublish);
}

PortableBackupInspection PortableBackupArchive::extract(QIODevice &source, const QString &privateDestination,
                                                         const PortableBackup::Continue &keepGoing,
                                                         const PortableBackup::Continue &beforePublish)
{
    if (!newPath(privateDestination))
        return fail(QStringLiteral("ZIP extraction destination must be a new absolute path"));
    QTemporaryDir staging(QFileInfo(privateDestination).absolutePath() + QStringLiteral("/.anykeep-unzip-XXXXXX"));
    if (!staging.isValid())
        return fail(QStringLiteral("Could not create private ZIP staging directory"));
    auto result = inspectZip(source, staging.path(), keepGoing);
    if (!result)
        return result;
    auto verified = PortableBackup::inspectDirectory(staging.path(), {}, keepGoing);
    if (!verified)
        return verified;
    if (verified.manifestSha256 != result.manifestSha256 || !running(keepGoing) || !running(beforePublish)
        || !QDir().rename(staging.path(), privateDestination))
        return fail(QStringLiteral("Could not publish extracted ZIP tree"));
    staging.setAutoRemove(false);
    return verified;
}

} // namespace AnyKeep
