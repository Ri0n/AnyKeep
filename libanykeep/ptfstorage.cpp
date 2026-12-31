/*
AnyKeep - Simple note-taking application
Copyright (C) 2010 Sergei Ilinykh

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.

Contacts:
E-Mail: rion4ik@gmail.com XMPP: rion@jabber.ru
*/

#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QMimeDatabase>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QUrl>

#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <QLibrary>
#include <shlobj.h>
#endif // Q_OS_WIN

#include "localmediastore.h"
#include "mediasource.h"
#include "noteblockmodel.h"
#include "notedata.h"
#include "notetitleresolver.h"
#include "notetransfercontroller.h"
#include "ptffolderindex.h"
#include "ptfstorage.h"
#include "storagefiles.h"
#include "utils.h"

namespace AnyKeep {

Q_LOGGING_CATEGORY(logPtfStorage, "anykeep.persistence.ptf")

namespace {
    const QString MediaManifestName       = QStringLiteral(".anykeep-media.json");
    const QString FolderIndexName         = QStringLiteral(".anykeep-folders.json");
    const QString LegacyMediaManifestName = QStringLiteral(".qtnote-media.json");
    const QString LegacyFolderIndexName   = QStringLiteral(".qtnote-folders.json");

    std::pair<QString, QString> splitPtfContents(QString contents, Note::Format format)
    {
        if (contents.startsWith(QChar::ByteOrderMark))
            contents.remove(0, 1);
        contents.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        contents.replace(QLatin1Char('\r'), QLatin1Char('\n'));

        // Old files can begin with empty title lines. The first actual
        // Markdown heading (or text line) owns the title, not those lines.
        while (!contents.isEmpty()) {
            const qsizetype end  = contents.indexOf(QLatin1Char('\n'));
            const QString   line = end < 0 ? contents : contents.left(end);
            if (!line.trimmed().isEmpty())
                break;
            if (end < 0)
                return {};
            contents.remove(0, end + 1);
        }
        const qsizetype separator = contents.indexOf(QLatin1Char('\n'));
        const QString   firstLine = separator < 0 ? contents : contents.left(separator);
        if (format == Note::Markdown) {
            // Reuse the editor's canonical Markdown block parser. Code,
            // media, lists and other structural first blocks do not occupy
            // the note's editable text-title slot. Do not replicate the
            // Markdown/HTML media syntax checks in PTF storage.
            NoteBlockModel firstBlock;
            firstBlock.load(firstLine, true);
            const int type = firstBlock.blockTypeAt(0);
            if (type != NoteBlockModel::Text && type != NoteBlockModel::Heading)
                return { {}, contents };
        }
        if (separator < 0)
            return { contents, {} };
        return { firstLine, contents.mid(separator + 1) };
    }

    bool copyDirectoryContents(const QDir &source, const QDir &destination)
    {
        if (!destination.exists() && !QDir().mkpath(destination.absolutePath()))
            return false;
        const auto entries = source.entryInfoList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const auto &entry : entries) {
            const auto targetPath = destination.filePath(entry.fileName());
            if (entry.isDir()) {
                if (!copyDirectoryContents(QDir(entry.absoluteFilePath()), QDir(targetPath)))
                    return false;
            } else if (!QFileInfo::exists(targetPath) && !QFile::copy(entry.absoluteFilePath(), targetPath)) {
                return false;
            }
        }
        return true;
    }

