#include "backupcontroller.h"

#include "backupexportjob.h"
#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "localmediastore.h"
#include "notemanager.h"
#include "protectedbackup.h"
#include "utils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

namespace AnyKeep {

BackupController::BackupController(QObject *parent) :
    BackupController(*NoteManager::instance(), *DraftManager::instance(), *FolderCatalogManager::instance(),
                     *LocalMediaStore::instance(), Utils::anykeepDataDir(), parent)
{
}

BackupController::BackupController(NoteManager &notes, DraftManager &drafts, FolderCatalogManager &folders,
                                   LocalMediaStore &media, const QString &privateParent, QObject *parent) :
    QAbstractListModel(parent), notes_(notes), drafts_(drafts), folders_(folders), media_(media),
    privateParent_(privateParent)
{
}

BackupController::~BackupController()
{
    // Jobs join their workers on destruction, before the private parent disappears.
    delete job_;
}

BackupController::SourceFormat BackupController::detectSource(const QUrl &source)
{
    if (!source.isLocalFile())
        return Unknown;
    const QFileInfo info(source.toLocalFile());
    if (info.isSymLink() || !info.isReadable())
        return Unknown;
    if (info.isDir()) {
        const QDir dir(info.absoluteFilePath());
        const bool plain = QFileInfo::exists(dir.filePath(QStringLiteral("manifest.json")));
        const bool encrypted = QFileInfo::exists(dir.filePath(QStringLiteral("header.json")));
        return plain == encrypted ? Unknown : (plain ? PlainDirectory : ProtectedDirectory);
    }
    if (!info.isFile())
        return Unknown;
    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly))
        return Unknown;
    const auto magic = file.read(4);
    if (ProtectedBackup::hasArchiveMagic(magic))
        return ProtectedZip;
    return magic == QByteArray::fromHex("504b0304") ? Zip : Unknown;
}

QVariantMap BackupController::inspectSource(const QUrl &source) const
{
    const auto format = detectSource(source);
    QString description;
    switch (format) {
    case PlainDirectory: description = tr("PTF directory"); break;
    case ProtectedDirectory: description = tr("Encrypted PTF directory"); break;
    case Zip: description = tr("ZIP archive"); break;
    case ProtectedZip: description = tr("Encrypted ZIP archive"); break;
    default: description = tr("Unknown backup format"); break;
    }
    return { { QStringLiteral("valid"), format != Unknown },
             { QStringLiteral("encrypted"), format == ProtectedDirectory || format == ProtectedZip },
             { QStringLiteral("description"), description } };
}

QString BackupController::destinationName(const QString &name, bool archive, bool encrypted) const
{
    auto result = name.trimmed();
    if (result.isEmpty())
        return {};
    if (archive) {
        const auto suffix = encrypted ? QStringLiteral(".akbackup") : QStringLiteral(".zip");
        if (!result.endsWith(suffix, Qt::CaseInsensitive))
            result += suffix;
    }
    return result;
}

bool BackupController::ensureStaging()
{
    if (staging_)
        return true;
    if (!QDir().mkpath(privateParent_)) {
        setMessage(tr("Could not create the private backup staging parent."));
        return false;
    }
    auto staging = std::make_unique<QTemporaryDir>(QDir(privateParent_).filePath(QStringLiteral("backup-ui-XXXXXX")));
    if (!staging->isValid()) {
        setMessage(staging->errorString());
        return false;
    }
    staging_ = std::move(staging);
    return true;
}

bool BackupController::startExport(const QUrl &parent, const QString &name, bool archive, bool encrypted,
                                   const QString &password)
{
    if (busy())
        return false;
    clearMessage();
    const auto fileName = destinationName(name, archive, encrypted);
    if (!parent.isLocalFile() || !QFileInfo(parent.toLocalFile()).isDir() || fileName.isEmpty()
        || fileName == QStringLiteral(".") || fileName == QStringLiteral("..")
        || Utils::portableFileName(fileName) != fileName) {
        setMessage(tr("Choose a local destination folder and a valid backup name."));
        return false;
    }
    if (encrypted && password.isEmpty()) {
        setMessage(tr("Enter a backup password."));
        return false;
    }
    const auto target = QDir(parent.toLocalFile()).filePath(fileName);
    const QFileInfo info(target);
    if (info.exists() || info.isSymLink()) {
        setMessage(tr("The backup destination already exists. Choose a new name."));
        return false;
    }
    if ((archive || encrypted) && !ensureStaging())
        return false;
    if (archive)
        observe(BackupExportJob::exportArchive(target, staging_->path(), encrypted ? password : QString(),
                                                notes_, drafts_, folders_, media_, this));
    else if (encrypted)
        observe(BackupExportJob::exportProtectedDirectory(target, staging_->path(), password,
                                                           notes_, drafts_, folders_, media_, this));
    else
        observe(BackupExportJob::exportDirectory(target, notes_, drafts_, folders_, media_, this));
    return true;
}

