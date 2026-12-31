#include "mediagarbagecollector.h"

#include "filedraftstore.h"
#include "fileremotecachestore.h"
#include "localdatakeystore.h"
#include "notemanager.h"
#include "ptfstorage.h"
#include "storagefiles.h"
#include "utils.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QDir>
#include <QMetaObject>
#include <QLocale>
#include <QMimeDatabase>
#include <QUuid>
#include <QLoggingCategory>

#include <algorithm>
#include <limits>
#include <utility>

namespace AnyKeep {
namespace {
    Q_LOGGING_CATEGORY(logMediaCollection, "anykeep.media.gc")
    constexpr int RetryDelayMs         = 2000;
    constexpr int DeferredRetryDelayMs = 60000;
    constexpr int MaximumRetries       = 3;

    QString markProfile(const QString &profile, const QByteArray &key,
                        const QList<MediaGarbageCollector::Provider> &providers, LocalMediaReachability &marked)
    {
        const QDir root(profile);
        if (const auto error = FileDraftStore(root.filePath(QStringLiteral("drafts")), key).markMedia(marked))
            return error.message;
        QHash<QString, QString> activeCaches;
        if (marked.inspecting()) {
            for (const auto &provider : providers) {
                if (!provider.activeCachePath.isEmpty() && !provider.storageId.isEmpty())
                    activeCaches.insert(provider.activeCachePath, provider.storageId);
            }
        }
        if (const auto error = FileRemoteCacheStore::markProfileMedia(profile, key, marked, activeCaches))
            return error.message;
        if (const auto error = PTFStorage::markProfileMedia(profile, marked); !error.isEmpty())
            return error;

        QString       error;
        QSet<QString> visited;
        const bool    complete = StorageFiles::visit(profile, false, [&](const QFileInfo &entry) {
            const auto name = entry.fileName();
            if (name.startsWith(QLatin1String("drafts-unrecoverable-"))) {
                error = FileDraftStore(entry.absoluteFilePath(), key).markMedia(marked, false).message;
                return error.isEmpty();
            }
            if (name == QLatin1String("lost-key-backup") || name == QLatin1String(".omemo-key-reset")) {
                // A key reset may have been interrupted with ownership records
                // still staged. Leave those records and the media intact.
                return StorageFiles::visit(entry.absoluteFilePath(), false, [](const QFileInfo &) { return false; });
            }
            // Older installations keep these provider manifests at profile level.
            // A disabled or missing reader must not turn them into an empty set.
            if (!name.endsWith(QLatin1String(".jinglepub"), Qt::CaseInsensitive))
                return true;
            for (const auto &provider : providers) {
                if (provider.manifestPath == entry.absoluteFilePath() && provider.markManifest && entry.isFile()
                    && !entry.isSymLink()) {
                    visited.insert(provider.manifestPath);
                    error = provider.markManifest(marked);
                    return error.isEmpty();
                }
            }
            return false;
        });
        const bool    missing  = std::any_of(providers.cbegin(), providers.cend(), [&](const auto &provider) {
            return provider.markManifest && !visited.contains(provider.manifestPath);
        });
        if ((!complete || missing) && error.isEmpty())
            error = MediaGarbageCollector::tr("A local publication or recovery manifest could not be read.");
        return error;
    }
    // One managed file can have several attachment UUIDs and multiple
    // owners. A poster or a partial cache is a distinct physical object.
    QVariantList fileCards(const LocalMediaCollectionResult &result, const QVariantList &rows,
                           const QList<MediaListModel::Entry> &entries,
                           const QHash<QString, QString> &storageNames)
    {
        QMap<QString, QVariantMap> cards;
        QHash<QPair<QString, QString>, QString> noteTitles;
        QHash<QString, QString> byAttachment;
        QHash<QString, QString> byToken;
        QSet<QString> ambiguous;
        QHash<QString, bool> available;
        for (const auto &entry : entries)
            available.insert(entry.token, entry.localAvailable);
        for (const auto &file : result.files) {
            const auto values = file.toMap();
            cards.insert(values.value("id").toString(), values);
        }
        for (const auto &value : rows) {
            const auto row = value.toMap();
            const auto attachment = row.value("attachmentId").toString();
            const auto kind = row.value("kind").toString();
            const auto token = row.value("mediaToken").toString();
            const auto identity = row.value("identity").toString();
            const auto storage = row.value("storageId").toString();
            const auto note = row.value("actionNoteId").toString();
            if (!storage.isEmpty() && !note.isEmpty() && row.value("source").toString().startsWith(QLatin1String("cache:")))
                noteTitles.insert({storage, note}, row.value("title").toString());
            if (kind == QLatin1String("blob")) {
                if (!token.isEmpty())
                    byToken.insert(token, identity);
                if (!attachment.isEmpty()) {
                    if (byAttachment.contains(attachment) && byAttachment.value(attachment) != identity)
                        ambiguous.insert(attachment);
                    byAttachment.insert(attachment, identity);
                }
            } else if (kind == QLatin1String("partial") && !token.isEmpty()
                       && cards.contains(QStringLiteral("partial:") + identity) && !byToken.contains(token)) {
                byToken.insert(token, QStringLiteral("partial:") + identity);
            }
        }
        QHash<QString, QVariantList> owners;
        QHash<QString, QSet<QString>> seen;
        QMimeDatabase mime;
        for (const auto &value : rows) {
            const auto row = value.toMap();
            const auto kind = row.value("kind").toString();
            const auto identity = row.value("identity").toString();
            const auto attachment = row.value("attachmentId").toString();
            const auto token = row.value("mediaToken").toString();
            const auto ref = result.ownerMedia.value(token);
            QString id = identity;
            if (kind == QLatin1String("attachment")) {
                id = byToken.value(token);
                if (id.isEmpty() && !ambiguous.contains(attachment))
                    id = byAttachment.value(attachment);
                if (id.isEmpty())
                    id = QStringLiteral("attachment:") + identity;
            } else if (kind != QLatin1String("blob") && kind != QLatin1String("poster")) {
                id = kind + QLatin1Char(':') + identity;
                // A provider may mark an expected cache before downloading any chunks.
                if (kind == QLatin1String("partial") && !cards.contains(id) && !token.isEmpty())
                    continue;
            }
            auto &card = cards[id];
            card["id"] = id;
            card["used"] = true;
            card["removable"] = false;
            if (!card.contains("state"))
                card["state"] = QStringLiteral("reference");
            if (kind == QLatin1String("poster"))
                card["poster"] = true;
            if (!row.value("name").toString().isEmpty() && !card.contains("name"))
                card["name"] = row.value("name");
            if (ref.isValid()) {
                if (!card.contains("mediaToken") || available.value(token)) {
                    card["mediaToken"] = token;
                    card["name"] = MediaListModel::fileName(ref);
                    card["mime"] = ref.mediaType;
                    card["logicalSize"] = ref.size;
                    card["icon"] = mime.mimeTypeForName(ref.mediaType).iconName();
                }
                if (!ref.remoteData.isEmpty())
                    card["remoteToken"] = token;
                if (available.value(token))
                    card["available"] = true;
            }
            const auto key = QStringList { row.value("source").toString(), row.value("storageId").toString(),
                row.value("note").toString(), row.value("actionNoteId").toString(), attachment,
                row.value("title").toString() }.join(QChar(0));
            if (!seen[id].contains(key)) {
                seen[id].insert(key);
                auto owner = row;
                const auto storage = row.value("storageId").toString();
                owner["storageName"] = storageNames.value(storage);
                // The journal stores a publication ID in title. Only resolve
                // the note name from the same storage instance and note ID.
                if (row.value("source") == QStringLiteral("jingle"))
                    owner["noteTitle"] = noteTitles.value({storage, row.value("actionNoteId").toString()});
                owners[id].append(owner);
            }
        }
        QVariantList files;
        for (auto &card : cards) {
            const auto id = card.value("id").toString();
            card["owners"] = owners.value(id);
            if (card.value("state") == QStringLiteral("reference")) {
                if (card.value("available").toBool())
                    card["state"] = QStringLiteral("available");
                else if (card.contains("remoteToken"))
                    card["state"] = QStringLiteral("remote");
                else if (card.contains("mediaToken") || card.contains("poster")) {
                    card["problem"] = true;
                    card["state"] = QStringLiteral("missing");
                }
            } else if (card.value("partial").toBool() && card.value("available").toBool()) {
                card["state"] = QStringLiteral("cached");
            }
            if (card.value("removable").toBool())
                card["removalToken"] = QUuid::createUuid().toString(QUuid::WithoutBraces);
            files.append(card);
        }
        return files;
    }
} // namespace

MediaGarbageCollector::MediaGarbageCollector(QObject *parent) : QObject(parent)
{
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &MediaGarbageCollector::clean);
}

