#include "backupdocument.h"

#include <QCryptographicHash>
#include <QFile>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <QUrl>

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#include <QMimeDatabase>
#endif

#include <algorithm>

namespace AnyKeep {

bool BackupDocument::isUri(const QString &path)
{
    return path.startsWith(QStringLiteral("content://"));
}

QString BackupDocument::copy(const QString &source, const QString &destination, bool verifyDestination,
                             const PortableBackup::Continue &keepGoing, qint64 maximum, qint64 *copied)
{
    QFile input(source), output(destination);
    if (!input.open(QIODevice::ReadOnly))
        return input.errorString();
    if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return output.errorString();

    QByteArray buffer(64 * 1024, Qt::Uninitialized);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 total = 0;
    for (;;) {
        if (keepGoing && !keepGoing())
            return QStringLiteral("Backup document transfer cancelled");
        const auto count = input.read(buffer.data(), buffer.size());
        if (count < 0)
            return input.errorString();
        if (!count)
            break;
        if (count > maximum - total)
            return QStringLiteral("Backup document exceeds the supported size");
        total += count;
        if (verifyDestination)
            hash.addData(QByteArrayView(buffer.constData(), count));
        qint64 written = 0;
        while (written < count) {
            const auto n = output.write(buffer.constData() + written, count - written);
            if (n <= 0)
                return output.errorString();
            written += n;
        }
    }
    if (!output.flush())
        return output.errorString();
    output.close();
    if (copied)
        *copied = total;
    if (!verifyDestination)
        return {};

    // A successful provider write is not proof of durable, complete contents.
    // Read the document back, including EOF, before reporting success.
    if (!output.open(QIODevice::ReadOnly))
        return output.errorString();
    QCryptographicHash check(QCryptographicHash::Sha256);
    qint64 remaining = total;
    for (;;) {
        if (keepGoing && !keepGoing())
            return QStringLiteral("Backup document verification cancelled");
        const auto count = output.read(buffer.data(), buffer.size());
        if (count < 0)
            return output.errorString();
        if (!count)
            break;
        if (count > remaining)
            return QStringLiteral("Written backup document has unexpected trailing data");
        remaining -= count;
        check.addData(QByteArrayView(buffer.constData(), count));
    }
    if (remaining || check.result() != hash.result())
        return QStringLiteral("Written backup document does not match the verified local backup file");
    return {};
}

bool BackupDocument::isTreeUri(const QString &path)
{
    return isUri(path) && QUrl(path).path(QUrl::FullyEncoded).startsWith(QStringLiteral("/tree/"));
}

namespace {
    constexpr int MaximumEntries = 100000;
    constexpr int MaximumDepth = 16;

    struct Entry {
        QString path;
        QString name;
        bool directory;
    };

    QString alias(const QString &name)
    {
        return name.normalized(QString::NormalizationForm_C).toCaseFolded();
    }

    bool safeName(const QString &name)
    {
        return !name.contains(QLatin1Char('/')) && PortableBackup::isSafePath(name);
    }

#ifdef Q_OS_ANDROID
    constexpr auto Contract = "android/provider/DocumentsContract";

    QJniObject uri(const QString &path)
    {
        return QJniObject::callStaticObjectMethod("android/net/Uri", "parse",
            "(Ljava/lang/String;)Landroid/net/Uri;", QJniObject::fromString(path).object<jstring>());
    }

    QJniObject resolver()
    {
        const QJniObject context = QNativeInterface::QAndroidApplication::context();
        return context.callObjectMethod("getContentResolver", "()Landroid/content/ContentResolver;");
    }

    QJniObject documentUri(const QJniObject &tree, const QJniObject &id)
    {
        return QJniObject::callStaticObjectMethod(Contract, "buildDocumentUriUsingTree",
            "(Landroid/net/Uri;Ljava/lang/String;)Landroid/net/Uri;", tree.object(), id.object<jstring>());
    }

    QJniObject documentId(const QJniObject &document)
    {
        return QJniObject::callStaticObjectMethod(Contract, "getDocumentId",
            "(Landroid/net/Uri;)Ljava/lang/String;", document.object());
    }

