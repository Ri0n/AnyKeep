#ifndef PROTECTEDBACKUP_H
#define PROTECTEDBACKUP_H

#include "portablebackup.h"

namespace AnyKeep {

// Password-protected transport for a portable PTF directory or a ZIP. Neither the
// manifest nor any original filename is stored in clear text. Both operations
// run on a worker; callers must supply an application-private plaintext
// staging location (also for the source of protectDirectory).
class ANYKEEP_EXPORT ProtectedBackup final {
public:
    static bool hasArchiveMagic(const QByteArray &prefix);
    static PortableBackupInspection protectDirectory(
        const QString &privatePlainDirectory, const QString &destination, const QString &password,
        const PortableBackup::Progress &progress = {}, const PortableBackup::Continue &keepGoing = {},
        const PortableBackup::Continue &beforePublish = {});

    // The destination must be a new path inside application-private storage.
    // Authenticate the complete tree before exposing the resulting PTF copy.
    static PortableBackupInspection unlockDirectory(
        const QString &source, const QString &privateDestination, const QString &password,
        const PortableBackup::Progress &progress = {}, const PortableBackup::Continue &keepGoing = {},
        const PortableBackup::Continue &beforePublish = {});
    // Encrypt one verified ZIP from private staging as a single authenticated
    // object. The returned string is empty on success. The ZIP is not parsed
    // here; restoration must verify it with PortableBackupArchive::extract().
    static QString protectArchive(const QString &privateZip, const QString &destination,
                                  const QString &password, const PortableBackup::Continue &keepGoing = {},
                                  const PortableBackup::Continue &beforePublish = {});
    // Feed authenticated chunks directly into libarchive; never write a
    // decrypted ZIP. Authenticate even chunks skipped by the ZIP reader before
    // publishing the private extracted tree.
    static PortableBackupInspection extractArchive(const QString &source, const QString &privateDestination,
                                                   const QString &password, const PortableBackup::Continue &keepGoing = {},
                                                   const PortableBackup::Continue &beforePublish = {});
};

} // namespace AnyKeep
#endif // PROTECTEDBACKUP_H
