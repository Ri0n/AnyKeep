#include "backupstaging.h"

#include "utils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

namespace AnyKeep {
Q_LOGGING_CATEGORY(logBackupStaging, "anykeep.backup.staging")

BackupStaging::BackupStaging(const QString &profileDirectory) :
    lock_(QDir(profileDirectory).filePath(QStringLiteral("backup-staging.lock")))
{
    if (!QDir::isAbsolutePath(profileDirectory) || !QDir().mkpath(profileDirectory))
        return;
    // Long exports must not make another process consider the lock stale.
    lock_.setStaleLockTime(0);
    if (!lock_.tryLock()) {
        qCWarning(logBackupStaging) << "Could not lock the private backup staging root:" << lock_.error();
        return;
    }

    const auto canonicalProfile = QDir(profileDirectory).canonicalPath();
    if (canonicalProfile.isEmpty())
        return;
    const QDir profile(canonicalProfile);
    const auto root = profile.filePath(QStringLiteral("backup-staging"));
    const QFileInfo info(root);
    if (info.isSymLink() || info.isJunction() || (info.exists() && !info.isDir())
        || (info.exists() && info.canonicalFilePath() != root)) {
        qCWarning(logBackupStaging) << "Unsafe backup staging root:" << root;
        return;
    }
    if ((info.exists() && !QDir(root).removeRecursively()) || !profile.mkdir(QStringLiteral("backup-staging"))) {
        qCWarning(logBackupStaging) << "Could not reset the private backup staging root:" << root;
        return;
    }
#ifdef Q_OS_UNIX
    if (!QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) {
        qCWarning(logBackupStaging) << "Could not restrict backup staging permissions:" << root;
        return;
    }
#endif
    path_ = root;
}

const QString &BackupStaging::profilePath()
{
    static const BackupStaging staging(Utils::anykeepDataDir());
    return staging.path();
}

} // namespace AnyKeep