    bool listDocuments(const QString &path, QList<Entry> &entries)
    {
        const auto parent = uri(path);
        const auto id = documentId(parent);
        if (!id.isValid())
            return false;
        const auto children = QJniObject::callStaticObjectMethod(Contract, "buildChildDocumentsUriUsingTree",
            "(Landroid/net/Uri;Ljava/lang/String;)Landroid/net/Uri;", parent.object(), id.object<jstring>());
        const auto provider = resolver();
        if (!provider.isValid() || !children.isValid())
            return false;
        const auto cursor = provider.callObjectMethod("query",
            "(Landroid/net/Uri;[Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;Ljava/lang/String;)Landroid/database/Cursor;",
            children.object(), jobjectArray(nullptr), jstring(nullptr), jobjectArray(nullptr), jstring(nullptr));
        if (!cursor.isValid())
            return false;
        const auto column = [&cursor](const QString &name) {
            return cursor.callMethod<jint>("getColumnIndex", "(Ljava/lang/String;)I",
                                           QJniObject::fromString(name).object<jstring>());
        };
        const int idColumn = column(QStringLiteral("document_id"));
        const int nameColumn = column(QStringLiteral("_display_name"));
        const int typeColumn = column(QStringLiteral("mime_type"));
        bool ok = idColumn >= 0 && nameColumn >= 0 && typeColumn >= 0;
        while (ok && cursor.callMethod<jboolean>("moveToNext", "()Z")) {
            const auto docId = cursor.callObjectMethod("getString", "(I)Ljava/lang/String;", idColumn);
            const auto name = cursor.callObjectMethod("getString", "(I)Ljava/lang/String;", nameColumn).toString();
            const auto type = cursor.callObjectMethod("getString", "(I)Ljava/lang/String;", typeColumn).toString();
            if (!docId.isValid() || type.isEmpty() || entries.size() >= MaximumEntries) {
                ok = false;
                break;
            }
            const auto child = documentUri(parent, docId);
            if (!child.isValid()) {
                ok = false;
                break;
            }
            entries.append({ child.toString(), name, type == QStringLiteral("vnd.android.document/directory") });
        }
        cursor.callMethod<void>("close", "()V");
        return ok;
    }

    QString createDocument(const QString &parent, const QString &name, bool directory)
    {
        const auto provider = resolver();
        const auto parentUri = uri(parent);
        if (!provider.isValid() || !parentUri.isValid())
            return {};
        const auto mime = directory ? QStringLiteral("vnd.android.document/directory")
                                    : QMimeDatabase().mimeTypeForFile(name, QMimeDatabase::MatchExtension).name();
        const auto type = QJniObject::fromString(mime);
        const auto display = QJniObject::fromString(name);
        const auto child = QJniObject::callStaticObjectMethod(Contract, "createDocument",
            "(Landroid/content/ContentResolver;Landroid/net/Uri;Ljava/lang/String;Ljava/lang/String;)Landroid/net/Uri;",
            provider.object(), parentUri.object(), type.object<jstring>(), display.object<jstring>());
        if (!child.isValid())
            return {};
        const auto id = documentId(child);
        const auto canonical = id.isValid() ? documentUri(parentUri, id) : QJniObject();
        return canonical.isValid() ? canonical.toString() : QString();
    }
#endif

    QString rootPath(const QString &path)
    {
        if (!BackupDocument::isUri(path)) {
            const QFileInfo info(path);
            return info.isDir() && !info.isSymLink() && !info.isJunction() ? info.canonicalFilePath() : QString();
        }
#ifdef Q_OS_ANDROID
        if (BackupDocument::isTreeUri(path)) {
            const auto tree = uri(path);
            const auto id = QUrl(path).path(QUrl::FullyEncoded).contains(QStringLiteral("/document/"))
                ? documentId(tree)
                : QJniObject::callStaticObjectMethod(Contract, "getTreeDocumentId",
                    "(Landroid/net/Uri;)Ljava/lang/String;", tree.object());
            if (id.isValid()) {
                const auto root = documentUri(tree, id);
                if (root.isValid())
                    return root.toString();
            }
        }
#endif
        return {};
    }