    bool replaceLegacyMarkup(const QString &path)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            return false;
        auto contents = QString::fromUtf8(file.readAll());
        file.close();
        const auto original = contents;
        contents.replace(QStringLiteral("qtnote-media:"), QStringLiteral("anykeep-media:"), Qt::CaseInsensitive);
        contents.replace(QStringLiteral("data-qtnote-"), QStringLiteral("data-anykeep-"), Qt::CaseInsensitive);
        contents.replace(QStringLiteral("<!-- qtnote:"), QStringLiteral("<!-- anykeep:"), Qt::CaseInsensitive);
        if (contents == original)
            return true;
        QSaveFile replacement(path);
        return replacement.open(QIODevice::WriteOnly | QIODevice::Text) && replacement.write(contents.toUtf8()) >= 0
            && replacement.commit();
    }

    void migrateLegacySidecars(const QDir &notesDir)
    {
        const auto renameIfNeeded = [&notesDir](const QString &legacyName, const QString &currentName) {
            const auto legacyPath  = notesDir.filePath(legacyName);
            const auto currentPath = notesDir.filePath(currentName);
            if (QFileInfo::exists(legacyPath) && !QFileInfo::exists(currentPath))
                QFile::rename(legacyPath, currentPath);
        };
        renameIfNeeded(LegacyFolderIndexName, FolderIndexName);

        const auto notes = notesDir.entryInfoList({ QStringLiteral("*.md") }, QDir::Files);
        for (const auto &note : notes)
            replaceLegacyMarkup(note.absoluteFilePath());

        const auto sidecars = notesDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const auto &sidecar : sidecars) {
            const QDir sidecarDir(sidecar.absoluteFilePath());
            const auto legacyPath  = sidecarDir.filePath(LegacyMediaManifestName);
            const auto currentPath = sidecarDir.filePath(MediaManifestName);
            if (QFileInfo::exists(legacyPath) && !QFileInfo::exists(currentPath))
                QFile::rename(legacyPath, currentPath);
        }
    }

    void migrateLegacyPtfStorage(QDir &notesDir, bool usesDefaultPath)
    {
#ifndef Q_OS_ANDROID
        if (usesDefaultPath && !notesDir.exists()) {
            const QDir legacyRoot(Utils::genericDataDir() + QStringLiteral("/R-Soft/QtNote"));
            const QDir legacyNotes(legacyRoot.filePath(PTFStorage::storageId));
            if (legacyNotes.exists()) {
                copyDirectoryContents(legacyNotes, notesDir);
                const QDir legacyMedia(legacyRoot.filePath(QStringLiteral("media")));
                if (legacyMedia.exists())
                    copyDirectoryContents(legacyMedia, QDir(Utils::anykeepDataDir() + QStringLiteral("/media")));
            }
        }
#else
        Q_UNUSED(usesDefaultPath)
#endif
        if (notesDir.exists())
            migrateLegacySidecars(notesDir);
    }

    struct SidecarMetadata {
        QUuid   id;
        QString originalName;
        QString mediaType;
    };

    QString diagnosticName(const QString &value)
    {
        if (value.isEmpty())
            return QStringLiteral("<empty>");
        const auto digest = QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex();
        return QString::fromLatin1(digest.left(12));
    }

    void logDirectorySnapshot(const QDir &dir, const char *phase)
    {
        const QFileInfo directoryInfo(dir.absolutePath());
        const auto      entries = dir.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
        QStringList     descriptions;
        descriptions.reserve(entries.size());
        for (const auto &entry : entries) {
            descriptions.append(QStringLiteral("%1.%2(%3)")
                                    .arg(diagnosticName(entry.completeBaseName()), entry.suffix())
                                    .arg(entry.size()));
        }
        qCInfo(logPtfStorage).noquote() << phase << "path=" << dir.absolutePath() << "exists=" << directoryInfo.exists()
                                        << "directory=" << directoryInfo.isDir()
                                        << "readable=" << directoryInfo.isReadable()
                                        << "writable=" << directoryInfo.isWritable() << "files=" << entries.size()
                                        << descriptions.join(QStringLiteral(", "));
    }

    QHash<QString, SidecarMetadata> parseMediaMetadata(const QJsonDocument &document)
    {
        QHash<QString, SidecarMetadata> result;
        for (const auto value : document.array()) {
            const auto  object = value.toObject();
            const QUuid id(object.value(QStringLiteral("id")).toString());
            const auto  name = object.value(QStringLiteral("file")).toString();
            if (!id.isNull() && !name.isEmpty()) {
                result.insert(name,
                              { id, object.value(QStringLiteral("originalName")).toString(),
                                object.value(QStringLiteral("mediaType")).toString() });
            }
        }
        return result;
    }

    QHash<QString, SidecarMetadata> readMediaMetadata(const QDir &sidecar)
    {
        QFile file(sidecar.filePath(MediaManifestName));
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return parseMediaMetadata(QJsonDocument::fromJson(file.readAll()));
    }

    QString portableNameKey(const QString &name)
    {
        return name.normalized(QString::NormalizationForm_C).toCaseFolded();
    }

    QString uniqueName(QString proposed, QSet<QString> &used, qsizetype maxLength = 180, bool preserveSuffix = true)
    {
        const auto claim = [&used](const QString &name) {
            const auto key = portableNameKey(name);
            if (used.contains(key))
                return false;
            used.insert(key);
            return true;
        };
        if (claim(proposed))
            return proposed;
        const QFileInfo info(proposed);
        const auto base = preserveSuffix ? info.completeBaseName() : proposed;
        const auto suffix = !preserveSuffix || info.suffix().isEmpty() ? QString() : QLatin1Char('.') + info.suffix();
        for (int i = 2;; ++i) {
            const auto number = QStringLiteral(" (%1)").arg(i);
            const auto candidate = base.left(qMax<qsizetype>(0, maxLength - number.size() - suffix.size()))
                + number + suffix;
            if (claim(candidate))
                return candidate;
        }
    }

    QString decodeHtmlAttribute(QString value)
    {
        value.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
        value.replace(QStringLiteral("&#39;"), QStringLiteral("'"));
        value.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
        value.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
        value.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
        return value;
    }

    QString importSidecarMedia(QString body, const QString &noteId, const QDir &notesDir, LocalMediaStore &mediaStore,
                               QList<MediaReference> &media, QString *snapshotError = nullptr,
                               bool forCollection = false)
    {
        const QDir sidecar(notesDir.filePath(noteId));
        const QFileInfo sidecarInfo(sidecar.absolutePath());
        const bool      hasSidecar = sidecarInfo.exists() || sidecarInfo.isSymLink();
        if (!hasSidecar && !forCollection)
            return body;
        QHash<QString, SidecarMetadata> metadata;
        QHash<QString, MediaReference> portableMedia;
        if (snapshotError && hasSidecar) {
            const auto fail = [&](const QString &error) {
                *snapshotError = error;
                return body;
            };
            const auto      manifest = forCollection && !QFileInfo::exists(sidecar.filePath(MediaManifestName))
                ? LegacyMediaManifestName
                : MediaManifestName;
            const QFileInfo indexInfo(sidecar.filePath(manifest));
            if (sidecarInfo.isSymLink() || !indexInfo.isFile() || indexInfo.isSymLink())
                return fail(QStringLiteral("Unsafe portable attachment index"));
            QFile index(indexInfo.absoluteFilePath());
            if (!index.open(QIODevice::ReadOnly) || index.size() > 32 * 1024 * 1024)
                return fail(QStringLiteral("Could not read portable attachment index"));
            const auto document = QJsonDocument::fromJson(index.readAll());
            metadata = parseMediaMetadata(document);
            if (index.error() != QFileDevice::NoError || !document.isArray()
                || document.array().size() != metadata.size())
                return fail(QStringLiteral("Invalid or duplicate portable attachment metadata"));
            QSet<QUuid> ids;
            QSet<QString> files { manifest };
            for (const auto &value : document.array()) {
                const auto item = value.toObject();
                const auto name = item.value(QStringLiteral("file")).toString();
                const auto entry = metadata.constFind(name);
                if (entry == metadata.cend() || ids.contains(entry->id) || files.contains(name)
                    || name == QStringLiteral(".") || name == QStringLiteral("..")
                    || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))
                    || QDir::isAbsolutePath(name))
                    return fail(QStringLiteral("Unsafe or duplicate portable attachment identity"));
                const QFileInfo info(sidecar.filePath(name));
                if (!info.isFile() || info.isSymLink())
                    return fail(QStringLiteral("Missing or unsafe portable attachment"));
                if (forCollection && !info.isReadable())
                    return fail(QStringLiteral("Unreadable portable attachment"));
                ids.insert(entry->id);
                files.insert(name);
                // A restore preview needs the document identity, not a
                // second encrypted copy of the attachment. The validated
                // private sidecar remains the source until selection.
                MediaReference reference;
                reference.id = entry->id;
                reference.portableName = name;
                reference.originalName = entry->originalName.isEmpty() ? name : entry->originalName;
                reference.mediaType = entry->mediaType.isEmpty()
                    ? QMimeDatabase().mimeTypeForFile(info, QMimeDatabase::MatchExtension).name()
                    : entry->mediaType;
                reference.size = info.size();
                const auto checksum = item.value(QStringLiteral("sha256")).toString().toLatin1();
                reference.checksum = QByteArray::fromHex(checksum);
                if (!checksum.isEmpty()
                    && (reference.checksum.size() != 32 || reference.checksum.toHex() != checksum))
                    return fail(QStringLiteral("Invalid portable attachment checksum"));
                portableMedia.insert(name, reference);
                media.append(reference);
            }
            if (!StorageFiles::visit(sidecar.absolutePath(), false,
                                     [&](const QFileInfo &entry) { return files.remove(entry.fileName()); })
                || !files.isEmpty())
                return fail(QStringLiteral("Unexpected or missing file in portable attachment directory"));
        } else {
            metadata = readMediaMetadata(sidecar);
        }

        struct SourceMatch {
            qsizetype start;
            qsizetype length;
            QString   target;
        };
        QList<SourceMatch> sources;

        static const QRegularExpression markdownImage(QStringLiteral(R"(!\[([^\]]*)\]\(([^\s\)]+)(?:\s+"[^"]*")?\))"));
        auto                            markdownMatches = markdownImage.globalMatch(body);
        while (markdownMatches.hasNext()) {
            const auto match = markdownMatches.next();
            sources.append({ match.capturedStart(2), match.capturedLength(2), match.captured(2) });
        }

        // Resized/non-centred images, audio, video, and generic attachments use HTML
        // blocks. Restore src/href targets through the encrypted media store.
        static const QRegularExpression htmlMedia(
            QStringLiteral(
                R"(<(?:img|audio|video)\b[^>]*?\s+src\s*=\s*(["'])(.*?)\1[^>]*>|<a\b[^>]*?\s+href\s*=\s*(["'])(.*?)\3[^>]*\bdata-anykeep-attachment\b[^>]*>)"),
            QRegularExpression::CaseInsensitiveOption);
        auto htmlMatches = htmlMedia.globalMatch(body);
        while (htmlMatches.hasNext()) {
            const auto match         = htmlMatches.next();
            const int  targetCapture = match.captured(2).isNull() ? 4 : 2;
            sources.append({ match.capturedStart(targetCapture), match.capturedLength(targetCapture),
                             decodeHtmlAttribute(match.captured(targetCapture)) });
        }

        std::sort(sources.begin(), sources.end(),
                  [](const SourceMatch &left, const SourceMatch &right) { return left.start < right.start; });

        struct Replacement {
            qsizetype start;
            qsizetype length;
            QString   value;
        };
        QList<Replacement> replacements;
        qsizetype          previousEnd = -1;
        for (const auto &source : std::as_const(sources)) {
            if (source.start < previousEnd)
                continue;
            previousEnd = source.start + source.length;

            const auto rawTarget = source.target;
            if (snapshotError) {
                // The writer replaces materialized URIs with noteId/file.
                // A surviving anykeep-media URI denotes an unavailable source,
                // never a request to find a different file with the same name.
                if (rawTarget.startsWith(QStringLiteral("anykeep-media:/"), Qt::CaseInsensitive))
                    continue;
                const auto target = QUrl::fromPercentEncoding(rawTarget.toUtf8());
                const auto prefix = noteId + QLatin1Char('/');
                if (!target.startsWith(prefix))
                    continue;
                const auto name = target.mid(prefix.size());
                const auto imported = portableMedia.constFind(name);
                if (imported == portableMedia.cend()) {
                    *snapshotError = QStringLiteral("Unresolved portable attachment path");
                    return body;
                }
                replacements.prepend({ source.start, source.length, imported->uri() });
                continue;
            }
            QString    mediaName;
            QUuid      uriId;
            if (rawTarget.startsWith(QStringLiteral("anykeep-media:/"), Qt::CaseInsensitive)) {
                const QUrl targetUrl(rawTarget);
                const auto parts = targetUrl.path(QUrl::FullyDecoded).split(QLatin1Char('/'), Qt::SkipEmptyParts);
                if (parts.size() != 2)
                    continue;
                uriId     = QUuid(parts.at(0));
                mediaName = parts.at(1);
                if (uriId.isNull())
                    continue;
            } else {
                const auto      target = QUrl::fromPercentEncoding(rawTarget.toUtf8());
                const QFileInfo relative(target);
                if (relative.isAbsolute() || target.contains(QStringLiteral(".."))
                    || target.contains(QLatin1Char('\\')))
                    continue;
                mediaName = target;
                if (mediaName.startsWith(noteId + QLatin1Char('/')))
                    mediaName.remove(0, noteId.size() + 1);
                if (mediaName.contains(QLatin1Char('/')))
                    continue;
            }

            const auto alreadyImported = std::find_if(
                media.cbegin(), media.cend(), [&uriId, &mediaName](const auto &item) {
                    return (!uriId.isNull() && item.id == uriId) || (uriId.isNull() && item.portableName == mediaName);
                });
            if (alreadyImported != media.cend()) {
                replacements.prepend({ source.start, source.length, alreadyImported->uri() });
                continue;
            }

            const auto item     = metadata.value(mediaName);
            auto       imported = mediaStore.importFile(sidecar.filePath(mediaName), uriId.isNull() ? item.id : uriId);
            if (!imported)
                continue;
            if (!item.originalName.isEmpty())
                imported.value.originalName = item.originalName;
            if (!item.mediaType.isEmpty())
                imported.value.mediaType = item.mediaType;
            media.append(imported.value);
            replacements.prepend({ source.start, source.length, imported.value.uri() });
        }
        for (const auto &replacement : std::as_const(replacements))
            body.replace(replacement.start, replacement.length, replacement.value);
        return body;
    }

} // namespace