MediaGarbageCollector::~MediaGarbageCollector()
{
    if (worker_) {
        worker_->requestInterruption();
        worker_->wait();
    }
}

MediaGarbageCollector *MediaGarbageCollector::instance()
{
    static auto *collector = new MediaGarbageCollector(QCoreApplication::instance());
    return collector;
}

void MediaGarbageCollector::registerProvider(const QString &id, PrepareProvider prepare, CachedMediaFactory cachedMedia)
{
    providers_.insert(id, std::move(prepare));
    if (cachedMedia)
        LocalMediaStore::registerCachedMediaFactory(id, QCoreApplication::instance(), std::move(cachedMedia));
}

void MediaGarbageCollector::start()
{
    if (started_)
        return;
    started_    = true;
    auto *notes = NoteManager::instance();
    for (const auto &storage : notes->storages(true))
        observeStorage(storage.data());
    connect(notes, &NoteManager::storageAdded, this, [this](const auto &storage) { observeStorage(storage.data()); });
    schedule();
}

void MediaGarbageCollector::observeStorage(NoteStorage *storage)
{
    if (storage)
        connect(storage, &NoteStorage::noteRemoved, this, &MediaGarbageCollector::schedule);
}

void MediaGarbageCollector::setBackgroundSuspended(bool suspended)
{
    if (backgroundSuspended_ == suspended)
        return;
    backgroundSuspended_ = suspended;
    if (suspended) {
        pending_ = pending_ || timer_.isActive() || busy();
        timer_.stop();
        if (worker_)
            worker_->requestInterruption();
    } else if (std::exchange(pending_, false)) {
        schedule();
    }
}

