#include <QAbstractListModel>
#include <QAction>
#include <QCursor>
#include <QGuiApplication>
#include <QHash>
#include <QQuickImageProvider>
#include <QQuickView>
#include <QQmlContext>
#include <QQmlEngine>
#include <QScreen>
#include <QSet>
#include <QSettings>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <utility>

#include "anykeep.h"
#include "baseintegrationtray.h"
#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "notemanager.h"
#include "notetitleresolver.h"
#include "pluginhostinterface.h"
#include "trayiconsetup.h"
#include "utils.h"

namespace AnyKeep {

namespace {
    class TrayBodySearch : public QObject {
    public:
        explicit TrayBodySearch(QObject *parent) : QObject(parent) {}
        ~TrayBodySearch() override { cancel(); }

        void cancel()
        {
            if (finder) {
                finder->disconnect(this);
                finder->abort();
                finder->deleteLater();
                finder.clear();
            }
            matches.clear();
        }

        QPointer<GlobalNoteFinder> finder;
        QSet<QString>              matches;
    };

    struct TrayNote {
        QString     storageId;
        QString     noteId;
        QString     title;
        QStringList tags;
        QIcon       icon;
        bool        pendingDraft { false };
    };

    QString draftDisplayTitle(const DraftRecord &draft)
    {
        auto title = NoteTitleResolver::displayTitle(draft.title, draft.body, draft.format);
        return title.isEmpty() ? QObject::tr("Untitled Note") : title;
    }

    bool isUnpublishedDraft(const DraftRecord &draft)
    {
        return draft.remoteNoteId.isEmpty() && draft.removeSourceStorageId.isEmpty()
            && draft.removeSourceNoteId.isEmpty();
    }

    bool matchesFilter(const QString &title, const QStringList &tags, const QString &filter)
    {
        if (filter.isEmpty() || title.contains(filter, Qt::CaseInsensitive))
            return true;
        QString tagQuery = filter;
        if (tagQuery.startsWith(QLatin1Char('#')))
            tagQuery.remove(0, 1);
        if (tagQuery.isEmpty())
            return false;
        for (const auto &tag : tags) {
            if (tag.contains(tagQuery, Qt::CaseInsensitive))
                return true;
        }
        return false;
    }

