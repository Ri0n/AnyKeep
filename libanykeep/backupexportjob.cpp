#include "backupexportjob.h"
#include "backupdocument.h"

#include "localmediastore.h"
#include "protectedbackup.h"
#include "portablebackuparchive.h"

#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QThread>
#include <QTemporaryDir>

#include <atomic>
#include <utility>

namespace AnyKeep {
Q_LOGGING_CATEGORY(lcBackupExport, "anykeep.backup.export")

struct BackupExportJob::WorkerState {
    enum class Gate { Open, Cancelled, Publishing };
    std::atomic<Gate> gate { Gate::Open };
    PortableBackupResult result;

    void requestCancellation()
    {
        auto expected = Gate::Open;
        gate.compare_exchange_strong(expected, Gate::Cancelled);
    }

    bool mayContinue() const { return gate.load() != Gate::Cancelled; }

    bool beginPublish()
    {
        auto expected = Gate::Open;
        return gate.compare_exchange_strong(expected, Gate::Publishing);
    }
};

BackupExportJob::BackupExportJob(const QString &directory, LocalMediaStore &mediaStore, QObject *owner) :
    StorageJob(owner), directory_(directory), mediaStore_(mediaStore)
{
}

BackupExportJob::~BackupExportJob()
{
    if (snapshotJob_ && !snapshotJob_->isFinished()) {
        disconnect(snapshotJob_, nullptr, this, nullptr);
        snapshotJob_->cancel();
    }
    if (worker_) {
        // The worker owns a copy of the detached snapshot. It does not wait
        // for this event loop, so shutdown can safely join it before releasing
        // the media store or unloading application components.
        disconnect(worker_, nullptr, this, nullptr);
        workerState_->requestCancellation();
        worker_->wait();
        delete worker_;
    }
}

bool BackupExportJob::configure(BackupFormat format, const QString &privateParent, const QString &password)
{
    if (format == BackupFormat::Unknown) {
        result_.error = tr("Unknown backup format");
        fail({ StorageError::Other, result_.error, false });
        return false;
    }
    qCInfo(lcBackupExport) << "Starting backup export; archive:" << backupIsArchive(format)
                            << "encrypted:" << backupIsEncrypted(format);
    archive_ = backupIsArchive(format);
    if (BackupDocument::isUri(directory_) && !archive_ && treeName_.isEmpty()) {
        result_.error = tr("A document directory requires a backup name");
        fail({ StorageError::Other, result_.error, false });
        return false;
    }
    if (backupIsEncrypted(format) && password.isEmpty()) {
        result_.error = tr("A backup password is required");
        fail({ StorageError::Other, result_.error, false });
        return false;
    }
    if (format == BackupFormat::PlainDirectory && !BackupDocument::isUri(directory_))
        return true;
    const QFileInfo parent(privateParent);
    if (!QDir::isAbsolutePath(privateParent) || !parent.isDir()
        || parent.isSymLink() || parent.canonicalFilePath().isEmpty()) {
        result_.error = tr("An existing private staging directory is required");
        fail({ StorageError::Other, result_.error, false });
        return false;
    }
    privateParent_ = parent.canonicalFilePath();
    if (backupIsEncrypted(format))
        password_ = password;
    return true;
}

BackupExportJob *BackupExportJob::exportBackup(
    const QString &destination, BackupFormat format, const QString &privateParent, const QString &password,
    NoteManager &notes, DraftManager &drafts, FolderCatalogManager &folders, LocalMediaStore &mediaStore,
    QObject *owner, const QString &treeName)
{
    auto *job = new BackupExportJob(destination, mediaStore, owner);
    job->treeName_ = treeName;
    job->start();
    if (job->configure(format, privateParent, password))
        job->observeSnapshot(BackupSnapshotJob::collect(notes, drafts, folders, job));
    return job;
}

BackupExportJob *BackupExportJob::exportBackup(
    const QString &destination, BackupFormat format, const QString &privateParent, const QString &password,
    const QMap<QString, NoteStorage::Ptr> &providers, DraftManager &drafts,
    const FolderCatalogSnapshot &folders, LocalMediaStore &mediaStore, QObject *owner)
{
    auto *job = new BackupExportJob(destination, mediaStore, owner);
    job->start();
    if (job->configure(format, privateParent, password))
        job->observeSnapshot(BackupSnapshotJob::collect(providers, drafts, folders, job));
    return job;
}

void BackupExportJob::observeSnapshot(BackupSnapshotJob *job)
{
    snapshotJob_ = job;
    connect(job, &BackupSnapshotJob::progressChanged, this, &BackupExportJob::progressChanged);
    connect(job, &StorageJob::finished, this, &BackupExportJob::snapshotFinished, Qt::QueuedConnection);
    if (job->isFinished())
        QMetaObject::invokeMethod(this, &BackupExportJob::snapshotFinished, Qt::QueuedConnection);
}

void BackupExportJob::snapshotFinished()
{
    if (isFinished() || !snapshotJob_)
        return;

    auto *job = snapshotJob_.data();
    snapshotJob_.clear();
    const auto state = job->state();
    const auto error = job->error();
    if (state == Succeeded)
        snapshot_ = job->result();
    job->deleteLater();

    if (state == Cancelled) {
        password_.clear();
        StorageJob::cancel();
        return;
    }
    if (state != Succeeded) {
        password_.clear();
        result_.error = error.message;
        fail(error);
        return;
    }

    qCInfo(lcBackupExport) << "Snapshot ready; preparing media store";
    setPhase(PreparingMedia);
    if (isFinished())
        return;

    // Never initiate a keychain request from the file writer's thread.
    mediaStore_.initializeAsync(this, [this](QString errorText) {
        if (isFinished())
            return;
        if (!errorText.isEmpty()) {
            password_.clear();
            result_.error = errorText;
            fail({ StorageError::Authentication, errorText, false });
            return;
        }
        startWriter();
    });
}

void BackupExportJob::setPhase(Phase phase)
{
    if (phase_ == phase)
        return;
    phase_ = phase;
    qCInfo(lcBackupExport) << "Export phase:" << phase;
    emit phaseChanged(phase);
}

void BackupExportJob::startWriter()
{
    setPhase(Writing);
    if (isFinished())
        return;

    workerState_ = std::make_shared<WorkerState>();
    auto state = workerState_;
    auto *media = &mediaStore_;
    worker_ = QThread::create([this, state, media, directory = directory_, privateParent = privateParent_,
                               password = std::exchange(password_, {}), archive = archive_, treeName = treeName_,
                               snapshot = std::move(snapshot_)] {
        const auto progress = [this, state](int done, int total) {
            if (!state->mayContinue())
                return false;
            QMetaObject::invokeMethod(this, [this, done, total] {
                if (!isFinished())
                    emit progressChanged(done, total);
            }, Qt::QueuedConnection);
            return true;
        };

        const auto keepGoing = [state] { return state->mayContinue(); };
        const auto beforePublish = [state] { return state->beginPublish(); };
        const bool document = BackupDocument::isUri(directory);
        if (!document && !archive && password.isEmpty()) {
            state->result = PortableBackup::exportDirectory(directory, snapshot.storages, snapshot.folders, *media,
                                                              progress, keepGoing, beforePublish);
            return;
        }

        // The ordinary writer is reused unchanged, but its intermediate
        // rename must not close the final publication gate.
        QTemporaryDir privateStage(QDir(privateParent).filePath(QStringLiteral("anykeep-protect-XXXXXX")));
        if (!privateStage.isValid()) {
            state->result.error = privateStage.errorString();
            return;
        }
        const auto plain = privateStage.filePath(QStringLiteral("ptf"));
        state->result = PortableBackup::exportDirectory(plain, snapshot.storages, snapshot.folders, *media,
                                                         progress, keepGoing);
        if (!state->result || !keepGoing())
            return;
        const auto announce = [this](Phase phase) {
            QMetaObject::invokeMethod(this, [this, phase] {
                if (!isFinished())
                    setPhase(phase);
            }, Qt::QueuedConnection);
        };
        QString error;
        const auto output = document ? privateStage.filePath(QStringLiteral("output")) : directory;
        const PortableBackup::Continue publish = document ? PortableBackup::Continue {} : PortableBackup::Continue(beforePublish);
        if (archive) {
            announce(Archiving);
            const bool encrypted = !password.isEmpty();
            const auto zip = encrypted ? privateStage.filePath(QStringLiteral("backup.zip")) : output;
            const auto archived = PortableBackupArchive::create(
                plain, zip, keepGoing, encrypted ? PortableBackup::Continue {} : publish);
            if (!archived)
                error = archived.error;
            else if (encrypted) {
                announce(Protecting);
                error = ProtectedBackup::protectArchive(zip, output, password, keepGoing, publish);
            }
        } else if (!password.isEmpty()) {
            announce(Protecting);
            error = ProtectedBackup::protectDirectory(plain, output, password, progress, keepGoing, publish).error;
        }
        if (document && error.isEmpty() && keepGoing()) {
            announce(Transferring);
            if (beforePublish()) {
                error = archive ? BackupDocument::copy(output, directory, true)
                                : BackupDocument::copyTree(password.isEmpty() ? plain : output, directory, treeName, true);
                if (!error.isEmpty())
                    error = tr("Could not verify the external backup document; an incomplete backup may remain: %1").arg(error);
            }
        }
        if (!error.isEmpty()) {
            state->result.error = error;
            state->result.complete = false;
        }
    });
    worker_->setParent(this);
    connect(worker_, &QThread::finished, this, &BackupExportJob::writerFinished, Qt::QueuedConnection);
    worker_->start();
}

void BackupExportJob::writerFinished()
{
    if (!worker_)
        return;
    worker_->wait();
    delete worker_;
    worker_ = nullptr;

    result_ = std::move(workerState_->result);
    const bool cancelled = workerState_->gate.load() == WorkerState::Gate::Cancelled;
    workerState_.reset();
    qCInfo(lcBackupExport) << "Writer finished; cancelled:" << cancelled
                            << "success:" << bool(result_) << "complete:" << result_.complete
                            << "notes:" << result_.notesWritten << "unavailable attachments:" << result_.unavailableMedia;
    if (cancelled) {
        result_.complete = false;
        StorageJob::cancel();
    } else if (!result_) {
        fail({ StorageError::Io, result_.error, false });
    } else {
        complete();
    }
}

void BackupExportJob::cancel()
{
    if (isFinished())
        return;
    qCInfo(lcBackupExport) << "Export cancellation requested";
    if (worker_) {
        // Cancellation and publishing compete for the same gate. Once the
        // rename has been authorized, report the actual filesystem outcome;
        // a successfully published directory must not be reported cancelled.
        workerState_->requestCancellation();
        return;
    }
    if (snapshotJob_) {
        auto *job = snapshotJob_.data();
        snapshotJob_.clear();
        disconnect(job, nullptr, this, nullptr);
        job->cancel();
        job->deleteLater();
    }
    snapshot_ = {};
    password_.clear();
    StorageJob::cancel();
}

} // namespace AnyKeep