void MediaGarbageCollector::schedule()
{
    if (!started_)
        return;
    if (backgroundSuspended_) {
        pending_ = true;
        return;
    }
    if (busy()) {
        pending_ = true;
        return;
    }
    if (!timer_.isActive() || timer_.remainingTime() > RetryDelayMs)
        timer_.start(RetryDelayMs);
}

void MediaGarbageCollector::clean()
{
    if (backgroundSuspended_) {
        pending_ = true;
        return;
    }
    if (busy()) {
        if (mode_ == Mode::Inspect)
            pending_ = true;
        return;
    }
    timer_.stop();
    begin(Mode::Clean);
}

void MediaGarbageCollector::inspectOwnership()
{
    if (backgroundSuspended_ || busy())
        return;
    inventory_ = {};
    begin(Mode::Inspect);
}

void MediaGarbageCollector::verifyMedia()
{
    if (backgroundSuspended_ || busy())
        return;
    inventory_ = {};
    inventory_.verifyAll = true;
    begin(Mode::Inspect);
}

void MediaGarbageCollector::removeUnused(const QStringList &tokens)
{
    if (backgroundSuspended_ || busy() || tokens.isEmpty())
        return;
    MediaInventoryRequest request;
    request.verifyAll = inventory_.verifyAll;
    for (const auto &token : tokens) {
        const auto id = removalIds_.value(token);
        if (id.isEmpty() || !candidates_.contains(id))
            return;
        request.selected.insert(id, candidates_.value(id));
    }
    inventory_ = std::move(request);
    begin(Mode::Inspect);
}