    QList<TrayNote> activeNotes(PluginHostInterface *host, const QString &filter, bool searchInBody,
                                const QSet<QString> &bodyMatches)
    {
        // Build the menu from the storage snapshot plus the persisted draft
        // overlay. New unpublished notes use a virtual Drafts storage id;
        // edits of existing notes keep their real storage/note identity.
        const auto                  draftRecords = DraftManager::instance()->pendingDrafts();
        QHash<QString, DraftRecord> pendingByNote;
        QList<DraftRecord>          localDrafts;
        QList<DraftRecord>          pendingTransfers;
        QSet<QString>               movedSources;
        for (const auto &draft : draftRecords) {
            if (!draft.removeSourceStorageId.isEmpty() && !draft.removeSourceNoteId.isEmpty())
                movedSources.insert(draft.removeSourceStorageId + QChar(0x1f) + draft.removeSourceNoteId);
            if (isUnpublishedDraft(draft)) {
                localDrafts.append(draft);
                continue;
            }
            if (draft.remoteNoteId.isEmpty()) {
                pendingTransfers.append(draft);
                continue;
            }
            const QString key = draft.storageId + QChar(0x1f) + draft.remoteNoteId;
            const auto    it  = pendingByNote.constFind(key);
            if (it == pendingByNote.cend() || draft.updatedAt > it->updatedAt)
                pendingByNote.insert(key, draft);
        }

        QList<TrayNote> notes;
        QSet<QString>   presented;
        const auto      storageNotes   = host->noteManager()->noteList();
        const auto     *catalogManager = FolderCatalogManager::instance();
        for (const auto &note : storageNotes) {
            const QString key = note.storageId() + QChar(0x1f) + note.id();
            if (movedSources.contains(key))
                continue;
            if (catalogManager->isAvailable() && catalogManager->catalog().isRecycled(note.storageId(), note.id())) {
                continue;
            }
            const auto pending = pendingByNote.constFind(key);
            TrayNote   entry;
            entry.storageId = note.storageId();
            entry.noteId    = note.id();
            entry.icon      = note.storage() ? note.storage()->noteIcon() : QIcon();
            if (pending != pendingByNote.cend()) {
                entry.title        = draftDisplayTitle(*pending);
                entry.tags         = pending->tags;
                entry.pendingDraft = true;
            } else {
                entry.title = note.displayTitle();
                entry.tags  = note.tags();
            }
            presented.insert(key);
            const bool bodyMatch = searchInBody
                && (pending != pendingByNote.cend() ? pending->body.contains(filter, Qt::CaseInsensitive)
                                                    : bodyMatches.contains(key));
            if (matchesFilter(entry.title, entry.tags, filter) || bodyMatch)
                notes.append(std::move(entry));
        }

        for (auto it = pendingByNote.cbegin(); it != pendingByNote.cend(); ++it) {
            if (presented.contains(it.key()))
                continue;
            const auto storage = host->noteManager()->storage(it->storageId);
            TrayNote   entry { it->storageId,
                               it->remoteNoteId,
                               draftDisplayTitle(*it),
                               it->tags,
                               storage ? storage->noteIcon() : QIcon(),
                               true };
            if (matchesFilter(entry.title, entry.tags, filter)
                || (searchInBody && it->body.contains(filter, Qt::CaseInsensitive)))
                notes.append(std::move(entry));
        }
        for (const auto &draft : pendingTransfers) {
            const auto storage = host->noteManager()->storage(draft.storageId);
            TrayNote   entry { draft.storageId, draft.id.toString(QUuid::WithoutBraces), draftDisplayTitle(draft),
                               draft.tags,      storage ? storage->noteIcon() : QIcon(), true };
            if (matchesFilter(entry.title, entry.tags, filter)
                || (searchInBody && draft.body.contains(filter, Qt::CaseInsensitive)))
                notes.append(std::move(entry));
        }
        for (const auto &draft : localDrafts) {
            TrayNote entry { DraftManager::draftsStorageId(),
                             draft.id.toString(QUuid::WithoutBraces),
                             draftDisplayTitle(draft),
                             draft.tags,
                             QIcon::fromTheme(QStringLiteral("document-edit"),
                                              QIcon(QStringLiteral(":/icons/manager"))),
                             true };
            if (matchesFilter(entry.title, entry.tags, filter)
                || (searchInBody && draft.body.contains(filter, Qt::CaseInsensitive)))
                notes.append(std::move(entry));
        }

        std::stable_partition(notes.begin(), notes.end(), [](const TrayNote &note) { return note.pendingDraft; });
        return notes;
    }

    // The popup model is keyed by the real storage/note identity. Async
    // body matches insert rows without resetting the current selection.
    class TrayNotesModel final : public QAbstractListModel {
        Q_OBJECT
        Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
        Q_PROPERTY(bool searchInText READ searchInText WRITE setSearchInText NOTIFY searchInTextChanged)
    public:
        enum Role { TitleRole = Qt::UserRole + 1, PendingRole, IconRole };
        TrayNotesModel(PluginHostInterface *host, QObject *parent) :
            QAbstractListModel(parent), host_(host), bodySearch_(new TrayBodySearch(this))
        {
            timer_.setSingleShot(true);
            timer_.setInterval(250);
            connect(&timer_, &QTimer::timeout, this, &TrayNotesModel::searchBody);
            reload();
        }