bool BackupController::startRestore(const QUrl &source, const QString &password)
{
    if (busy())
        return false;
    clearMessage();
    const auto format = detectSource(source);
    if (format == Unknown) {
        setMessage(tr("Choose a supported local backup file or directory."));
        return false;
    }
    if ((format == ProtectedDirectory || format == ProtectedZip) && password.isEmpty()) {
        setMessage(tr("Enter the backup password."));
        return false;
    }
    if (!ensureStaging())
        return false;
    const auto path = source.toLocalFile();
    switch (format) {
    case PlainDirectory:
        observe(BackupRestoreJob::restoreDirectory(path, {}, staging_->path(), notes_, drafts_, folders_, media_, this));
        break;
    case ProtectedDirectory:
        observe(BackupRestoreJob::restoreProtectedDirectory(path, password, staging_->path(),
                                                             notes_, drafts_, folders_, media_, this));
        break;
    case Zip:
    case ProtectedZip:
        observe(BackupRestoreJob::restoreArchive(path, format == ProtectedZip ? password : QString(),
                                                  staging_->path(), notes_, drafts_, folders_, media_, this));
        break;
    default: return false;
    }
    return true;
}

void BackupController::observe(StorageJob *job)
{
    job_ = job;
    const auto progress = [this](int done, int total) {
        progress_ = total > 0 ? qBound(0.0, double(done) / total, 1.0) : -1.0;
        emit progressChanged();
    };
    if (auto *exportJob = qobject_cast<BackupExportJob *>(job)) {
        connect(exportJob, &BackupExportJob::phaseChanged, this, &BackupController::updatePhase);
        connect(exportJob, &BackupExportJob::progressChanged, this, progress);
    } else if (auto *restore = qobject_cast<BackupRestoreJob *>(job)) {
        connect(restore, &BackupRestoreJob::phaseChanged, this, &BackupController::updatePhase);
        connect(restore, &BackupRestoreJob::progressChanged, this, progress);
    }
    connect(job, &StorageJob::finished, this, &BackupController::finish, Qt::QueuedConnection);
    updatePhase();
    if (job->isFinished())
        QMetaObject::invokeMethod(this, &BackupController::finish, Qt::QueuedConnection);
}

bool BackupController::previewReady() const
{
    const auto *restore = qobject_cast<BackupRestoreJob *>(job_);
    return restore && !restore->isFinished() && restore->phase() == BackupRestoreJob::AwaitingSelection;
}

bool BackupController::incomplete() const
{
    const auto *restore = qobject_cast<BackupRestoreJob *>(job_);
    return previewReady() && restore->prepared() && !restore->prepared()->inspection().complete;
}

void BackupController::updatePhase()
{
    progress_ = -1;
    if (const auto *job = qobject_cast<BackupExportJob *>(job_)) {
        switch (job->phase()) {
        case BackupExportJob::Collecting: phaseText_ = tr("Collecting notes"); break;
        case BackupExportJob::PreparingMedia: phaseText_ = tr("Preparing attachments"); break;
        case BackupExportJob::Writing: phaseText_ = tr("Writing PTF backup"); break;
        case BackupExportJob::Protecting: phaseText_ = tr("Encrypting backup"); break;
        case BackupExportJob::Archiving: phaseText_ = tr("Creating ZIP archive"); break;
        }
    } else if (const auto *job = qobject_cast<BackupRestoreJob *>(job_)) {
        switch (job->phase()) {
        case BackupRestoreJob::Preparing: phaseText_ = tr("Verifying backup"); break;
        case BackupRestoreJob::Comparing: phaseText_ = tr("Comparing notes"); break;
        case BackupRestoreJob::AwaitingSelection: {
            phaseText_ = tr("Choose notes to recover");
            beginResetModel();
            choices_.clear();
            destinations_ = { QVariantMap { { QStringLiteral("id"), QString() },
                                             { QStringLiteral("name"), tr("Unrouted draft") } } };
            const auto storages = notes_.storages(true);
            for (auto it = storages.cbegin(); it != storages.cend(); ++it) {
                if (it.value() && !it.value()->availableFormats().isEmpty())
                    destinations_.append(QVariantMap { { QStringLiteral("id"), it.key() },
                                                       { QStringLiteral("name"), it.value()->name() } });
            }
            for (qsizetype i = 0; i < job->decisions().size(); ++i)
                choices_.append({ i, BackupRestoreJob::Choice::Skip, {}, {} });
            endResetModel();
            break;
        }
        case BackupRestoreJob::PreparingMedia: phaseText_ = tr("Preparing attachments"); break;
        case BackupRestoreJob::CopyingMedia: phaseText_ = tr("Recovering attachments"); break;
        case BackupRestoreJob::Committing: phaseText_ = tr("Saving recovered drafts"); break;
        case BackupRestoreJob::Unlocking: phaseText_ = tr("Authenticating backup"); break;
        case BackupRestoreJob::Extracting: phaseText_ = tr("Extracting ZIP archive"); break;
        }
    }
    emit progressChanged();
    emit stateChanged();
}

int BackupController::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(choices_.size());
}

QHash<int, QByteArray> BackupController::roleNames() const
{
    return { { TitleRole, "noteTitle" }, { OriginRole, "origin" }, { StatusRole, "comparison" },
             { ActionRole, "recoveryAction" }, { DestinationRole, "destinationIndex" } };
}