void MediaGarbageCollector::begin(Mode mode)
{
    mode_ = mode;
    const bool inspection = mode == Mode::Inspect;
    if (inspection) {
        removalIds_.clear();
        candidates_.clear();
        ownershipStatus_ = !inventory_.selected.isEmpty() ? tr("Rechecking selected files…")
            : inventory_.verifyAll ? tr("Verifying encrypted files…") : tr("Inspecting media ownership…");
        emit ownershipChanged();
        emit changed();
    } else {
        if (!retries_ && activityLog_.clear())
            emit activityLogChanged();
        status_ = tr("Checking local media…");
        appendActivity(tr("Starting media cleanup."));
        emit changed();
    }
    auto key = LocalDataKeyStore::cachedMasterKey();
    if (key.isEmpty()) {
        const LocalMediaCollectionResult result { 0, tr("The local media key is unavailable.") };
        if (inspection)
            finishInspection(result, {});
        else
            finish(result);
        return;
    }
    if (!inspection)
        appendActivity(tr("Preparing local provider manifests."));
    prepare(std::move(key), providers_.values(), {});
}

void MediaGarbageCollector::prepare(QByteArray key, QList<PrepareProvider> pending, QList<Provider> providers)
{
    if (backgroundSuspended_) {
        const LocalMediaCollectionResult interrupted { 0, {}, true };
        if (mode_ == Mode::Inspect)
            finishInspection(interrupted, {});
        else
            finish(interrupted);
        return;
    }
    const auto profile = Utils::anykeepDataDir();
    if (!pending.isEmpty()) {
        const auto prepareNext = pending.takeLast();
        prepareNext(this, profile,
                    [this, key = std::move(key), pending = std::move(pending),
                     providers = std::move(providers)](Provider provider) mutable {
                        providers.append(std::move(provider));
                        prepare(std::move(key), std::move(pending), std::move(providers));
                    });
        return;
    }

    QList<CachedMediaFactory> cachedFactories;
    for (const auto &provider : providers) {
        if (provider.cachedMedia)
            cachedFactories.append(provider.cachedMedia);
    }
    auto result = std::make_shared<LocalMediaCollectionResult>();
    auto rows = std::make_shared<QVariantList>();
    auto entries = std::make_shared<QList<MediaListModel::Entry>>();
    const bool inspection = mode_ == Mode::Inspect;
    QHash<QString, QString> storageNames;
    if (inspection) {
        for (const auto &storage : NoteManager::instance()->storages(true))
            storageNames.insert(storage->systemName(), storage->name());
    }
    worker_ = QThread::create([this, result, rows, entries, inspection, inventory = inventory_, profile,
                               key = std::move(key), providers = std::move(providers), cachedFactories, storageNames] {
        const auto activity = [this](const QString &message) {
            const auto timestamp = ActivityLog::timestamp();
            QMetaObject::invokeMethod(this, [this, message, timestamp] { appendActivity(message, timestamp); },
                                      Qt::QueuedConnection);
        };
        std::function<void(QVariantList)> inspect;
        if (inspection)
            inspect = [rows](QVariantList value) { *rows = std::move(value); };
        *result = LocalMediaStore::instance()->collectGarbage(
            [&](LocalMediaReachability &marked) { return markProfile(profile, key, providers, marked); },
            LocalMediaStore::GarbageGracePeriod,
            [&](const MediaReference &reference, LocalMediaReachability &marked) {
                return std::any_of(providers.cbegin(), providers.cend(), [&](const Provider &provider) {
                    return provider.markRemote && provider.markRemote(reference, marked);
                });
            }, inspection ? std::function<void(const QString &)>{} : activity, std::move(inspect),
            inspection ? &inventory : nullptr);
        if (inspection && !result->interrupted && result->error.isEmpty()) {
            QSet<QString> seen;
            for (const auto &value : *rows) {
                const auto token = value.toMap().value(QStringLiteral("mediaToken")).toString();
                const auto it = result->ownerMedia.constFind(token);
                if (it == result->ownerMedia.cend() || seen.contains(token))
                    continue;
                seen.insert(token);
                entries->append({token, *it, bool(MediaListModel::localSource(*it, cachedFactories))});
            }
            result->files = fileCards(*result, *rows, *entries, storageNames);
        }
    });
    worker_->setParent(this);
    connect(
        worker_, &QThread::finished, this,
        [this, result, rows, entries, inspection, cachedFactories] {
            worker_->wait();
            delete std::exchange(worker_, nullptr);
            if (inspection) {
                if (result->interrupted || !result->error.isEmpty())
                    mediaModel_.replace({});
                else
                    mediaModel_.replace(std::move(*entries), cachedFactories);
                finishInspection(*result, std::move(*rows));
            } else
                finish(*result);
        },
        Qt::QueuedConnection);
    worker_->start();
}