    bool children(const QString &parent, QList<Entry> &entries)
    {
        if (BackupDocument::isUri(parent)) {
#ifdef Q_OS_ANDROID
            return listDocuments(parent, entries);
#else
            return false;
#endif
        }
        QDirIterator it(parent, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
        while (it.hasNext()) {
            it.next();
            const auto info = it.fileInfo();
            if (info.isSymLink() || info.isJunction() || (!info.isFile() && !info.isDir())
                || entries.size() >= MaximumEntries)
                return false;
            entries.append({ info.absoluteFilePath(), info.fileName(), info.isDir() });
        }
        return true;
    }

    QString createChild(const QString &parent, const QString &name, bool directory)
    {
        if (BackupDocument::isUri(parent)) {
#ifdef Q_OS_ANDROID
            return createDocument(parent, name, directory);
#else
            return {};
#endif
        }
        const QDir dir(parent);
        const auto path = dir.filePath(name);
        if (QFileInfo::exists(path) || QFileInfo(path).isSymLink())
            return {};
        if (directory && !dir.mkdir(name))
            return {};
        return path;
    }

    bool inventory(const QList<Entry> &entries, QMap<QString, bool> &names)
    {
        QSet<QString> aliases, paths;
        for (const auto &entry : entries) {
            const auto key = alias(entry.name);
            if (!safeName(entry.name) || aliases.contains(key) || paths.contains(entry.path))
                return false;
            aliases.insert(key);
            paths.insert(entry.path);
            names.insert(entry.name, entry.directory);
        }
        return true;
    }

    struct TreeCopy {
        const bool verify;
        const PortableBackup::Continue &keepGoing;
        qint64 remaining = BackupDocument::MaximumBytes;
        qsizetype count = 0;
        QSet<QString> visited;
        QSet<QString> destinations;

        QString transfer(const QString &source, const QString &destination, int depth)
        {
            if (depth > MaximumDepth || visited.contains(source))
                return QStringLiteral("Backup tree is cyclic or too deep");
            visited.insert(source);
            if (keepGoing && !keepGoing())
                return QStringLiteral("Backup tree transfer cancelled");
            QList<Entry> entries;
            QMap<QString, bool> expected;
            if (!children(source, entries) || !inventory(entries, expected)
                || entries.size() > MaximumEntries - count)
                return QStringLiteral("Backup tree contains invalid, duplicate or excessive entries");
            count += entries.size();
            QList<Entry> actual;
            if (!children(destination, actual) || !actual.isEmpty())
                return QStringLiteral("The new backup directory is not empty");
            QMap<QString, QString> created;
            // Publish the format marker last.
            std::stable_partition(entries.begin(), entries.end(), [](const Entry &entry) {
                return entry.name != QStringLiteral("manifest.json") && entry.name != QStringLiteral("header.json");
            });
            for (const auto &entry : entries) {
                if (keepGoing && !keepGoing())
                    return QStringLiteral("Backup tree transfer cancelled");
                const auto child = createChild(destination, entry.name, entry.directory);
                if (child.isEmpty() || destinations.contains(child))
                    return QStringLiteral("Could not create unique backup entry: %1").arg(entry.name);
                destinations.insert(child);
                created.insert(entry.name, child);
                QString error;
                if (entry.directory) {
                    error = transfer(entry.path, child, depth + 1);
                } else {
                    qint64 copied = 0;
                    error = BackupDocument::copy(entry.path, child, verify, keepGoing, remaining, &copied);
                    remaining -= copied;
                }
                if (!error.isEmpty())
                    return error;
            }
            QMap<QString, bool> names;
            if (!children(destination, actual) || !inventory(actual, names) || names != expected)
                return QStringLiteral("Destination provider changed the backup directory inventory");
            for (const auto &entry : actual) {
                if (created.value(entry.name) != entry.path)
                    return QStringLiteral("Destination provider changed a backup document identity");
            }
            return {};
        }
    };
} // namespace

BackupFormat BackupDocument::directoryFormat(const QString &path)
{
    const auto root = rootPath(path);
    QList<Entry> entries;
    if (root.isEmpty() || !children(root, entries))
        return BackupFormat::Unknown;
    bool plain = false, encrypted = false;
    for (const auto &entry : entries) {
        if (entry.directory)
            continue;
        plain |= entry.name == QStringLiteral("manifest.json");
        encrypted |= entry.name == QStringLiteral("header.json");
    }
    return plain == encrypted ? BackupFormat::Unknown : backupFormat(false, encrypted);
}

QString BackupDocument::copyTree(const QString &source, const QString &parent, const QString &name,
                                 bool verifyDestination, const PortableBackup::Continue &keepGoing)
{
    const auto from = rootPath(source);
    const auto to = rootPath(parent);
    if (from.isEmpty() || to.isEmpty() || !safeName(name))
        return QStringLiteral("Invalid backup tree source or destination");
    if (keepGoing && !keepGoing())
        return QStringLiteral("Backup tree transfer cancelled");
    if (!isUri(from) && !isUri(to)) {
        const auto relative = QDir(from).relativeFilePath(to);
        if (!QDir::isAbsolutePath(relative) && relative != QStringLiteral("..")
            && !relative.startsWith(QStringLiteral("../")))
            return QStringLiteral("Backup destination is inside its source");
    }
    QList<Entry> existing;
    if (!children(to, existing))
        return QStringLiteral("Could not enumerate the backup destination");
    for (const auto &entry : existing) {
        if (alias(entry.name) == alias(name))
            return QStringLiteral("The backup destination already exists");
    }
    const auto destination = createChild(to, name, true);
    if (destination.isEmpty())
        return QStringLiteral("Could not create the backup directory");
    for (const auto &entry : existing) {
        if (entry.path == destination)
            return QStringLiteral("Provider returned an existing backup directory");
    }
    TreeCopy copy { verifyDestination, keepGoing };
    copy.destinations.insert(destination);
    if (const auto error = copy.transfer(from, destination, 0); !error.isEmpty())
        return error;
    QList<Entry> actual;
    if (!children(to, actual)
        || std::none_of(actual.cbegin(), actual.cend(), [&](const Entry &entry) {
            return entry.path == destination && entry.name == name && entry.directory;
        }))
        return QStringLiteral("Provider changed the backup directory name");
    return {};
}

} // namespace AnyKeep