QString PTFStorage::markProfileMedia(const QString &profile, LocalMediaReachability &marked)
{
    const auto scan = [&](const QString &path, bool allowMissing, const QString &ownerId) {
        return StorageFiles::visit(path, allowMissing, [&](const QFileInfo &entry) {
            if (entry.suffix().compare(QLatin1String("md"), Qt::CaseInsensitive) != 0)
                return true;
            QFile file(entry.absoluteFilePath());
            if (!entry.isFile() || entry.isSymLink() || !file.open(QIODevice::ReadOnly))
                return false;
            const auto body = QString::fromUtf8(file.readAll());
            if (file.error() != QFileDevice::NoError)
                return false;
            if (marked.inspecting())
                marked.setOwner(QStringLiteral("ptf"), entry.absoluteFilePath(), {},
                                ownerId, ownerId.isEmpty() ? QString() : entry.completeBaseName());
            marked.addAttachmentUris(body);
            QList<MediaReference> media;
            QString               error;
            importSidecarMedia(body, entry.completeBaseName(), entry.dir(), *LocalMediaStore::instance(), media, &error,
                               true);
            // PTF sidecars own their plain payloads. The profile store has
            // only reconstructible copies, plus any attachment-UUID locators.
            return error.isEmpty() && std::all_of(media.cbegin(), media.cend(), [&](const MediaReference &reference) {
                       return marked.add(reference);
                   });
        });
    };
    QString custom;
#ifndef Q_OS_ANDROID
    custom = QSettings().value(QStringLiteral("storage.ptf.path")).toString();
    if (custom.isEmpty()) {
        custom = QSettings(QStringLiteral("R-Soft"), QStringLiteral("QtNote"))
                     .value(QStringLiteral("storage.ptf.path"))
                     .toString();
    }
    if (!custom.isEmpty() && !scan(custom, false, storageId))
        return tr("The configured local notes directory or its media manifests could not be read.");
#endif
    const auto instances = StorageInstance::configured();
    for (const auto &item : instances) {
        if (item.type == storageId && (item.directory.isEmpty() || !scan(item.directory, false, item.id)))
            return tr("An additional local notes directory or its media manifests could not be read.");
    }
    if (!scan(QDir(profile).filePath(storageId), true, custom.isEmpty() ? storageId : QString()))
        return tr("The local notes or their media manifests could not be read.");
    return {};
}

PTFStorage::PTFStorage(QObject *parent) : PTFStorage(*LocalMediaStore::instance(), parent) {}

