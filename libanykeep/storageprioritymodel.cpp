#include "storageprioritymodel.h"
#include "settingscontroller.h"

#include "draftmanager.h"
#include "filestorage.h"
#include "utils.h"
#include <QUuid>
#include "notemanager.h"
#include "storageiconimageprovider.h"

#include <QColor>
#include <QDataStream>
#include <QGuiApplication>
#include <QIODevice>
#include <QMimeData>
#include <QPalette>
#include <algorithm>
#include <utility>

namespace AnyKeep {

namespace {
    constexpr auto MimeType = "application/anykeep.storage.id";
}

StoragePriorityModel::StoragePriorityModel(QObject *parent) : QAbstractListModel(parent)
{
    resetFromManager();
    connect(NoteManager::instance(), &NoteManager::storageAdded, this, [this](const NoteStorage::Ptr &storage) {
        const auto id = storage->systemName();
        const int current = rowForStorage(id);
        if (current >= 0) {
            emit dataChanged(index(current), index(current));
            return;
        }
        if (removals_.contains(id))
            return;
        int row = 0;
        for (const auto &candidate : NoteManager::instance()->prioritizedStorages(true)) {
            if (candidate == storage)
                break;
            if (candidate && rowForStorage(candidate->systemName()) >= 0)
                ++row;
        }
        beginInsertRows({}, row, row);
        items_.insert(row, Item { id, storage->name() });
        endInsertRows();
    });
    connect(NoteManager::instance(), &NoteManager::storageRemoved, this, [this](const NoteStorage::Ptr &storage) {
        const int row = rowForStorage(storage->systemName());
        if (row < 0)
            return;
        beginRemoveRows({}, row, row);
        items_.removeAt(row);
        endRemoveRows();
    });
    connect(NoteManager::instance(), &NoteManager::storageChanged, this, [this](const NoteStorage::Ptr &storage) {
        const int row = storage ? rowForStorage(storage->systemName()) : -1;
        if (row >= 0)
            emit dataChanged(index(row), index(row));
    });
    connect(NoteManager::instance(), &NoteManager::storageOrderChanged, this, [this] {
        if (!additions_.isEmpty() || !removals_.isEmpty())
            return;
        QStringList desired;
        for (const auto &storage : NoteManager::instance()->prioritizedStorages(true)) {
            if (storage)
                desired.append(storage->systemName());
        }

        const auto current = priorityList();
        if (desired == current)
            return; // moveStorage() already notified this view before persisting.

        auto sortedCurrent = current;
        auto sortedDesired = desired;
        sortedCurrent.sort();
        sortedDesired.sort();
        if (sortedCurrent != sortedDesired) {
            // A genuinely different set of storages needs reconciliation.
            beginResetModel();
            resetFromManager();
            endResetModel();
            return;
        }

        // A different view may have committed one move. Match that exact
        // move rather than shifting every intervening delegate separately.
        int first = 0;
        while (current.at(first) == desired.at(first))
            ++first;
        const int oldDestination = desired.indexOf(current.at(first));
        auto candidate = current;
        candidate.move(first, oldDestination);
        if (candidate == desired) {
            reorderStorage(first, oldDestination);
            return;
        }
        const int oldSource = current.indexOf(desired.at(first));
        candidate = current;
        candidate.move(oldSource, first);
        if (candidate == desired) {
            reorderStorage(oldSource, first);
            return;
        }

        // For a newly accepted multi-row order, preserve every row identity.
        for (int row = first; row < desired.size(); ++row) {
            const int source = rowForStorage(desired.at(row));
            if (source != row)
                reorderStorage(source, row);
        }
    });
}

int StoragePriorityModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : items_.count(); }

