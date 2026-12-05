#ifndef ANYKEEP_STORAGEFILES_H
#define ANYKEEP_STORAGEFILES_H

#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <filesystem>

namespace AnyKeep::StorageFiles {

inline std::filesystem::path nativePath(const QString &path)
{
#ifdef Q_OS_WIN
    return path.toStdWString();
#else
    return QFile::encodeName(path).toStdString();
#endif
}

// QDir's entry list can also be empty when opening or reading a directory
// failed. Ownership scans must distinguish that from a new, absent directory.
template <typename Visitor> bool visit(const QString &path, bool allowMissing, Visitor visitor)
{
    const auto      native = nativePath(path);
    std::error_code error;
    const auto      status = std::filesystem::symlink_status(native, error);
    if (status.type() == std::filesystem::file_type::not_found)
        return allowMissing;
    if (error || !std::filesystem::is_directory(status))
        return false;

    const std::filesystem::directory_iterator end;
    for (std::filesystem::directory_iterator it(native, error); !error && it != end; it.increment(error)) {
        if (QThread::currentThread()->isInterruptionRequested())
            return false;
#ifdef Q_OS_WIN
        const QFileInfo entry(QString::fromStdWString(it->path().native()));
#else
        const QFileInfo entry(QFile::decodeName(it->path().c_str()));
#endif
        if (!visitor(entry))
            return false;
    }
    return !error;
}

} // namespace AnyKeep::StorageFiles

#endif