PTFStorage::PTFStorage(LocalMediaStore &mediaStore, QObject *parent) :
    FileStorage(parent), icon(QLatin1String(":/icons/trayicon")), mediaStore_(mediaStore)
{
    fileExt.append(QLatin1String("txt"));
    fileExt.append(QLatin1String("md"));
}

PTFStorage::PTFStorage(LocalMediaStore &mediaStore, const QString &directory, QObject *parent) :
    FileStorage(directory, parent), icon(QLatin1String(":/icons/trayicon")), mediaStore_(mediaStore)
{
    fileExt.append(QLatin1String("txt"));
    fileExt.append(QLatin1String("md"));
}

PTFStorage::PTFStorage(const StorageInstance &instance) : PTFStorage(*LocalMediaStore::instance(), instance.directory)
{
    instance_ = instance;
    notesDir.setPath(instance.directory);
}

bool PTFStorage::init()
{
    const auto change = LocalMediaStore::beginManifestChange();
    if (explicitPath_) {
        if (explicitPath_->isEmpty() || !QDir::isAbsolutePath(*explicitPath_))
            return false;
        notesDir.setPath(*explicitPath_);
        if (!instance_.id.isEmpty()) {
            // An unplugged volume must not be recreated on its parent filesystem.
            if (!isAccessible())
                return false;
            loadFolderCatalog();
            return true;
        }
        if ((!notesDir.exists() && !notesDir.mkpath(QStringLiteral("."))) || !isAccessible())
            return false;
        // Never migrate or touch the ordinary profile's settings or files.
        loadFolderCatalog();
        return folderCatalogAvailable_;
    }
    bool usesDefaultPath = true;
#ifdef Q_OS_ANDROID
    // The mobile storage is always private application data. A stale or
    // manually supplied desktop path must not redirect it to shared storage.
    notesDir.setPath(findStorageDir());
#else
    QSettings settings;
    auto      path = settings.value("storage.ptf.path").toString();
    if (path.isEmpty()) {
        const QSettings legacySettings(QStringLiteral("R-Soft"), QStringLiteral("QtNote"));
        path = legacySettings.value(QStringLiteral("storage.ptf.path")).toString();
        if (!path.isEmpty())
            settings.setValue(QStringLiteral("storage.ptf.path"), path);
    }
    usesDefaultPath = path.isEmpty();
    notesDir.setPath(path.isEmpty() ? findStorageDir() : path);
    if (!notesDir.isReadable() && !path.isEmpty()) {
        notesDir.setPath(findStorageDir()); // try default
        usesDefaultPath = true;
    }
#endif
    migrateLegacyPtfStorage(notesDir, usesDefaultPath);
    qCInfo(logPtfStorage) << "Initializing PTF storage at" << notesDir.absolutePath();
    if (!notesDir.exists()) {
        const bool created = notesDir.mkpath(QLatin1String("."));
        qCInfo(logPtfStorage) << "Created PTF storage directory:" << created;
        if (!created)
            qCWarning(logPtfStorage) << "Could not create PTF storage directory" << notesDir.absolutePath();
    }
    logDirectorySnapshot(notesDir, "PTF init snapshot:");
    const bool accessible = isAccessible();
    if (accessible)
        loadFolderCatalog();
    qCInfo(logPtfStorage) << "PTF initialization result: accessible=" << accessible;
    return accessible;
}

bool PTFStorage::isAccessible() const
{
    if (explicitPath_ && (explicitPath_->isEmpty() || !QDir::isAbsolutePath(*explicitPath_)
                          || notesDir.absolutePath() != QDir(*explicitPath_).absolutePath()))
        return false;
    if (!instance_.id.isEmpty()) {
        const QFileInfo directory(notesDir.absolutePath());
        return directory.isDir() && directory.isReadable() && directory.isWritable()
            && directory.canonicalFilePath() == *explicitPath_;
    }
    const bool readable = notesDir.isReadable();
    return readable;
}

const QString PTFStorage::systemName() const { return instance_.systemName(storageId); }

const QString PTFStorage::name() const
{
    return instance_.name(tr("Plain Text Storage"));
}

QIcon PTFStorage::storageIcon() const { return icon; }

QIcon PTFStorage::noteIcon() const { return icon; }

QList<Note> PTFStorage::noteListFromInfoList(const QFileInfoList &files)
{
    qCInfo(logPtfStorage) << "Building PTF note list from" << files.size() << "filesystem entries";
    QList<Note> ret;
    foreach (const QFileInfo &fi, files) {
        // canonicalFilePath() can be empty for valid files exposed through
        // Android's app-specific external storage. The directory listing has
        // already resolved the entry, so its absolute path is the appropriate
        // stable backend path here.
        const QString filePath = fi.absoluteFilePath();
        QFile         file(filePath);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            qCWarning(logPtfStorage) << "Failed to open PTF note while scanning: idHash="
                                     << diagnosticName(fi.completeBaseName()) << "suffix=" << fi.suffix()
                                     << file.errorString();
            continue;
        }

        Note note(new NoteData(this));
        note.setId(fi.completeBaseName());
        note.setFolderId(folderIdForNote(note.id()));
        note.setFavorite(favoriteNoteIds_.contains(note.id()));
        note.setFormat(fi.suffix().compare(QLatin1String("md"), Qt::CaseInsensitive) == 0 ? Note::Markdown
                                                                                          : Note::PlainText);
        const auto [title, body] = splitPtfContents(QString::fromUtf8(file.readAll()), note.format());
        note.setTitle(title);
        note.setTags(NoteData::tagsFromText(body));
        note.setBackendValue(QString::fromLatin1(NoteTitleResolver::CachedDisplayTitleBackendKey),
                             NoteTitleResolver::displayTitle(title, body, note.format()));
        note.setLastChangeUTC(fi.lastModified());
        note.setBackendValue(QStringLiteral("fileName"), filePath);
        note.unload();
        ret.append(note);
        qCInfo(logPtfStorage) << "Discovered PTF note idHash=" << diagnosticName(note.id())
                              << "format=" << int(note.format()) << "size=" << fi.size()
                              << "modified=" << fi.lastModified();
    }
    qCInfo(logPtfStorage) << "PTF scan produced" << ret.size() << "notes";
    return ret;
}

Note PTFStorage::createNote()
{
    Note note(new NoteData(this));
    note.setFormat(Note::Markdown);
    note.setText(QString(), Note::Markdown);
    note.setLastChangeUTC(QDateTime::currentDateTimeUtc());
    return note;
}

