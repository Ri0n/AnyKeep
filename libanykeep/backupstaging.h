#ifndef BACKUPSTAGING_H
#define BACKUPSTAGING_H

#include "anykeep_export.h"

#include <QLockFile>
#include <QString>

namespace AnyKeep {

// Owns the reserved staging root for one process. An empty path means private
// staging is unavailable; callers must not fall back to shared storage.
class ANYKEEP_EXPORT BackupStaging final {
public:
    explicit BackupStaging(const QString &profileDirectory);
    const QString &path() const { return path_; }

    // Initialize at application startup and retain the lock until process exit.
    static const QString &profilePath();

private:
    QLockFile lock_;
    QString path_;
};

} // namespace AnyKeep
#endif // BACKUPSTAGING_H