void MediaGarbageCollector::finishInspection(const LocalMediaCollectionResult &result, QVariantList rows)
{
    mode_ = Mode::Idle;
    if (result.interrupted || !result.error.isEmpty()) {
        ownership_.clear();
        files_.clear();
    }
    if (result.interrupted)
        ownershipStatus_ = tr("Media changed during inspection. Refresh to try again.");
    else if (!result.error.isEmpty()) {
        appendActivity(result.error);
        ownershipStatus_ = tr("Ownership inspection could not be completed. See the cleanup log for details.");
    } else {
        ownership_ = std::move(rows);
        files_ = result.files;
        candidates_ = result.candidates;
        qint64 bytes = 0;
        int problems = 0;
        for (const auto &value : std::as_const(files_)) {
            const auto card = value.toMap();
            bytes += card.value("bytes").toLongLong();
            problems += card.value("problem").toBool();
            if (card.contains("removalToken"))
                removalIds_.insert(card.value("removalToken").toString(), card.value("id").toString());
        }
        ownershipStatus_ = tr("%1 entries · %2 on disk · %3 problems")
                               .arg(files_.size()).arg(QLocale().formattedDataSize(bytes)).arg(problems);
    }
    if (!inventory_.selected.isEmpty()) {
        const auto summary = tr("Removed %1 · skipped %2 · freed %3")
            .arg(result.removed).arg(inventory_.selected.size() - result.removed)
            .arg(QLocale().formattedDataSize(result.reclaimedBytes));
        ownershipStatus_ = summary + QLatin1Char('\n') + ownershipStatus_;
        appendActivity(summary);
        inventory_.selected.clear();
    }
    emit ownershipChanged();
    emit changed();
    if (std::exchange(pending_, false))
        schedule();
}

void MediaGarbageCollector::finish(const LocalMediaCollectionResult &result)
{
    reclaimed_ += result.reclaimedBytes;
    appendActivity(tr("Pass reclaimed %1.").arg(QLocale().formattedDataSize(result.reclaimedBytes)));
    if (!result.error.isEmpty())
        appendActivity(result.error);
    if (result.interrupted)
        appendActivity(tr("Local media changed during cleanup."));
    mode_ = Mode::Idle;
    if (backgroundSuspended_) {
        pending_ = true;
        status_ = tr("Media cleanup paused until the app is active.");
        emit changed();
        return;
    }
    if (result.interrupted && retries_ < MaximumRetries) {
        ++retries_;
        timer_.start(RetryDelayMs);
        status_ = tr("Local media changed. Cleanup will retry.");
        appendActivity(status_);
        emit changed();
        return;
    }

    status_ = tr("Freed %1.").arg(QLocale().formattedDataSize(reclaimed_));
    if (!result.error.isEmpty())
        status_ += QLatin1Char(' ') + tr("Some files were kept for safety. See the cleanup log for details.");
    else if (result.interrupted)
        status_ += QLatin1Char(' ') + tr("Local media changed during cleanup.");
    appendActivity(status_);
    qCInfo(logMediaCollection) << "Reclaimed media bytes:" << reclaimed_ << "interrupted:" << result.interrupted
                               << "error:" << result.error;
    reclaimed_ = 0;
    retries_   = 0;
    if (std::exchange(pending_, false))
        schedule();
    else if (result.interrupted)
        timer_.start(DeferredRetryDelayMs);
    else if (result.nextEligibleMs >= 0)
        timer_.start(int(qBound(qint64(RetryDelayMs), result.nextEligibleMs, qint64(std::numeric_limits<int>::max()))));
    emit changed();
}

void MediaGarbageCollector::appendActivity(const QString &message, const QString &timestamp)
{
    if (activityLog_.append(message, timestamp))
        emit activityLogChanged();
}

} // namespace AnyKeep
