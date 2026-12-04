#include "backupcontroller.h"

#include "backupexportjob.h"
#include "backupdocument.h"
#include "backupstaging.h"
#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "localmediastore.h"
#include "notemanager.h"
#include "protectedbackup.h"
#include "utils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTime>

namespace AnyKeep {

BackupController::BackupController(QObject *parent) :
    BackupController(*NoteManager::instance(), *DraftManager::instance(), *FolderCatalogManager::instance(),
                     *LocalMediaStore::instance(), BackupStaging::profilePath(), parent)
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
    // Jobs join their workers on destruction.
    delete job_;
}

BackupFormat BackupController::detectSource(const QUrl &source)
{
    const auto path = source.isLocalFile() ? source.toLocalFile() : source.toString(QUrl::FullyEncoded);
    if (!source.isLocalFile() && !BackupDocument::isUri(path))
        return BackupFormat::Unknown;
    if (BackupDocument::isTreeUri(path)) {
        const auto format = BackupDocument::directoryFormat(path);
        if (format != BackupFormat::Unknown)
            return format;
    }
    const QFileInfo info(path);
    if (source.isLocalFile() && (info.isSymLink() || !info.isReadable()))
        return BackupFormat::Unknown;
    if (source.isLocalFile() && info.isDir()) {
        const QDir dir(info.absoluteFilePath());
        const bool plain = QFileInfo::exists(dir.filePath(QStringLiteral("manifest.json")));
        const bool encrypted = QFileInfo::exists(dir.filePath(QStringLiteral("header.json")));
        return plain == encrypted ? BackupFormat::Unknown : (plain ? BackupFormat::PlainDirectory : BackupFormat::ProtectedDirectory);
    }
    if (source.isLocalFile() && !info.isFile())
        return BackupFormat::Unknown;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return BackupFormat::Unknown;
    const auto magic = file.read(4);
    if (ProtectedBackup::hasArchiveMagic(magic))
        return BackupFormat::ProtectedZip;
    return magic == QByteArray::fromHex("504b0304") ? BackupFormat::Zip : BackupFormat::Unknown;
}