        int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : notes_.size(); }
        QHash<int, QByteArray> roleNames() const override
        {
            return {{TitleRole, "title"}, {PendingRole, "pendingDraft"}, {IconRole, "iconSource"}};
        }
        QVariant data(const QModelIndex &index, int role) const override
        {
            if (!index.isValid() || index.row() >= notes_.size())
                return {};
            const auto &note = notes_.at(index.row());
            switch (role) {
            case TitleRole: return note.title.trimmed().isEmpty() ? tr("Untitled Note") : note.title.trimmed();
            case PendingRole: return note.pendingDraft;
            case IconRole: return QStringLiteral("image://traynotes/") + QString::fromLatin1(QUrl::toPercentEncoding(note.storageId));
            default: return {};
            }
        }
        QString query() const { return query_; }
        void setQuery(const QString &value)
        {
            if (query_ == value)
                return;
            query_ = value;
            emit queryChanged();
            restartSearch();
        }
        bool searchInText() const { return searchInText_; }
        void setSearchInText(bool value)
        {
            if (searchInText_ == value)
                return;
            searchInText_ = value;
            emit searchInTextChanged();
            restartSearch();
        }
        void stopSearch() { timer_.stop(); bodySearch_->cancel(); }
        Q_INVOKABLE void openNote(int row)
        {
            if (row < 0 || row >= notes_.size())
                return;
            const auto note = notes_.at(row);
            emit openRequested(note.storageId, note.noteId);
        }

    signals:
        void queryChanged();
        void searchInTextChanged();
        void openRequested(const QString &storageId, const QString &noteId);

    private:
        static bool sameNote(const TrayNote &a, const TrayNote &b)
        {
            return a.storageId == b.storageId && a.noteId == b.noteId;
        }
        void reload()
        {
            const auto updated = activeNotes(host_, query_.trimmed(), searchInText_, bodySearch_->matches);
            QSet<QPair<QString, QString>> updatedIdentities;
            for (const auto &note : updated)
                updatedIdentities.insert({note.storageId, note.noteId});
            for (int row = notes_.size() - 1; row >= 0; --row) {
                const auto &note = notes_.at(row);
                if (!updatedIdentities.contains({note.storageId, note.noteId})) {
                    beginRemoveRows({}, row, row);
                    notes_.removeAt(row);
                    endRemoveRows();
                }
            }
            for (int row = 0; row < updated.size(); ++row) {
                auto it = std::find_if(notes_.cbegin() + qMin(row, int(notes_.size())), notes_.cend(),
                                       [&](const TrayNote &entry) { return sameNote(entry, updated.at(row)); });
                if (it == notes_.cend()) {
                    beginInsertRows({}, row, row);
                    notes_.insert(row, updated.at(row));
                    endInsertRows();
                } else {
                    const int oldRow = int(it - notes_.cbegin());
                    if (oldRow != row) {
                        beginMoveRows({}, oldRow, oldRow, {}, row);
                        notes_.move(oldRow, row);
                        endMoveRows();
                    }
                    const auto &entry = updated.at(row);
                    if (notes_.at(row).title != entry.title || notes_.at(row).pendingDraft != entry.pendingDraft) {
                        notes_[row] = entry;
                        emit dataChanged(index(row, 0), index(row, 0), {TitleRole, PendingRole});
                    }
                }
            }
        }
        void restartSearch()
        {
            timer_.stop();
            bodySearch_->cancel();
            reload();
            if (searchInText_ && !query_.trimmed().isEmpty())
                timer_.start();
        }
        void searchBody()
        {
            auto *finder = NoteManager::search();
            finder->setParent(bodySearch_);
            bodySearch_->finder = finder;
            connect(finder, &GlobalNoteFinder::found, bodySearch_, [this, finder](const QString &storageId, const QString &noteId) {
                if (bodySearch_->finder != finder)
                    return;
                bodySearch_->matches.insert(storageId + QChar(0x1f) + noteId);
                reload();
            });
            connect(finder, &GlobalNoteFinder::completed, bodySearch_, [this, finder] {
                if (bodySearch_->finder == finder)
                    bodySearch_->finder.clear();
                finder->deleteLater();
            });
            finder->start(query_.trimmed());
        }
        PluginHostInterface *host_;
        TrayBodySearch *bodySearch_;
        QList<TrayNote> notes_;
        QString query_;
        bool searchInText_ = false;
        QTimer timer_;
    };

