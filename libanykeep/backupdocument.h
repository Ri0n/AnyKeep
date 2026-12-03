#ifndef BACKUPDOCUMENT_H
#define BACKUPDOCUMENT_H

#include "portablebackup.h"

namespace AnyKeep {

// Qt's Android content file engine opens SAF documents through descriptors.
// Local paths are also accepted by the transfer primitive for testing.
class ANYKEEP_EXPORT BackupDocument {
public:
    static bool isUri(const QString &path);
    // Bound even a sequential provider stream. Allow room for authenticated
    // chunk overhead beyond the protected ZIP payload limit.
    static constexpr qint64 MaximumBytes = 66LL * 1024 * 1024 * 1024;
    static QString copy(const QString &source, const QString &destination, bool verifyDestination,
                        const PortableBackup::Continue &keepGoing = {}, qint64 maximum = MaximumBytes);
};

} // namespace AnyKeep
#endif