Note PTFStorage::note(const QString &noteId)
{
    qCInfo(logPtfStorage) << "Looking up PTF note idHash=" << diagnosticName(noteId);
    if (!noteId.isEmpty()) {
        QFileInfo fi;
        for (auto const &ext : std::as_const(fileExt)) {
            fi = QFileInfo(QDir(notesDir).absoluteFilePath(QString("%1.%2").arg(noteId, ext)));
            if (fi.exists()) {
                Note loaded(new NoteData(this));
                loaded.setId(fi.completeBaseName());
                loaded.setFolderId(folderIdForNote(loaded.id()));
                loaded.setFavorite(favoriteNoteIds_.contains(loaded.id()));
                loaded.setFormat(fi.suffix().compare(QLatin1String("md"), Qt::CaseInsensitive) == 0 ? Note::Markdown
                                                                                                    : Note::PlainText);
                loaded.setLastChangeUTC(fi.lastModified());
                loaded.setBackendValue(QStringLiteral("fileName"), fi.filePath());
                if (loadNote(loaded)) {
                    qCInfo(logPtfStorage)
                        << "Loaded PTF note idHash=" << diagnosticName(noteId) << "suffix=" << fi.suffix();
                    return loaded;
                }
                qCWarning(logPtfStorage) << "Failed to load existing PTF note idHash=" << diagnosticName(noteId)
                                         << "suffix=" << fi.suffix();
                handleFSError();
                return {};
            }
        }
    }
    qCInfo(logPtfStorage) << "PTF note was not found, idHash=" << diagnosticName(noteId);
    return Note();
}

Note PTFStorage::readSnapshot(const QString &noteId, QString *error)
{
    if (!error)
        return {};
    error->clear();
    if (!instance_.id.isEmpty() || !explicitPath_ || !folderCatalogAvailable_ || noteId.isEmpty()
        || noteId == QStringLiteral(".") || noteId == QStringLiteral("..")
        || noteId.contains(QLatin1Char('/')) || noteId.contains(QLatin1Char('\\'))
        || QDir::isAbsolutePath(noteId)) {
        *error = tr("Invalid portable note identity");
        return {};
    }
    const QFileInfo info(notesDir.filePath(noteId + QStringLiteral(".md")));
    if (!info.isFile() || info.isSymLink()) {
        *error = tr("Portable note file is missing or unsafe");
        return {};
    }
    Note loaded(new NoteData(this));
    loaded.setId(noteId);
    loaded.setBackendValue(QStringLiteral("fileName"), info.absoluteFilePath());
    if (!loadNoteImpl(loaded, error)) {
        if (error->isEmpty())
            *error = tr("Could not read portable note");
        return {};
    }
    return loaded;
}

bool PTFStorage::loadNote(Note &note)
{
    return loadNoteImpl(note, nullptr);
}

bool PTFStorage::loadNoteImpl(Note &note, QString *snapshotError)
{
    QString fileName = note.backendValue(QStringLiteral("fileName")).toString();
    if (fileName.isEmpty()) {
        for (const auto &ext : std::as_const(fileExt)) {
            const auto candidate = notesDir.absoluteFilePath(QStringLiteral("%1.%2").arg(note.id(), ext));
            if (QFileInfo::exists(candidate)) {
                fileName = candidate;
                break;
            }
        }
    }

    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qCWarning(logPtfStorage) << "Failed to open PTF note: idHash=" << diagnosticName(note.id())
                                 << "suffix=" << QFileInfo(fileName).suffix() << file.errorString();
        return false;
    }

    QString contents = QString::fromUtf8(file.readAll());
    qCInfo(logPtfStorage) << "Read PTF note idHash=" << diagnosticName(note.id())
                          << "suffix=" << QFileInfo(fileName).suffix() << "bytes=" << file.size();
    QList<MediaReference> media;
    if (QFileInfo(fileName).suffix().compare(QLatin1String("md"), Qt::CaseInsensitive) == 0)
        contents = importSidecarMedia(contents, QFileInfo(fileName).completeBaseName(), notesDir, mediaStore_, media,
                                      snapshotError);
    if (snapshotError && !snapshotError->isEmpty())
        return false;
    const Note::Format format = QFileInfo(fileName).suffix().compare(QLatin1String("md"), Qt::CaseInsensitive) == 0
        ? Note::Markdown
        : Note::PlainText;
    auto [title, body]        = splitPtfContents(contents, format);
    note.setTitle(title);
    note.setText(body, format);
    note.setLastChangeUTC(QFileInfo(file).lastModified());
    note.setBackendValue(QStringLiteral("fileName"), fileName);
    note.setBackendValue(QString::fromLatin1(NoteTitleResolver::CachedDisplayTitleBackendKey),
                         NoteTitleResolver::displayTitle(title, body, note.format()));
    note.setMedia(media);
    note.setFolderId(folderIdForNote(note.id()));
    note.setFavorite(favoriteNoteIds_.contains(note.id()));
    return true;
}

bool PTFStorage::saveNote(const Note &note)
{
    return saveNoteImpl(note, nullptr, nullptr);
}

bool PTFStorage::copySnapshot(const Note &source, Note *saved, QList<MediaReference> *unavailableMedia,
                              const std::function<bool()> &continueCopy)
{
    if (!instance_.id.isEmpty() || !explicitPath_ || !isAccessible() || !folderCatalogAvailable_ || source.isNull() || !source.isLoaded()
        || !saved || !unavailableMedia)
        return false;
    *saved = {};
    unavailableMedia->clear();
    Note destination = createNote();
    destination.setTitle(NoteTransferController::convertTextFormat(source.title(), source.format(), Note::Markdown));
    destination.setText(NoteTransferController::convertTextFormat(source.text(), source.format(), Note::Markdown),
                        Note::Markdown);
    destination.setTags(source.tags());
    destination.setFolderId(source.folderId());
    destination.setFavorite(source.isFavorite());
    destination.setMedia(source.media());
    destination.setBackendValue(QString::fromLatin1(RequestedModificationTimeBackendKey), source.lastChangeUTC());
    return saveNoteImpl(destination, saved, unavailableMedia, continueCopy);
}

