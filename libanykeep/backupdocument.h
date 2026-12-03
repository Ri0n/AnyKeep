#ifndef BACKUPDOCUMENT_H
#define BACKUPDOCUMENT_H

#include "portablebackup.h"

namespace AnyKeep {

// Qt's Android content file engine opens SAF documents through descriptors.
// Local paths are also accepted by the transfer primitive for testing.
class ANYKEEP_EXPORT BackupDocument {
public:
    static bool isUri(const QString &path);
    static bool isTreeUri(const QString &path);
    static BackupFormat directoryFormat(const QString &path);
    // Bound even a sequential provider stream. Allow room for authenticated
    // chunk overhead beyond the protected ZIP payload limit.
    static constexpr qint64 MaximumBytes = 66LL * 1024 * 1024 * 1024;
    static QString copy(const QString &source, const QString &destination, bool verifyDestination,
                        const PortableBackup::Continue &keepGoing = {}, qint64 maximum = MaximumBytes,
                        qint64 *copied = nullptr);

    // Create a new child directory. Source and parent may be local or SAF trees.
    static QString copyTree(const QString &source, const QString &parent, const QString &name,
                            bool verifyDestination, const PortableBackup::Continue &keepGoing = {});
};

} // namespace AnyKeep
#endif