QVariant StoragePriorityModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= items_.size())
        return {};

    const auto &item    = items_.at(index.row());
    const auto  storage = NoteManager::instance()->storages(true).value(item.storageId);
    switch (role) {
    case Qt::DisplayRole:
    case NameRole:
        return item.name;
    case Qt::DecorationRole:
    case IconRole:
        return storage ? storage->storageIcon() : QIcon();
    case Qt::ToolTipRole:
    case TooltipRole:
        return storage ? storage->tooltip() : QString();
    case Qt::ForegroundRole: {
        QColor color = qGuiApp ? qGuiApp->palette().color(QPalette::WindowText) : QColor(Qt::black);
        if (storage && !storage->isAccessible())
            color.setAlpha(128);
        return color;
    }
    case PendingRole:
        return !storage;
    case ExtraInstanceRole:
        return !storage || NoteManager::instance()->storageType(item.storageId) != item.storageId;
    case DirectoryRole:
        if (auto *file = qobject_cast<FileStorage *>(storage.data()))
            return file->customStoragePath();
        for (const auto &pending : additions_) {
            if (pending.id == item.storageId)
                return pending.directory;
        }
        return QString();
    case StorageIdRole:
        return item.storageId;
    case IconSourceRole:
        if (!storage) {
            for (const auto &pending : additions_) {
                if (pending.id == item.storageId)
                    return storageIconSource(pending.type);
            }
        }
        return storageIconSource(item.storageId);
    case AccessibleRole:
        return storage ? storage->isAccessible() : false;
    case ConnectivityRole:
        return storage ? int(storage->connectivityState()) : int(NoteStorage::ConnectivityState::NotApplicable);
    case ConnectivityTextRole: {
        if (!storage)
            return QString();
        switch (storage->connectivityState()) {
        case NoteStorage::ConnectivityState::NotApplicable: return QString();
        case NoteStorage::ConnectivityState::Offline: return tr("Offline");
        case NoteStorage::ConnectivityState::Connecting: return tr("Reconnecting");
        case NoteStorage::ConnectivityState::Online: return tr("Online");
        case NoteStorage::ConnectivityState::Error: return tr("Needs attention");
        }
        return QString();
    }
    case ConfigurableRole:
        return storage ? storage->isConfigurable() : pendingSetups_.contains(item.storageId);
    default:
        return {};
    }
}

Qt::ItemFlags StoragePriorityModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags flags = QAbstractListModel::flags(index) & ~(Qt::ItemIsDropEnabled | Qt::ItemIsEditable);
    if (index.isValid())
        return flags | Qt::ItemIsDragEnabled;
    return flags | Qt::ItemIsDropEnabled;
}

QHash<int, QByteArray> StoragePriorityModel::roleNames() const
{
    return {
        { StorageIdRole, "storageId" },       { NameRole, "name" },       { AccessibleRole, "accessible" },
        { ConfigurableRole, "configurable" }, { TooltipRole, "tooltip" }, { IconRole, "icon" },
        { IconSourceRole, "iconSource" }, { ConnectivityRole, "connectivityState" },
        { ConnectivityTextRole, "connectivityText" }, { ExtraInstanceRole, "extraInstance" },
        { DirectoryRole, "storageDirectory" }, { PendingRole, "pendingInstance" },
    };
}

QStringList StoragePriorityModel::mimeTypes() const { return { QLatin1String(MimeType) }; }

QMimeData *StoragePriorityModel::mimeData(const QModelIndexList &indexes) const
{
    if (indexes.isEmpty())
        return nullptr;

    const auto row = indexes.first().row();
    if (row < 0 || row >= items_.size())
        return nullptr;

    auto       *mimeData = new QMimeData();
    QByteArray  encodedData;
    QDataStream out(&encodedData, QIODevice::WriteOnly);
    out << items_.at(row).storageId;
    mimeData->setData(QLatin1String(MimeType), encodedData);
    return mimeData;
}

bool StoragePriorityModel::dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column,
                                        const QModelIndex &parent)
{
    Q_UNUSED(column)

    if (action == Qt::IgnoreAction)
        return true;
    if (action != Qt::MoveAction || !data->hasFormat(QLatin1String(MimeType)))
        return false;

    QString     storageId;
    QByteArray  encodedData = data->data(QLatin1String(MimeType));
    QDataStream in(&encodedData, QIODevice::ReadOnly);
    in >> storageId;

    const auto sourceRow = rowForStorage(storageId);
    if (sourceRow < 0)
        return false;

    int destinationRow = row;
    if (destinationRow < 0)
        destinationRow = parent.isValid() ? parent.row() : items_.size();
    return moveRows({}, sourceRow, 1, {}, destinationRow);
}

