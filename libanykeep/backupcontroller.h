#ifndef BACKUPCONTROLLER_H
#define BACKUPCONTROLLER_H

#include "activitylog.h"
#include "backuprestorejob.h"
#include <QAbstractListModel>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

namespace AnyKeep {

// UI-facing adapter; jobs retain ownership of verification, staging and recovery.
class ANYKEEP_EXPORT BackupController final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
    Q_PROPERTY(bool previewReady READ previewReady NOTIFY stateChanged)
    Q_PROPERTY(bool incomplete READ incomplete NOTIFY stateChanged)
    Q_PROPERTY(QString message READ message NOTIFY messageChanged)
    Q_PROPERTY(QString phaseText READ phaseText NOTIFY stateChanged)
    Q_PROPERTY(QString exportLog READ exportLog NOTIFY exportLogChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(QVariantList destinations READ destinations NOTIFY stateChanged)
public:
    explicit BackupController(QObject *parent = nullptr);
    BackupController(NoteManager &notes, DraftManager &drafts, FolderCatalogManager &folders,
                     LocalMediaStore &media, const QString &privateParent, QObject *parent = nullptr);
    ~BackupController() override;

    bool busy() const { return job_ != nullptr; }
    bool previewReady() const;
    bool incomplete() const;
    QString message() const { return message_; }
    QString phaseText() const;
    QString exportLog() const { return exportLog_.text(); }
    double progress() const { return progress_; }
    QVariantList destinations() const { return destinations_; }

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // Cheap format identification only. The restore job verifies all contents.
    static BackupFormat detectSource(const QUrl &source);
    Q_INVOKABLE QVariantMap inspectSource(const QUrl &source) const;
    Q_INVOKABLE QString destinationName(const QString &name, bool archive, bool encrypted) const;
    Q_INVOKABLE bool startExport(const QUrl &parent, const QString &name, bool archive, bool encrypted,
                                 const QString &password);
    Q_INVOKABLE bool startDocumentExport(const QUrl &destination, bool encrypted, const QString &password);
    Q_INVOKABLE bool startRestore(const QUrl &source, const QString &password);
    Q_INVOKABLE void setAction(int row, int action);
    Q_INVOKABLE void setDestination(int row, const QString &storageId);
    Q_INVOKABLE void selectAllDrafts();
    Q_INVOKABLE bool apply(bool importFolders, bool acceptIncomplete);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clearMessage();

signals:
    void stateChanged();
    void messageChanged();
    void exportLogChanged();
    void progressChanged();

private:
    enum Role { TitleRole = Qt::UserRole + 1, OriginRole, StatusRole, ActionRole, DestinationRole };
    bool ensureStaging();
    template<typename Job> void observe(Job *job);
    BackupRestoreJob *previewJob() const;
    void updatePhase();
    void finish();
    void setMessage(const QString &message);
    void clearPreview();
    void appendExportLog(const QString &message);
    void clearExportLog();

    NoteManager &notes_;
    DraftManager &drafts_;
    FolderCatalogManager &folders_;
    LocalMediaStore &media_;
    QString privateParent_;
    StorageJob *job_ { nullptr };
    QList<BackupRestoreJob::Choice> choices_;
    QVariantList destinations_;
    QString message_;
    ActivityLog exportLog_;
    double progress_ { -1 };
};

} // namespace AnyKeep
#endif // BACKUPCONTROLLER_H