    class TrayNoteIconProvider final : public QQuickImageProvider {
    public:
        explicit TrayNoteIconProvider(PluginHostInterface *host) : QQuickImageProvider(Pixmap), host_(host) {}
        QPixmap requestPixmap(const QString &id, QSize *size, const QSize &requestedSize) override
        {
            const auto storageId = QUrl::fromPercentEncoding(id.toUtf8());
            const auto storage = host_->noteManager()->storage(storageId);
            const QIcon icon = storageId == DraftManager::draftsStorageId()
                ? QIcon::fromTheme(QStringLiteral("document-edit"), QIcon(QStringLiteral(":/icons/manager")))
                : storage ? storage->noteIcon() : QIcon();
            const auto pixmap = icon.pixmap(requestedSize.isValid() ? requestedSize : QSize(24, 24));
            if (size)
                *size = pixmap.size();
            return pixmap;
        }
    private:
        PluginHostInterface *host_;
    };
}

BaseIntegrationTray::BaseIntegrationTray(Main *anykeep, PluginHostInterface *host, QObject *parent) :
    TrayImpl(parent), anykeep(anykeep), host(host)
{
    actQuit = new QAction(QIcon(":/icons/exit"), tr("&Quit"), this);
    actNew = new QAction(QIcon(":/icons/new"), tr("&New"), this);
    actAbout = new QAction(QIcon(":/icons/trayicon"), tr("&About"), this);
    actOptions = new QAction(QIcon(":/icons/options"), tr("&Options"), this);
    actManager = new QAction(QIcon(":/icons/manager"), tr("&Note Manager"), this);
    actNetworkStatus = new QAction(this);
    actNetworkStatus->setEnabled(false);

    tray = new DesktopTrayIcon(this);
    setupNativeTrayIcon(tray, actNetworkStatus);
    auto *searchAction = new QAction(tr("Search notes"), this);
    connect(searchAction, &QAction::triggered, this, [this] { showNoteList(DesktopTrayIcon::Trigger); });
    nativeMenu = tray->setMenuActions({actNetworkStatus, nullptr, searchAction, actNew, nullptr, actManager, actOptions, actAbout,
                                       nullptr, actQuit});
    tray->show();
    connect(tray, &DesktopTrayIcon::activated, this, &BaseIntegrationTray::showNoteList);
    connect(tray, &DesktopTrayIcon::messageClicked, this, [this] {
        auto action = std::move(notificationAction);
        notificationAction = {};
        if (action)
            action();
    });
    connect(actQuit, &QAction::triggered, this, &TrayImpl::exitTriggered);
    connect(actNew, &QAction::triggered, this, &TrayImpl::newNoteTriggered);
    connect(actManager, &QAction::triggered, this, &TrayImpl::noteManagerTriggered);
    connect(actOptions, &QAction::triggered, this, &TrayImpl::optionsTriggered);
    connect(actAbout, &QAction::triggered, this, &TrayImpl::aboutTriggered);
}

BaseIntegrationTray::~BaseIntegrationTray()
{
    // Closed popups are deleted later, so currentPopup alone does not
    // cover every live QML engine that references the plugin and its host.
    while (!popupWindows.isEmpty()) {
        auto *popup = *popupWindows.begin();
        popupWindows.remove(popup);
        popup->disconnect(this);
        delete popup;
    }
    delete tray;
}

void BaseIntegrationTray::showNotification(const QString &title, const QString &message, const QString &actionText,
                                           std::function<void()> action, bool error)
{
    Q_UNUSED(actionText)
    notificationAction = std::move(action);
    tray->showMessage(title, message, error);
}