Qt::DropActions StoragePriorityModel::supportedDragActions() const { return Qt::MoveAction; }

Qt::DropActions StoragePriorityModel::supportedDropActions() const { return Qt::MoveAction; }

bool StoragePriorityModel::moveRows(const QModelIndex &sourceParent, int sourceRow, int count,
                                    const QModelIndex &destinationParent, int destinationChild)
{
    if (sourceParent.isValid() || destinationParent.isValid() || count != 1 || sourceRow < 0
        || sourceRow >= items_.size() || destinationChild < 0 || destinationChild > items_.size()
        || destinationChild == sourceRow || destinationChild == sourceRow + 1) {
        return false;
    }

    beginMoveRows(sourceParent, sourceRow, sourceRow, destinationParent, destinationChild);
    items_.move(sourceRow, destinationChild > sourceRow ? destinationChild - 1 : destinationChild);
    endMoveRows();
    return true;
}

QString StoragePriorityModel::storageId(const QModelIndex &index) const
{
    return index.isValid() && index.row() >= 0 && index.row() < items_.size() ? items_.at(index.row()).storageId
                                                                              : QString();
}

QStringList StoragePriorityModel::priorityList() const
{
    QStringList priorities;
    priorities.reserve(items_.size());
    for (const auto &item : items_)
        priorities.append(item.storageId);
    return priorities;
}

bool StoragePriorityModel::moveStorage(int sourceRow, int destinationRow)
{
    if (!reorderStorage(sourceRow, destinationRow))
        return false;

    NoteManager::instance()->setPriorities(priorityList());
    return true;
}

bool StoragePriorityModel::reorderStorage(int sourceRow, int destinationRow)
{
    if (sourceRow < 0 || sourceRow >= items_.size() || destinationRow < 0 || destinationRow >= items_.size()
        || sourceRow == destinationRow) {
        return false;
    }

    // moveRows() receives the insertion point before the source row is
    // removed, while this API receives the desired final row.
    const int destinationChild = destinationRow > sourceRow ? destinationRow + 1 : destinationRow;
    return moveRows({}, sourceRow, 1, {}, destinationChild);
}

bool StoragePriorityModel::moveStorageById(const QString &sourceStorageId, const QString &destinationStorageId)
{
    return moveStorage(rowForStorage(sourceStorageId), rowForStorage(destinationStorageId));
}

bool StoragePriorityModel::moveStorageToRow(const QString &sourceStorageId, int destinationRow)
{
    return moveStorage(rowForStorage(sourceStorageId), destinationRow);
}

QVariantList StoragePriorityModel::storageTypes() const
{
    QVariantList result;
    auto *manager = NoteManager::instance();
    const auto types = manager->storageTypes();
    for (const auto &type : types) {
        const auto primary = manager->storage(type);
        if (!primary)
            continue;
        result.append(QVariantMap { { "id", type }, { "name", primary->name() },
                                    { "iconSource", storageIconSource(type) },
                                    { "local", qobject_cast<FileStorage *>(primary.data()) != nullptr } });
    }
    const auto saved = StorageInstance::configured(true);
    for (const auto &item : saved) {
        if (!item.connected && types.contains(item.type) && rowForStorage(item.id) < 0) {
            result.append(QVariantMap { { "id", item.id }, { "name", tr("Reconnect %1").arg(item.label) },
                                        { "iconSource", storageIconSource(item.type) },
                                        { "local", false }, { "reconnect", true } });
        }
    }
    return result;
}