bool PTFStorage::saveNoteImpl(const Note &note, Note *savedNote, QList<MediaReference> *unavailableMedia,
                              const std::function<bool()> &continueCopy)
{
    const auto change = LocalMediaStore::beginManifestChange();
    qCInfo(logPtfStorage) << "Saving PTF note: idHash=" << diagnosticName(note.id()) << "format=" << int(note.format())
                          << "titleLength=" << note.title().size() << "bodyLength=" << note.text().size()
                          << "media=" << note.media().size() << "storagePath=" << notesDir.absolutePath();
    logDirectorySnapshot(notesDir, "PTF pre-save snapshot:");
    if (note.isEmpty() && !savedNote) {
        if (!note.id().isEmpty()) {
            removeNote(note.id()); // TODO check errors?
        }
        return true;
    }

    const auto [title, body]     = splitPtfContents(note.title() + QLatin1Char('\n') + note.text(), note.format());
    QString    oldNoteId         = note.id();
    const bool existedBeforeSave = noteFileExists(oldNoteId);
    QString    newNoteId         = oldNoteId;
    auto       ext               = QString(QLatin1String(note.format() == Note::Markdown ? "md" : "txt"));
    QString    displayTitle      = NoteTitleResolver::displayTitle(title, body, note.format());
    if (displayTitle.isEmpty())
        displayTitle = tr("Untitled note");
    auto fileName = Utils::fileNameForText(notesDir, displayTitle, ext, newNoteId);
    if (fileName.isEmpty()) {
        qCWarning(logPtfStorage) << "PTF filename generation failed: idHash=" << diagnosticName(oldNoteId)
                                 << "titleLength=" << note.title().size() << "extension=" << ext;
        return false;
    }
    if (savedNote) {
        // A portable backup must remain unambiguous on case-insensitive
        // filesystems. Reserve both note IDs (sidecar directories) and the
        // filenames that already exist, including hidden PTF indexes.
        QSet<QString> used { portableNameKey(FolderIndexName), portableNameKey(FolderIndexName + QStringLiteral(".bak")) };
        const auto entries = notesDir.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        const auto suffix = QLatin1Char('.') + ext;
        for (const auto &entry : entries) {
            used.insert(portableNameKey(entry));
            if (entry.endsWith(suffix, Qt::CaseInsensitive))
                used.insert(portableNameKey(entry.left(entry.size() - suffix.size())));
        }
        newNoteId = uniqueName(newNoteId, used, 255 - suffix.size(), false);
        fileName = notesDir.filePath(newNoteId + suffix);
    }
    qCInfo(logPtfStorage) << "PTF save target: oldIdHash=" << diagnosticName(oldNoteId)
                          << "newIdHash=" << diagnosticName(newNoteId) << "suffix=" << ext;
    QString       contents = title.isEmpty() ? body : title + QLatin1Char('\n') + body;
    QDir          sidecar(notesDir.filePath(newNoteId));
    QSet<QString> materializedFiles;
    if (!note.media().isEmpty()) {
        if (!notesDir.mkpath(newNoteId)) {
            handleFSError();
            return false;
        }
        QJsonArray    manifest;
        QSet<QString> usedNames { portableNameKey(MediaManifestName), portableNameKey(LegacyMediaManifestName) };
        for (const auto &reference : note.media()) {
            if (continueCopy && !continueCopy())
                return false;
            auto source = createLocalMediaSource(reference, &mediaStore_);
            QString sourceError;
            const auto unavailable = [&]() {
                qWarning() << "Failed to materialize note attachment:" << sourceError;
                if (!unavailableMedia)
                    return false;
                unavailableMedia->append(reference);
                return true;
            };
            if (!source->open(&sourceError)) {
                if (unavailable())
                    continue;
                return false;
            }
            const auto materializedName
                = uniqueName(Utils::portableFileName(reference.portableName, QStringLiteral("attachment")), usedNames);
            QSaveFile mediaFile(sidecar.filePath(materializedName));
            if (!mediaFile.open(QIODevice::WriteOnly)) {
                handleFSError();
                return false;
            }

            QCryptographicHash hash(QCryptographicHash::Sha256);
            QByteArray chunk(1024 * 1024, Qt::Uninitialized);
            qint64 offset = 0;
            bool sourceFailed = false;
            const qint64 size = source->size();
            while (offset < size) {
                if (continueCopy && !continueCopy()) {
                    source->close();
                    mediaFile.cancelWriting();
                    return false;
                }
                const auto count = source->read(offset, chunk.data(), qMin<qint64>(chunk.size(), size - offset),
                                                &sourceError);
                if (count <= 0) {
                    sourceFailed = true;
                    break;
                }
                hash.addData(QByteArrayView(chunk.constData(), count));
                if (mediaFile.write(chunk.constData(), count) != count) {
                    handleFSError();
                    return false;
                }
                offset += count;
            }
            source->close();
            if (sourceFailed || offset != size
                || (!reference.checksum.isEmpty() && hash.result() != reference.checksum)) {
                mediaFile.cancelWriting();
                if (sourceError.isEmpty())
                    sourceError = tr("Attachment failed its integrity check");
                if (unavailable())
                    continue;
                return false;
            }
            if (!mediaFile.commit()) {
                handleFSError();
                return false;
            }
            materializedFiles.insert(materializedName);
            contents.replace(reference.uri(),
                             QString::fromUtf8(QUrl::toPercentEncoding(newNoteId)) + QLatin1Char('/')
                                 + QString::fromUtf8(QUrl::toPercentEncoding(materializedName)));
            QJsonObject item;
            item.insert(QStringLiteral("id"), reference.id.toString(QUuid::WithoutBraces));
            item.insert(QStringLiteral("file"), materializedName);
            item.insert(QStringLiteral("originalName"), reference.originalName);
            item.insert(QStringLiteral("mediaType"), reference.mediaType);
            if (savedNote)
                item.insert(QStringLiteral("sha256"), QString::fromLatin1(hash.result().toHex()));
            manifest.append(item);
        }
        QSaveFile  manifestFile(sidecar.filePath(MediaManifestName));
        const auto manifestBytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
        if (!manifestFile.open(QIODevice::WriteOnly) || manifestFile.write(manifestBytes) != manifestBytes.size()
            || !manifestFile.commit()) {
            handleFSError();
            return false;
        }
    }

    QSaveFile  file(fileName);
    const auto bytes = contents.toUtf8();
    if (!file.open(QIODevice::WriteOnly)) {
        qCWarning(logPtfStorage) << "Failed to open PTF save target: idHash=" << diagnosticName(newNoteId)
                                 << "suffix=" << ext << file.errorString();
        handleFSError();
        return false;
    }
    const qint64 written = file.write(bytes);
    if (written != bytes.size()) {
        qCWarning(logPtfStorage) << "Short PTF write: idHash=" << diagnosticName(newNoteId) << "suffix=" << ext
                                 << "expected=" << bytes.size() << "written=" << written << file.errorString();
        file.cancelWriting();
        handleFSError();
        return false;
    }
    if (!file.commit()) {
        qCWarning(logPtfStorage) << "Failed to commit PTF note: idHash=" << diagnosticName(newNoteId)
                                 << "suffix=" << ext << file.errorString();
        handleFSError();
        return false;
    }
    const auto requestedModified
        = note.backendValue(QString::fromLatin1(RequestedModificationTimeBackendKey)).toDateTime();
    if (requestedModified.isValid()) {
        QFile committedFile(fileName);
        if (!committedFile.open(QIODevice::ReadWrite)
            || !committedFile.setFileTime(requestedModified, QFileDevice::FileModificationTime)) {
            qCWarning(logPtfStorage) << "Failed to preserve requested PTF modification time: idHash="
                                     << diagnosticName(newNoteId) << committedFile.errorString();
            return false;
        }
        committedFile.close();
    }
    const QFileInfo committed(fileName);
    qCInfo(logPtfStorage) << "Committed PTF note: idHash=" << diagnosticName(newNoteId) << "suffix=" << ext
                          << "exists=" << committed.exists() << "size=" << committed.size()
                          << "readable=" << committed.isReadable() << "writable=" << committed.isWritable();
    if (note.media().isEmpty()) {
        sidecar.removeRecursively();
    } else {
        materializedFiles.insert(MediaManifestName);
        const auto staleFiles = sidecar.entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
        for (const auto &staleFile : staleFiles) {
            if (!materializedFiles.contains(staleFile))
                sidecar.remove(staleFile);
        }
    }
    Note saved = note;
    // Notify clients with the canonical fields actually written to disk,
    // not the caller's pre-normalization empty title/leading blank lines.
    saved.setTitle(title);
    saved.setText(body, note.format());
    saved.setId(newNoteId);
    saved.setLastChangeUTC(QFileInfo(fileName).lastModified());
    saved.removeBackendValue(QString::fromLatin1(RequestedModificationTimeBackendKey));
    saved.setBackendValue(QStringLiteral("fileName"), fileName);
    if (const auto metadataError = updateNoteMetadata(oldNoteId, saved)) {
        qCWarning(logPtfStorage) << "Failed to update PTF portable metadata:" << metadataError.message;
        emit storageErorr(tr("Failed to update PTF note metadata. The note content was saved, but its folder or "
                             "favorite state may need recovery."));
        if (savedNote)
            return false; // An export must not silently lose its metadata.
        // Folder organization is recoverable metadata. Do not report a body
        // save as failed after its QSaveFile commit succeeded: doing so would
        // make a damaged folder index block ordinary editing and can cause a
        // draft retry to create a duplicate after a title-based rename.
    }
    if (!oldNoteId.isEmpty()) {
        if (oldNoteId != newNoteId) {
            for (auto const &ext : std::as_const(fileExt)) {
                notesDir.remove(oldNoteId + QLatin1Char('.') + ext);
            }
            QDir(notesDir.filePath(oldNoteId)).removeRecursively();
        } else {
            for (auto const &otherExt : std::as_const(fileExt)) {
                if (ext != otherExt) {
                    notesDir.remove(oldNoteId + QLatin1Char('.') + otherExt);
                }
            }
        }
    }
    if (savedNote)
        *savedNote = saved;
    notifyNoteSaved(saved, oldNoteId, existedBeforeSave);
    logDirectorySnapshot(notesDir, "PTF post-save snapshot:");
    qCInfo(logPtfStorage) << "PTF save completed: oldIdHash=" << diagnosticName(oldNoteId)
                          << "newIdHash=" << diagnosticName(newNoteId);
    return true;
}