void BaseIntegrationTray::showNoteList(DesktopTrayIcon::ActivationReason reason)
{
    if (reason == DesktopTrayIcon::MiddleClick || reason == DesktopTrayIcon::DoubleClick) {
        emit newNoteTriggered();
        return;
    }
    if (reason != DesktopTrayIcon::Trigger && (reason != DesktopTrayIcon::Context || nativeMenu))
        return;
    if (currentPopup) {
        currentPopup->close();
        return;
    }
    auto *popup = new QQuickView;
    popup->setFlags(Qt::Tool | Qt::FramelessWindowHint);
    popup->setTitle(tr("Notes"));
    popup->setResizeMode(QQuickView::SizeRootObjectToView);
    auto *model = new TrayNotesModel(host, popup);
    popup->engine()->addImageProvider(QStringLiteral("traynotes"), new TrayNoteIconProvider(host));
    popup->rootContext()->setContextProperty(QStringLiteral("trayNotesModel"), model);
    popup->rootContext()->setContextProperty(QStringLiteral("trayContextOnly"), reason == DesktopTrayIcon::Context);
    popup->rootContext()->setContextProperty(QStringLiteral("trayVisibleRows"),
        qMax(1, QSettings().value(QStringLiteral("ui.menu-notes-amount"), 15).toInt()));
    popup->rootContext()->setContextProperty(QStringLiteral("trayNewAction"), actNew);
    popup->rootContext()->setContextProperty(QStringLiteral("trayManagerAction"), actManager);
    popup->rootContext()->setContextProperty(QStringLiteral("trayOptionsAction"), actOptions);
    popup->rootContext()->setContextProperty(QStringLiteral("trayAboutAction"), actAbout);
    popup->rootContext()->setContextProperty(QStringLiteral("trayQuitAction"), actQuit);
    popup->rootContext()->setContextProperty(QStringLiteral("trayStatusAction"), actNetworkStatus);
    popup->rootContext()->setContextProperty(QStringLiteral("trayPopup"), popup);
    popup->setSource(QUrl(QStringLiteral("qrc:/qml/DesktopTrayPopup.qml")));
    if (popup->status() != QQuickView::Ready) {
        delete popup;
        emit noteManagerTriggered();
        return;
    }

    connect(model, &TrayNotesModel::openRequested, this, [this, popup](const QString &storageId, const QString &noteId) {
        popup->close();
        emit showNoteTriggered(storageId, noteId);
    });

    auto *screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen) {
        delete popup;
        return;
    }
    const QRect available = screen->availableGeometry();
    const QRect bounds = screen->geometry();
    QRect icon = tray->geometry();
    if (icon.isEmpty())
        icon = QRect(QCursor::pos() - QPoint(8, 8), QSize(16, 16));
    QSize size = popup->initialSize().boundedTo(available.size());
    if (size.isEmpty())
        size = QSize(320, 400).boundedTo(available.size());
    QRect position(QPoint(), size);
    const int x = icon.center().x() < bounds.center().x() ? icon.left() : icon.right() - size.width() + 1;
    const int y = icon.center().y() < bounds.center().y() ? icon.bottom() + 1 : icon.top() - size.height();
    position.moveTopLeft(QPoint(qBound(available.left(), x, available.right() - size.width() + 1),
                               qBound(available.top(), y, available.bottom() - size.height() + 1)));
    popup->setScreen(screen);
    popup->setGeometry(position);
    currentPopup = popup;
    popupWindows.insert(popup);
    connect(popup, &QObject::destroyed, this, [this, popup] { popupWindows.remove(popup); });

    connect(popup, &QWindow::visibleChanged, this, [this, popup, model](bool visible) {
        if (!visible) {
            model->stopSearch();
            if (currentPopup == popup)
                currentPopup.clear();
            popup->deleteLater();
        }
    });
    connect(popup, &QWindow::activeChanged, popup, [popup] {
        if (!popup->isActive() && popup->isVisible())
            popup->close();
    });
    popup->show();
    anykeep->activateWindow(popup);
}

} // namespace AnyKeep

#include "baseintegrationtray.moc"