QObject *StoragePriorityModel::beginSetup(const QString &type)
{
    cancelSetup();
    const auto primary = NoteManager::instance()->storage(type);
    if (!primary || !NoteManager::instance()->storageTypes().contains(type))
        return nullptr;
    setupType_ = type;
    setup_ = primary->createInstanceSetup(this);
    return setup_.controller;
}

QObject *StoragePriorityModel::pendingSetup(const QString &id) const
{
    return pendingSetups_.value(id).controller;
}

void StoragePriorityModel::cancelSetup()
{
    if (setup_.controller)
        setup_.controller->deleteLater();
    setup_ = {};
    setupType_.clear();
}

QString StoragePriorityModel::validateDirectory(const QString &path) const
{
    const QFileInfo dir(path);
    if (path.isEmpty() || !dir.isDir() || !dir.isReadable() || !dir.isWritable() || dir.canonicalFilePath() != path || QDir(path).isRoot())
        return tr("Choose an existing readable and writable folder.");
    const auto storages = NoteManager::instance()->storages(true);
    for (const auto &storage : storages) {
        auto *file = qobject_cast<FileStorage *>(storage.data());
        if (file && (FileStorage::overlapsDirectory(path, file->customStoragePath())
                     || FileStorage::overlapsDirectory(path, file->findStorageDir())))
            return tr("This folder overlaps an existing storage.");
    }
    const auto instances = StorageInstance::configured();
    for (const auto &instance : instances) {
        if (FileStorage::overlapsDirectory(path, instance.directory))
            return tr("This folder overlaps an existing storage.");
    }
    return {};
}

QString StoragePriorityModel::addInstance(const QString &type, const QString &label, const QUrl &directory, bool immediate)
{
    auto *manager = NoteManager::instance();
    StorageInstance item { type, QUuid::createUuid().toString(QUuid::WithoutBraces), label.trimmed(), {} };
    const auto saved = StorageInstance::configured(true);
    for (const auto &previous : saved) {
        if (!previous.connected && previous.id == type) {
            item = previous;
            item.connected = true;
            if (!label.trimmed().isEmpty())
                item.label = label.trimmed();
            break;
        }
    }
    const auto primary = manager->storage(item.type);
    if (!primary || !manager->storageTypes().contains(item.type))
        return tr("The storage provider is unavailable.");
    if (type == item.type && qobject_cast<FileStorage *>(primary.data())) {
#ifdef Q_OS_ANDROID
        Q_UNUSED(directory)
        item.directory = QDir(Utils::anykeepDataDir()).filePath(QStringLiteral("local-storages/") + item.id);
#else
        if (!directory.isLocalFile() || !QDir::isAbsolutePath(directory.toLocalFile()))
            return tr("Choose a local folder.");
        item.directory = QFileInfo(directory.toLocalFile()).canonicalFilePath();
        if (const auto error = validateDirectory(item.directory); !error.isEmpty())
            return error;
        if (item.label.isEmpty())
            item.label = QDir(item.directory).dirName();
        // Reattachment restores the routing identity for this provider and path.
        static const QUuid ns(QStringLiteral("{71fe478c-0ae7-4767-ae7c-48421d251cb5}"));
        item.id = QUuid::createUuidV5(ns, (type + QLatin1Char('/') + item.directory).toUtf8()).toString(QUuid::WithoutBraces);
#endif
    }
    for (const auto &other : std::as_const(additions_)) {
        if (item.id == other.id || FileStorage::overlapsDirectory(item.directory, other.directory))
            return tr("This storage has already been added.");
    }
    if (item.label.isEmpty())
        return tr("Enter a storage name.");
    for (const auto &existing : std::as_const(items_)) {
        if (existing.name.compare(item.label, Qt::CaseInsensitive) == 0)
            return tr("Choose a different storage name.");
    }
    if (type == item.type && !qobject_cast<FileStorage *>(primary.data())) {
        if (setupType_ != type)
            beginSetup(type);
        if (setup_.controller) {
            if (!setup_.controller->apply())
                return setup_.controller->errorString();
            pendingSetups_.insert(item.id, std::exchange(setup_, NoteStorage::InstanceSetup {}));
            setupType_.clear();
        }
    }
    const int row = rowCount();
    beginInsertRows({}, row, row);
    additions_.append(item);
    items_.append({ item.id, item.label });
    endInsertRows();
    if (immediate) {
        if (const auto error = applyInstances(); !error.isEmpty()) {
            setup_ = pendingSetups_.take(item.id);
            setupType_ = type;
            detachInstance(item.id, false);
            return error;
        }
        manager->setPriorities(priorityList());
    }
    return {};
}