QVariantMap BackupController::inspectSource(const QUrl &source) const
{
    const auto format = detectSource(source);
    QString description;
    switch (format) {
    case BackupFormat::PlainDirectory: description = tr("PTF directory"); break;
    case BackupFormat::ProtectedDirectory: description = tr("Encrypted PTF directory"); break;
    case BackupFormat::Zip: description = tr("ZIP archive"); break;
    case BackupFormat::ProtectedZip: description = tr("Encrypted ZIP archive"); break;
    default: description = tr("Unknown backup format"); break;
    }
    return { { QStringLiteral("valid"), format != BackupFormat::Unknown },
             { QStringLiteral("encrypted"), backupIsEncrypted(format) },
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
    const QFileInfo info(privateParent_);
    if (!privateParent_.isEmpty() && info.isDir() && !info.isSymLink() && !info.isJunction())
        return true;
    setMessage(tr("Could not create the private backup staging parent."));
    return false;
}

bool BackupController::startExport(const QUrl &parent, const QString &name, bool archive, bool encrypted,
                                   const QString &password)
{
    if (busy())
        return false;
    clearMessage();
    const auto fileName = destinationName(name, archive, encrypted);
    if (fileName.isEmpty()
        || fileName == QStringLiteral(".") || fileName == QStringLiteral("..")
        || Utils::portableFileName(fileName) != fileName) {
        setMessage(tr("Choose a valid backup name."));
        return false;
    }
    const auto parentPath = parent.toString(QUrl::FullyEncoded);
    if (!archive && BackupDocument::isTreeUri(parentPath)) {
        if (!ensureStaging())
            return false;
        observe(BackupExportJob::exportBackup(parentPath, backupFormat(false, encrypted),
                                              privateParent_, password, notes_, drafts_, folders_, media_, this, fileName));
        return true;
    }
    if (!parent.isLocalFile() || !QFileInfo(parent.toLocalFile()).isDir()) {
        setMessage(tr("Choose a local destination folder."));
        return false;
    }
    const auto privateRoot = QFileInfo(privateParent_).canonicalFilePath();
    if (!privateParent_.isEmpty() && !privateRoot.isEmpty()) {
        const auto relative = QDir(privateRoot).relativeFilePath(QDir(parent.toLocalFile()).canonicalPath());
        if (!QDir::isAbsolutePath(relative) && relative != QStringLiteral("..")
            && !relative.startsWith(QStringLiteral("../"))) {
            setMessage(tr("Choose a destination outside the private backup staging directory."));
            return false;
        }
    }
    const auto target = QDir(parent.toLocalFile()).filePath(fileName);
    const QFileInfo info(target);
    if (info.exists() || info.isSymLink()) {
        setMessage(tr("The backup destination already exists. Choose a new name."));
        return false;
    }
    if ((archive || encrypted) && !ensureStaging())
        return false;
    observe(BackupExportJob::exportBackup(target, backupFormat(archive, encrypted),
                                           privateParent_, password,
                                           notes_, drafts_, folders_, media_, this));
    return true;
}

bool BackupController::startDocumentExport(const QUrl &destination, bool encrypted, const QString &password)
{
    if (busy())
        return false;
    clearMessage();
    const auto path = destination.toString(QUrl::FullyEncoded);
    if (!BackupDocument::isUri(path) || !ensureStaging())
        return false;
    observe(BackupExportJob::exportBackup(path, backupFormat(true, encrypted),
                                          privateParent_, password, notes_, drafts_, folders_, media_, this));
    return true;
}

bool BackupController::startRestore(const QUrl &source, const QString &password)
{
    if (busy())
        return false;
    clearMessage();
    const auto format = detectSource(source);
    if (format == BackupFormat::Unknown) {
        setMessage(tr("Choose a supported backup file or directory."));
        return false;
    }
    if (!ensureStaging())
        return false;
    observe(BackupRestoreJob::restoreBackup(source.isLocalFile() ? source.toLocalFile() : source.toString(QUrl::FullyEncoded),
                                             format, privateParent_, password,
                                             notes_, drafts_, folders_, media_, this));
    return true;
}

template<typename Job>
void BackupController::observe(Job *job)
{
    job_ = job;
    if (auto *exportJob = qobject_cast<BackupExportJob *>(job)) {
        clearExportLog();
        connect(exportJob, &BackupExportJob::activity, this, &BackupController::appendExportLog);
    }
    connect(job, &Job::phaseChanged, this, &BackupController::updatePhase);
    connect(job, &Job::progressChanged, this, [this](int done, int total) {
        const double next = total > 0 ? qBound(0.0, double(done) / total, 1.0) : -1.0;
        if (const auto *exportJob = qobject_cast<BackupExportJob *>(job_); exportJob && next != progress_ && total > 0) {
            if (exportJob->phase() == BackupExportJob::Writing)
                appendExportLog(done < total ? tr("Writing note %1 of %2, including attachments").arg(done + 1).arg(total)
                                            : tr("Written %1 notes").arg(done));
            else if (exportJob->phase() == BackupExportJob::Protecting)
                appendExportLog(tr("Encryption progress: %1 of %2").arg(done).arg(total));
        }
        progress_ = next;
        emit progressChanged();
    });
    connect(job, &StorageJob::finished, this, &BackupController::finish, Qt::QueuedConnection);
    updatePhase();
    if (job->isFinished())
        QMetaObject::invokeMethod(this, &BackupController::finish, Qt::QueuedConnection);
}

BackupRestoreJob *BackupController::previewJob() const
{
    auto *job = qobject_cast<BackupRestoreJob *>(job_);
    return job && !job->isFinished() && job->phase() == BackupRestoreJob::AwaitingSelection ? job : nullptr;
}

bool BackupController::previewReady() const { return previewJob() != nullptr; }

bool BackupController::incomplete() const
{
    const auto *job = previewJob();
    return job && !job->prepared()->inspection().complete;
}

QString BackupController::phaseText() const
{
    if (const auto *job = qobject_cast<BackupExportJob *>(job_)) {
        switch (job->phase()) {
        case BackupExportJob::Collecting: return tr("Collecting notes from storages");
        case BackupExportJob::PreparingMedia: return tr("Initializing local media storage");
        case BackupExportJob::Writing: return tr("Writing PTF backup");
        case BackupExportJob::Protecting: return tr("Encrypting backup");
        case BackupExportJob::Archiving: return tr("Creating ZIP archive");
        case BackupExportJob::Transferring: return tr("Writing and verifying the external document");
        }
    } else if (const auto *job = qobject_cast<BackupRestoreJob *>(job_)) {
        switch (job->phase()) {
        case BackupRestoreJob::Preparing: return tr("Verifying backup");
        case BackupRestoreJob::Comparing: return tr("Comparing notes");
        case BackupRestoreJob::AwaitingSelection: return tr("Choose notes to recover");
        case BackupRestoreJob::PreparingMedia: return tr("Preparing attachments");
        case BackupRestoreJob::CopyingMedia: return tr("Recovering attachments");
        case BackupRestoreJob::Committing: return tr("Saving recovered drafts");
        case BackupRestoreJob::Unlocking: return tr("Authenticating backup");
        case BackupRestoreJob::Extracting: return tr("Extracting ZIP archive");
        case BackupRestoreJob::Transferring: return tr("Reading the external document");
        }
    }
    return {};
}

void BackupController::updatePhase()
{
    progress_ = -1;
    if (qobject_cast<BackupExportJob *>(job_))
        appendExportLog(phaseText());
    if (const auto *job = previewJob()) {
        beginResetModel();
        choices_ = QList<BackupRestoreJob::Choice>(job->decisions().size());
        destinations_ = { QVariantMap { { QStringLiteral("id"), QString() },
                                         { QStringLiteral("name"), tr("Unrouted draft") } } };
        const auto storages = notes_.storages(true);
        for (auto it = storages.cbegin(); it != storages.cend(); ++it) {
            if (it.value() && !it.value()->availableFormats().isEmpty())
                destinations_.append(QVariantMap { { QStringLiteral("id"), it.key() },
                                                   { QStringLiteral("name"), it.value()->name() } });
        }
        endResetModel();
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
             { ActionRole, "recoveryAction" }, { DestinationRole, "destinationStorageId" } };
}

QVariant BackupController::data(const QModelIndex &index, int role) const
{
    const auto *job = qobject_cast<BackupRestoreJob *>(job_);
    if (!job || !job->prepared() || !index.isValid() || index.row() < 0 || index.row() >= choices_.size())
        return {};
    const auto &choice = choices_.at(index.row());
    const auto &decision = job->decisions().at(index.row());
    const auto &storage = job->prepared()->storages().at(decision.storageIndex);
    switch (role) {
    case TitleRole: return storage.notes.at(decision.noteIndex).snapshot.title();
    case OriginRole: return storage.displayName.isEmpty() ? storage.storageId : storage.displayName;
    case StatusRole: return decision.status == BackupRestoreDecision::Identical
            ? tr("Identical to the current note") : decision.message;
    case ActionRole: return int(choice.action);
    case DestinationRole: return choice.destinationStorageId;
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

void BackupController::setDestination(int row, const QString &storageId)
{
    if (!previewReady() || row < 0 || row >= choices_.size())
        return;
    auto &choice = choices_[row];
    if (choice.destinationStorageId == storageId)
        return;
    choice.destinationStorageId = storageId;
    emit dataChanged(index(row), index(row), { DestinationRole });
}

void BackupController::selectAllDrafts()
{
    if (!previewReady() || choices_.isEmpty())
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
    auto *job = previewJob();
    if (!job)
        return false;
    clearMessage();
    const auto error = job->apply(choices_, importFolders, acceptIncomplete);
    if (error) {
        setMessage(error.message);
        return false;
    }
    return true;
}

void BackupController::cancel()
{
    if (job_)
        job_->cancel();
}

void BackupController::clearPreview()
{
    if (destinations_.isEmpty())
        return;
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
    if (qobject_cast<BackupExportJob *>(job_))
        appendExportLog(message_);
    clearPreview();
    delete job_;
    job_ = nullptr;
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

void BackupController::appendExportLog(const QString &message)
{
    if (message.isEmpty())
        return;
    // Keep the latest activity available after the job finishes, without
    // retaining an unbounded history for large storages.
    constexpr qsizetype maxEntries = 500;
    if (exportLog_.size() >= maxEntries)
        exportLog_.removeFirst();
    exportLog_.append(QStringLiteral("[%1] %2").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), message));
    emit exportLogChanged();
}

void BackupController::clearExportLog()
{
    if (exportLog_.isEmpty())
        return;
    exportLog_.clear();
    emit exportLogChanged();
}

void BackupController::clearMessage() { setMessage({}); }

} // namespace AnyKeep