void PTFStorage::applyNoteReorderChanges(QList<NoteReorderChange> changes, NoteReorderJob *job)
{
    if (changes.isEmpty()) {
        job->complete();
        return;
    }

    struct AppliedChange {
        QString   fileName;
        QDateTime previousModified;
    };
    QList<AppliedChange> applied;
    applied.reserve(changes.size());

    const auto rollBack = [&applied]() {
        for (auto it = applied.crbegin(); it != applied.crend(); ++it) {
            QFile file(it->fileName);
            if (file.open(QIODevice::ReadWrite)) {
                file.setFileTime(it->previousModified, QFileDevice::FileModificationTime);
                file.close();
            }
        }
    };

    for (const auto &change : changes) {
        QString fileName = change.note.backendValue(QStringLiteral("fileName")).toString();
        if (fileName.isEmpty()) {
            for (const auto &ext : std::as_const(fileExt)) {
                const auto candidate = notesDir.absoluteFilePath(change.note.id() + QLatin1Char('.') + ext);
                if (QFileInfo::exists(candidate)) {
                    fileName = candidate;
                    break;
                }
            }
        }

        QFile      file(fileName);
        const auto previousModified = QFileInfo(fileName).lastModified();
        if (fileName.isEmpty() || !previousModified.isValid() || !file.open(QIODevice::ReadWrite)
            || !file.setFileTime(change.modified, QFileDevice::FileModificationTime)) {
            const auto message = fileName.isEmpty() ? tr("The note file used for reordering was not found")
                                                    : tr("Failed to update the note order: %1").arg(file.errorString());
            file.close();
            rollBack();
            job->fail({ StorageError::Io, message, false });
            return;
        }
        file.close();
        applied.append({ fileName, previousModified });
    }

    // One refresh is enough for the whole block and prevents observers from
    // rebuilding an intermediate order once per changed timestamp.
    emit invalidated();
    job->complete();
}

void PTFStorage::removeNote(const QString &noteId)
{
    const auto change = LocalMediaStore::beginManifestChange();
    qCInfo(logPtfStorage) << "Removing PTF note idHash=" << diagnosticName(noteId);
    FileStorage::removeNote(noteId);
    if (!noteId.isEmpty())
        QDir(notesDir.filePath(noteId)).removeRecursively();
    if (folderCatalogAvailable_) {
        FolderCatalog catalog;
        if (!catalog.replaceSnapshot(folderCatalog_)) {
            auto favorites = favoriteNoteIds_;
            bool changed   = favorites.remove(noteId);
            if (catalog.assignment(systemName(), noteId)) {
                if (const auto clearError = catalog.clearNoteAssignment(systemName(), noteId)) {
                    qCWarning(logPtfStorage) << "Failed to clear PTF folder assignment:" << clearError.message;
                } else {
                    changed = true;
                }
            }
            if (changed) {
                if (const auto persistError = persistPortableMetadata(catalog.snapshot(), favorites)) {
                    qCWarning(logPtfStorage)
                        << "Failed to persist PTF metadata after removing note:" << persistError.message;
                    emit storageErorr(tr("Failed to update PTF note metadata after removing a note."));
                }
            }
        }
    }
    logDirectorySnapshot(notesDir, "PTF post-remove snapshot:");
}

QList<Note::Format> PTFStorage::availableFormats() const
{
    static auto formats = QList<Note::Format>() << Note::Markdown << Note::PlainText;
    return formats;
}

QString PTFStorage::findStorageDir() const
{
    return explicitPath_ ? *explicitPath_ : Utils::anykeepDataDir() + QLatin1Char('/') + storageId;
}

FolderCatalogSnapshot PTFStorage::nativeFolderCatalog() const { return folderCatalog_; }

NoteFolderChangeJob *PTFStorage::changeNoteFolderAsync(const Note &note, QObject *owner)
{
    auto *job = new NoteFolderChangeJob(owner ? owner : this);
    job->start();
    if (note.isNull() || note.storage() != this || note.id().isEmpty()) {
        job->fail({ StorageError::NotFound, tr("The note used for the folder change was not found"), false });
        return job;
    }
    if (!noteFileExists(note.id())) {
        job->fail({ StorageError::NotFound, tr("The note used for the folder change no longer exists"), false });
        return job;
    }
    if (!folderCatalogAvailable_) {
        job->fail({ StorageError::Io,
                    folderCatalogError_.isEmpty() ? tr("The PTF folder index is unavailable") : folderCatalogError_,
                    false });
        return job;
    }

    FolderCatalog catalog;
    if (const auto validation = catalog.replaceSnapshot(folderCatalog_)) {
        job->fail({ StorageError::Other, validation.message, false });
        return job;
    }

    FolderCatalogError change;
    if (note.folderId().isNull()) {
        if (catalog.assignment(systemName(), note.id()))
            change = catalog.clearNoteAssignment(systemName(), note.id());
    } else {
        change = catalog.assignNote(systemName(), note.id(), note.folderId());
    }
    if (change) {
        job->fail({ change.code == FolderCatalogError::NotFound ? StorageError::NotFound : StorageError::Other,
                    change.message, false });
        return job;
    }
    if (const auto persistError = replaceFolderCatalog(catalog.snapshot())) {
        job->fail({ StorageError::Io, persistError.message, false });
        return job;
    }

    Note changed = note;
    emit noteModified(changed);
    job->complete(changed);
    return job;
}

