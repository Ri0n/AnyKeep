#ifndef PORTABLEBACKUPRESTORE_H
#define PORTABLEBACKUPRESTORE_H

#include "portablebackup.h"

#include <memory>

class QTemporaryDir;

namespace AnyKeep {

// A validated private PTF tree and detached note metadata. Attachments stay
// in the tree until explicitly selected for import. Run preparation on a worker.
class ANYKEEP_EXPORT PortableBackupRestore final {
public:
    // A supplied digest binds preparation to an earlier preview. Otherwise
    // the initial verified inspection supplies the digest for the staged copy.
    static std::unique_ptr<PortableBackupRestore> prepareDirectory(
        const QString &directory, const QByteArray &previewManifestSha256, const QString &privateParent,
        LocalMediaStore &mediaStore, QString *error, const PortableBackup::Progress &progress = {},
        const PortableBackup::Continue &continueReading = {});

    // Take ownership of the private staging parent containing an already
    // authenticated/validated ptf/ tree. No second filesystem copy.
    static std::unique_ptr<PortableBackupRestore> prepareStaged(
        std::unique_ptr<QTemporaryDir> staging, PortableBackupInspection inspection,
        LocalMediaStore &mediaStore, QString *error, const PortableBackup::Progress &progress = {},
        const PortableBackup::Continue &continueReading = {});

    ~PortableBackupRestore();

    struct CopySelection {
        qsizetype storageIndex;
        qsizetype noteIndex;
        QString destinationStorageId;
    };

    // Run on a worker after initializing the destination media key on the
    // application thread. Copies only selected attachments into the profile
    // media store; no draft or provider is mutated. A later application-thread
    // stageRecoveredCopies commits the returned notes as editing drafts.
    // Every copy gets fresh attachment identities, including missing media,
    // to avoid aliasing an existing profile's external-file locators.
    DraftStoreResult<QList<RecoveredNoteCopy>> prepareCopies(
        const QList<CopySelection> &selection, LocalMediaStore &destination,
        const PortableBackup::Progress &progress = {},
        const PortableBackup::Continue &continueReading = {}) const;

    const PortableBackupInspection &inspection() const { return inspection_; }
    const QList<PortableBackupStorage> &storages() const { return storages_; }
    const FolderCatalogSnapshot &folders() const { return folders_; }

private:
    PortableBackupRestore();
    std::unique_ptr<QTemporaryDir> workingDirectory_;
    PortableBackupInspection inspection_;
    QList<PortableBackupStorage> storages_;
    FolderCatalogSnapshot folders_;
};

} // namespace AnyKeep

#endif // PORTABLEBACKUPRESTORE_H
