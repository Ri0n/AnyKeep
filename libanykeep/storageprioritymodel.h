#ifndef STORAGEPRIORITYMODEL_H
#define STORAGEPRIORITYMODEL_H

#include "anykeep_export.h"
#include "notestorage.h"

#include <QAbstractListModel>

namespace AnyKeep {

class ANYKEEP_EXPORT StoragePriorityModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role {
        StorageIdRole = Qt::UserRole + 1,
        NameRole,
        AccessibleRole,
        ConfigurableRole,
        TooltipRole,
        IconRole,
        IconSourceRole,
        ConnectivityRole,
        ConnectivityTextRole,
        ExtraInstanceRole,
        DirectoryRole,
        PendingRole,
    };
    Q_ENUM(Role)

    explicit StoragePriorityModel(QObject *parent = nullptr);

    int                    rowCount(const QModelIndex &parent = {}) const override;
    QVariant               data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags          flags(const QModelIndex &index) const override;
    QHash<int, QByteArray> roleNames() const override;
    QStringList            mimeTypes() const override;
    QMimeData             *mimeData(const QModelIndexList &indexes) const override;
    bool                   dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column,
                                        const QModelIndex &parent) override;
    Qt::DropActions        supportedDragActions() const override;
    Qt::DropActions        supportedDropActions() const override;
    bool moveRows(const QModelIndex &sourceParent, int sourceRow, int count, const QModelIndex &destinationParent,
                  int destinationChild) override;

    QString     storageId(const QModelIndex &index) const;
    QStringList priorityList() const;

    // Touch UIs cannot rely on QAbstractItemView's internal drag-and-drop.
    // Move to the requested final row and persist the new storage priority.
    Q_INVOKABLE bool moveStorage(int sourceRow, int destinationRow);
    Q_INVOKABLE bool moveStorageById(const QString &sourceStorageId, const QString &destinationStorageId);
    Q_INVOKABLE bool moveStorageToRow(const QString &sourceStorageId, int destinationRow);
    Q_INVOKABLE QVariantList storageTypes() const;
    Q_INVOKABLE QObject *beginSetup(const QString &type);
    Q_INVOKABLE QObject *pendingSetup(const QString &id) const;
    Q_INVOKABLE void cancelSetup();
    Q_INVOKABLE QString addInstance(const QString &type, const QString &label, const QUrl &directory, bool immediate);
    Q_INVOKABLE QString detachInstance(const QString &id, bool immediate);
    Q_INVOKABLE QString applyInstances();

    // The desktop Options dialog persists its working order only on accept.
    Q_INVOKABLE bool reorderStorage(int sourceRow, int destinationRow);

private:
    struct Item {
        QString storageId;
        QString name;
    };

    void resetFromManager();
    int  rowForStorage(const QString &storageId) const;

    QString validateDirectory(const QString &path) const;
    QList<Item> items_;
    QList<StorageInstance> additions_;
    QStringList removals_;
    QString setupType_;
    NoteStorage::InstanceSetup setup_;
    QHash<QString, NoteStorage::InstanceSetup> pendingSetups_;
};

} // namespace AnyKeep

#endif // STORAGEPRIORITYMODEL_H