FolderCatalogJob *PTFStorage::replaceNativeFolderCatalogAsync(const FolderCatalogSnapshot &snapshot, QObject *owner)
{
    auto *job = new FolderCatalogJob(owner ? owner : this);
    job->start();
    if (const auto replacementError = replaceFolderCatalog(snapshot)) {
        job->fail({ StorageError::Io, replacementError.message, false });
        return job;
    }
    job->complete();
    return job;
}

FolderCatalogError PTFStorage::restoreFolderCatalogBackup(QString *preservedPath)
{
    PtfFolderIndex index(notesDir.filePath(FolderIndexName), systemName());
    if (const auto restoreError = index.restoreBackup(preservedPath))
        return restoreError;
    loadFolderCatalog();
    if (!folderCatalogAvailable_)
        return { FolderCatalogError::Corrupt, folderCatalogError_ };
    emit invalidated();
    return {};
}

FolderCatalogError PTFStorage::recreateFolderCatalog(QString *preservedPath)
{
    PtfFolderIndex index(notesDir.filePath(FolderIndexName), systemName());
    if (const auto recreateError = index.recreate(preservedPath))
        return recreateError;
    loadFolderCatalog();
    if (!folderCatalogAvailable_)
        return { FolderCatalogError::Corrupt, folderCatalogError_ };
    emit invalidated();
    return {};
}

void PTFStorage::loadFolderCatalog()
{
    folderCatalog_ = {};
    favoriteNoteIds_.clear();
    folderCatalogAvailable_ = false;
    folderCatalogError_.clear();

    PtfFolderIndex index(notesDir.filePath(FolderIndexName), systemName());
    const auto     loaded = index.load();
    if (!loaded) {
        folderCatalogError_ = loaded.error.message;
        qCWarning(logPtfStorage) << "PTF folder index is unavailable:" << loaded.error.message
                                 << "backupAvailable=" << index.hasBackup();
        return;
    }
    const auto favorites = index.loadFavoriteNoteIds();
    if (!favorites) {
        folderCatalogError_ = favorites.error.message;
        qCWarning(logPtfStorage) << "PTF favorite index is unavailable:" << favorites.error.message
                                 << "backupAvailable=" << index.hasBackup();
        return;
    }
    folderCatalog_          = loaded.value;
    favoriteNoteIds_        = favorites.value;
    folderCatalogAvailable_ = true;
}

QUuid PTFStorage::folderIdForNote(const QString &noteId) const
{
    if (!folderCatalogAvailable_ || noteId.isEmpty())
        return {};
    for (const auto &assignment : folderCatalog_.assignments) {
        if (assignment.storageId == systemName() && assignment.noteId == noteId && !assignment.tombstone)
            return assignment.folderId;
    }
    return {};
}

FolderCatalogError PTFStorage::replaceFolderCatalog(const FolderCatalogSnapshot &snapshot)
{
    return persistPortableMetadata(snapshot, favoriteNoteIds_);
}

FolderCatalogError PTFStorage::persistPortableMetadata(const FolderCatalogSnapshot &snapshot,
                                                       const QSet<QString>         &favoriteNoteIds)
{
    if (!folderCatalogAvailable_) {
        return { FolderCatalogError::Corrupt,
                 folderCatalogError_.isEmpty() ? tr("The PTF folder index is unavailable") : folderCatalogError_ };
    }

    FolderCatalogSnapshot owned;
    owned.folders = snapshot.folders;
    for (const auto &assignment : snapshot.assignments) {
        if (assignment.storageId == systemName())
            owned.assignments.append(assignment);
    }

    PtfFolderIndex index(notesDir.filePath(FolderIndexName), systemName());
    if (const auto saveError = index.save(owned, favoriteNoteIds)) {
        if (saveError.code == FolderCatalogError::Corrupt) {
            folderCatalog_ = {};
            favoriteNoteIds_.clear();
            folderCatalogAvailable_ = false;
            folderCatalogError_     = saveError.message;
        }
        return saveError;
    }
    folderCatalog_   = std::move(owned);
    favoriteNoteIds_ = favoriteNoteIds;
    return {};
}

FolderCatalogError PTFStorage::updateNoteMetadata(const QString &oldNoteId, const Note &saved)
{
    const bool favoriteRequiresIndex
        = saved.isFavorite() || (!oldNoteId.isEmpty() && favoriteNoteIds_.contains(oldNoteId));
    if (!folderCatalogAvailable_) {
        if (saved.folderId().isNull() && !favoriteRequiresIndex)
            return {};
        return { FolderCatalogError::Corrupt,
                 folderCatalogError_.isEmpty() ? tr("The PTF folder index is unavailable") : folderCatalogError_ };
    }

    FolderCatalog catalog;
    if (const auto validation = catalog.replaceSnapshot(folderCatalog_))
        return validation;

    bool       changed       = false;
    const auto oldAssignment = oldNoteId.isEmpty() ? nullptr : catalog.assignment(systemName(), oldNoteId);
    const auto oldFolderId   = oldAssignment && !oldAssignment->tombstone ? oldAssignment->folderId : QUuid {};
    if (oldNoteId != saved.id() || oldFolderId != saved.folderId()) {
        if (!oldNoteId.isEmpty() && oldAssignment) {
            if (const auto clearError = catalog.clearNoteAssignment(systemName(), oldNoteId))
                return clearError;
            changed = true;
        }
        if (!saved.folderId().isNull()) {
            if (const auto assignError = catalog.assignNote(systemName(), saved.id(), saved.folderId()))
                return assignError;
            changed = true;
        }
    }

    auto favorites = favoriteNoteIds_;
    if (!oldNoteId.isEmpty() && oldNoteId != saved.id())
        changed = favorites.remove(oldNoteId) || changed;
    const bool wasFavorite = favorites.contains(saved.id());
    if (saved.isFavorite())
        favorites.insert(saved.id());
    else
        favorites.remove(saved.id());
    changed = changed || (wasFavorite != saved.isFavorite());

    if (!changed)
        return {};
    return persistPortableMetadata(catalog.snapshot(), favorites);
}

QString PTFStorage::storageId = QStringLiteral("ptf");

} // namespace AnyKeep