QString StoragePriorityModel::detachInstance(const QString &id, bool immediate)
{
    const int row = rowForStorage(id);
    if (row < 0)
        return tr("Storage not found.");
    const auto pending = std::find_if(additions_.begin(), additions_.end(), [&](const auto &item) { return item.id == id; });
    if (pending == additions_.end() && NoteManager::instance()->storageType(id) == id)
        return tr("The primary storage cannot be disconnected.");
    if (immediate && pending == additions_.end()) {
        removals_.append(id);
        if (const auto error = applyInstances(); !error.isEmpty()) {
            removals_.removeAll(id);
            return error;
        }
        // storageRemoved has already removed the row.
        NoteManager::instance()->setPriorities(priorityList());
        return {};
    }
    beginRemoveRows({}, row, row);
    if (pending != additions_.end()) {
        if (auto *controller = pendingSetups_.take(id).controller)
            controller->deleteLater();
        additions_.erase(pending);
    } else
        removals_.append(id);
    items_.removeAt(row);
    endRemoveRows();
    return {};
}

QString StoragePriorityModel::applyInstances()
{
    if (additions_.isEmpty() && removals_.isEmpty())
        return {};
    auto *manager = NoteManager::instance();
    if (!removals_.isEmpty()) {
        const auto drafts = DraftManager::instance()->backupRecords();
        if (!drafts)
            return tr("Cannot check pending changes before disconnecting the storage.");
        for (const auto &draft : drafts.value) {
            if (removals_.contains(draft.storageId) || removals_.contains(draft.removeSourceStorageId))
                return tr("Close open notes and finish pending changes before disconnecting this storage.");
        }
    }
    auto instances = StorageInstance::configured(true);
    for (auto &item : instances) {
        if (removals_.contains(item.id))
            item.connected = false;
    }
    QSet<QString> types;
    for (const auto &item : std::as_const(additions_)) {
        if (!manager->storageTypes().contains(item.type) || manager->storage(item.id))
            return tr("The storage provider or its configuration has changed.");
        if (!item.directory.isEmpty()) {
#ifdef Q_OS_ANDROID
            if (!QDir().mkpath(item.directory))
                return tr("Cannot create the private notes folder.");
#else
            if (const auto error = validateDirectory(item.directory); !error.isEmpty())
                return error;
#endif
        }
        instances.removeIf([&item](const auto &old) { return old.id == item.id; });
        instances.append(item);
        types.insert(item.type);
    }
    if (!StorageInstance::save(instances))
        return tr("Cannot save storage settings.");
    for (const auto &item : std::as_const(additions_)) {
        const auto setup = pendingSetups_.take(item.id);
        if (setup.controller) {
            setup.save(item);
            setup.controller->deleteLater();
        }
    }
    const auto removed = std::exchange(removals_, QStringList());
    for (const auto &id : removed)
        manager->unregisterStorage(manager->storage(id));
    for (const auto &type : types)
        manager->registerConfiguredStorages(type);
    additions_.clear();
    return {};
}

void StoragePriorityModel::resetFromManager()
{
    items_.clear();
    for (const auto &storage : NoteManager::instance()->prioritizedStorages(true)) {
        if (storage)
            items_.append({ storage->systemName(), storage->name() });
    }
}

int StoragePriorityModel::rowForStorage(const QString &storageId) const
{
    for (int row = 0; row < items_.size(); ++row) {
        if (items_.at(row).storageId == storageId)
            return row;
    }
    return -1;
}

} // namespace AnyKeep