QVariant BackupController::data(const QModelIndex &index, int role) const
{
    const auto *job = qobject_cast<BackupRestoreJob *>(job_);
    if (!job || !job->prepared() || !index.isValid() || index.row() < 0 || index.row() >= choices_.size())
        return {};
    const auto &choice = choices_.at(index.row());
    const auto &decision = job->decisions().at(choice.decisionIndex);
    const auto &storage = job->prepared()->storages().at(decision.storageIndex);
    switch (role) {
    case TitleRole: return storage.notes.at(decision.noteIndex).snapshot.title();
    case OriginRole: return storage.displayName.isEmpty() ? storage.storageId : storage.displayName;
    case StatusRole: return decision.status == BackupRestoreDecision::Identical
            ? tr("Identical to the current note") : decision.message;
    case ActionRole: return int(choice.action);
    case DestinationRole:
        for (qsizetype i = 0; i < destinations_.size(); ++i) {
            if (destinations_.at(i).toMap().value(QStringLiteral("id")).toString() == choice.destinationStorageId)
                return int(i);
        }
        return 0;
    default: return {};
    }
}

void BackupController::setAction(int row, int action)
{
    if (!previewReady() || row < 0 || row >= choices_.size()
        || action < BackupRestoreJob::Choice::Skip || action > BackupRestoreJob::Choice::CreateCopy)
        return;
    auto &choice = choices_[row];
    if (choice.action == action)
        return;
    choice.action = static_cast<BackupRestoreJob::Choice::Action>(action);
    emit dataChanged(index(row), index(row), { ActionRole });
}

void BackupController::setDestination(int row, int destination)
{
    if (!previewReady() || row < 0 || row >= choices_.size() || destination < 0 || destination >= destinations_.size())
        return;
    auto &choice = choices_[row];
    const auto id = destinations_.at(destination).toMap().value(QStringLiteral("id")).toString();
    if (choice.destinationStorageId == id)
        return;
    choice.destinationStorageId = id;
    emit dataChanged(index(row), index(row), { DestinationRole });
}

void BackupController::selectAllDrafts()
{
    if (!previewReady())
        return;
    if (choices_.isEmpty())
        return;
    bool changed = false;
    for (auto &choice : choices_) {
        if (choice.action != BackupRestoreJob::Choice::KeepDraft) {
            choice.action = BackupRestoreJob::Choice::KeepDraft;
            changed = true;
        }
    }
    if (changed)
        emit dataChanged(index(0), index(rowCount() - 1), { ActionRole });
}

bool BackupController::apply(bool importFolders, bool acceptIncomplete)
{
    if (!previewReady())
        return false;
    clearMessage();
    const auto error = static_cast<BackupRestoreJob *>(job_)->apply(choices_, importFolders, acceptIncomplete);
    if (error) {
        setMessage(error.message);
        return false;
    }
    emit stateChanged();
    return true;
}

void BackupController::cancel()
{
    if (job_)
        job_->cancel();
}

void BackupController::clearPreview()
{
    beginResetModel();
    choices_.clear();
    destinations_.clear();
    endResetModel();
}

void BackupController::finish()
{
    if (!job_ || !job_->isFinished())
        return;
    if (job_->state() == StorageJob::Succeeded) {
        if (const auto *exportJob = qobject_cast<BackupExportJob *>(job_)) {
            const auto &result = exportJob->result();
            setMessage(result.complete ? tr("Backup completed: %1 notes.").arg(result.notesWritten)
                                       : tr("Incomplete backup: %1 notes, %2 unavailable attachments.")
                                             .arg(result.notesWritten).arg(result.unavailableMedia));
        } else if (const auto *restore = qobject_cast<BackupRestoreJob *>(job_)) {
            setMessage(tr("Recovered %1 drafts; skipped %2 notes. No notes were published.")
                           .arg(restore->result().draftIds.size()).arg(restore->result().skipped));
        }
    } else if (job_->state() == StorageJob::Cancelled) {
        setMessage(tr("Backup operation cancelled."));
    } else {
        auto message = job_->error().message;
        if (const auto *restore = qobject_cast<BackupRestoreJob *>(job_)) {
            const auto &result = restore->result();
            if (result.foldersMerged)
                message += QStringLiteral("\n") + tr("The folder catalog was already merged.");
            if (!result.draftIds.isEmpty())
                message += QStringLiteral("\n") + tr("%1 recovered drafts may remain.").arg(result.draftIds.size());
            if (result.mediaMayRemain)
                message += QStringLiteral("\n") + tr("Unused recovered attachments may remain in the local store.");
        }
        setMessage(message);
    }
    clearPreview();
    delete job_;
    job_ = nullptr;
    staging_.reset();
    phaseText_.clear();
    progress_ = -1;
    emit progressChanged();
    emit stateChanged();
}

void BackupController::setMessage(const QString &message)
{
    if (message_ == message)
        return;
    message_ = message;
    emit messageChanged();
}

void BackupController::clearMessage() { setMessage({}); }

} // namespace AnyKeep
