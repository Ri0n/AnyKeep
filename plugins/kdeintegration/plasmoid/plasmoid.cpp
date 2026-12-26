#include "plasmoid.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusError>
#include <QDBusInterface>
#include <QDBusMessage>
#include <QDBusPendingCall>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLocale>
#include <QLoggingCategory>
#include <QSettings>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QTranslator>
#include <QUuid>
#include <QWindow>
#include <utility>

#include <KWaylandExtras>
#include <KWindowSystem>

#include "anykeep_config.h"
#include "../../../libanykeep/projectionrowdiff_p.h"

namespace {
constexpr auto ServiceName   = "com.github.ri0n.AnyKeep";
constexpr auto ObjectPath    = "/AnyKeep";
constexpr auto InterfaceName = "com.github.ri0n.AnyKeep";

Q_LOGGING_CATEGORY(logPlasmoid, "anykeep.plasmoid")

QDBusPendingCall callBackendWithoutActivation(const QString &method, const QVariantList &arguments = {})
{
    auto message = QDBusMessage::createMethodCall(QLatin1String(ServiceName), QLatin1String(ObjectPath),
                                                  QLatin1String(InterfaceName), method);
    message.setArguments(arguments);
    message.setAutoStartService(false);
    return QDBusConnection::sessionBus().asyncCall(message);
}

QDBusPendingCallWatcher *requestBackendActivation(QObject *parent)
{
#ifdef ANYKEEP_DEVEL_EXECUTABLE
    Q_UNUSED(parent);
    qCInfo(logPlasmoid) << "AnyKeep D-Bus activation is disabled in development builds";
    return nullptr;
#else
    auto message = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.DBus"), QStringLiteral("/org/freedesktop/DBus"),
        QStringLiteral("org.freedesktop.DBus"), QStringLiteral("StartServiceByName"));
    message.setArguments({ QLatin1String(ServiceName), quint32(0) });
    return new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(message), parent);
#endif
}

void loadTranslations()
{
    static bool loaded = false;
    if (std::exchange(loaded, true))
        return;

    QSettings     settings(QStringLiteral("R-Soft"), QStringLiteral("AnyKeep"));
    const QString forcedLangName = settings.value(QLatin1String("language")).toString();
    const bool    autoLang       = forcedLangName.isEmpty() || forcedLangName == QLatin1String("auto");
    const QLocale locale         = autoLang ? QLocale::system() : QLocale(forcedLangName);

    const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QLatin1String("/R-Soft/AnyKeep/translations");
    QStringList langDirs {
        QStringLiteral(TRANSLATIONSDIR),
        dataDir,
    };
#ifdef ANYKEEP_DEVEL_TRANSLATIONSDIR
    langDirs.prepend(QStringLiteral(ANYKEEP_DEVEL_TRANSLATIONSDIR));
#endif

    auto *translator = new QTranslator(qApp);
    for (const QString &langDir : langDirs) {
        if (translator->load(locale, QStringLiteral(APPNAME), QStringLiteral("_"), langDir)) {
            qApp->installTranslator(translator);
            return;
        }
    }

    delete translator;
}
}

NotesModel::NotesModel(QObject *parent) : QAbstractListModel(parent)
{
    loadTranslations();

    m_queryRefreshTimer = new QTimer(this);
    m_queryRefreshTimer->setSingleShot(true);
    m_queryRefreshTimer->setInterval(250);
    connect(m_queryRefreshTimer, &QTimer::timeout, this, &NotesModel::refresh);

    auto bus         = QDBusConnection::sessionBus();
    m_serviceWatcher = new QDBusServiceWatcher(
        QLatin1String(ServiceName), bus,
        QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration, this);

    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceRegistered, this, &NotesModel::serviceRegistered);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, this, &NotesModel::serviceUnregistered);
    bus.connect(QLatin1String(ServiceName), QLatin1String(ObjectPath), QLatin1String(InterfaceName),
                QStringLiteral("notesChanged"), this, SLOT(refresh()));
    bus.connect(QLatin1String(ServiceName), QLatin1String(ObjectPath), QLatin1String(InterfaceName),
                QStringLiteral("noteBodySearchCompleted"), this, SLOT(bodySearchCompleted(QString)));
    bus.connect(QLatin1String(ServiceName), QLatin1String(ObjectPath), QLatin1String(InterfaceName),
                QStringLiteral("storageConnectivityChanged"), this, SLOT(refreshConnectivity()));

    const auto reply = bus.interface()->isServiceRegistered(QLatin1String(ServiceName));
    setAvailable(reply.isValid() && reply.value());
    if (m_available) {
        createInterface();
        refresh();
        refreshConnectivity();
    }
}

NotesModel::~NotesModel()
{
    if (!m_bodySearchId.isEmpty() && m_available)
        callBackendWithoutActivation(QStringLiteral("cancelNoteBodySearch"), { m_bodySearchId });
}

int NotesModel::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : m_items.size(); }

QVariant NotesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_items.size())
        return {};

    const auto &item = m_items.at(index.row());
    switch (role) {
    case NoteIdRole:
        return item.id;
    case StorageIdRole:
        return item.storageId;
    case TitleRole:
        return item.title;
    case ModifiedRole:
        return item.modified;
    case PendingDraftRole:
        return item.pendingDraft;
    default:
        return {};
    }
}

QHash<int, QByteArray> NotesModel::roleNames() const
{
    return {
        { NoteIdRole, "noteId" },     { StorageIdRole, "storageId" },       { TitleRole, "title" },
        { ModifiedRole, "modified" }, { PendingDraftRole, "pendingDraft" },
    };
}

bool    NotesModel::available() const { return m_available; }
bool    NotesModel::loading() const { return m_loading; }
bool    NotesModel::loadingMore() const { return m_loadingMore; }
bool    NotesModel::hasMore() const { return m_hasMore; }
QString NotesModel::query() const { return m_query; }

void NotesModel::setQuery(const QString &query)
{
    const QString normalizedQuery = query.trimmed();
    if (m_query == normalizedQuery)
        return;

    m_query = normalizedQuery;
    m_bodySearchActive = true;
    restartQuery();
    emit queryChanged();
}

void NotesModel::setSearchInBody(bool enabled)
{
    if (m_searchInBody == enabled)
        return;
    m_searchInBody = enabled;
    m_bodySearchActive = true;
    restartQuery();
    emit searchInBodyChanged();
}

bool NotesModel::wantsBodySearch() const
{
    return m_bodySearchActive && m_searchInBody && !m_query.isEmpty();
}

void NotesModel::setBodySearchActive(bool active)
{
    if (m_bodySearchActive == active)
        return;
    m_bodySearchActive = active;
    if (!active && m_searchInBody && !m_query.isEmpty()) {
        ++m_requestSerial;
        m_queryRefreshTimer->stop();
        cancelBodySearch();
        setHasMore(false);
        setLoading(false);
        setLoadingMore(false);
    }
}

void NotesModel::cancelBodySearch()
{
    const auto searchId = std::exchange(m_bodySearchId, QString());
    if (!searchId.isEmpty() && m_available)
        callBackendWithoutActivation(QStringLiteral("cancelNoteBodySearch"), { searchId });
    setSearchingBody(false);
}

void NotesModel::bodySearchCompleted(const QString &searchId)
{
    if (!searchId.isEmpty() && searchId == m_bodySearchId)
        refresh();
}

void NotesModel::restartQuery()
{
    ++m_requestSerial;
    if (m_available && m_interface)
        setLoading(true);
    cancelBodySearch();
    setLoadingMore(false);
    m_queryRefreshTimer->start();
}

void NotesModel::refresh()
{
    m_queryRefreshTimer->stop();
    if (!m_available || !m_interface)
        return;

    requestPage(0, false);
}

void NotesModel::loadMore()
{
    if (!m_available || !m_interface)
        return;
    if (!m_hasMore || m_loading || m_loadingMore)
        return;

    requestPage(m_items.size(), true);
}

bool NotesModel::parseNotesResponse(const QString &response, QList<Item> *items, bool *hasMore,
                                    QString *revision, int *visibleRows, bool *searchingBody) const
{
    QJsonParseError error;
    const auto      document = QJsonDocument::fromJson(response.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        qCWarning(logPlasmoid) << "Invalid notes response:" << error.errorString();
        return false;
    }

    const auto object     = document.object();
    const auto notesValue = object.value(QStringLiteral("notes"));
    if (!notesValue.isArray()) {
        qCWarning(logPlasmoid) << "Invalid notes response: missing notes array";
        return false;
    }

    const auto notes = notesValue.toArray();
    items->clear();
    items->reserve(notes.size());
    QSet<QPair<QString, QString>> identities;
    for (const auto &value : notes) {
        const auto object = value.toObject();
        Item       item {
            object.value(QStringLiteral("id")).toString(),
            object.value(QStringLiteral("storageId")).toString(),
            object.value(QStringLiteral("title")).toString(),
            object.value(QStringLiteral("modified")).toString(),
            object.value(QStringLiteral("pendingDraft")).toBool(false),
        };
        const auto key = qMakePair(item.storageId, item.id);
        if (item.id.isEmpty() || item.storageId.isEmpty() || identities.contains(key)) {
            qCWarning(logPlasmoid) << "Invalid or repeated note identity in page";
            return false;
        }
        identities.insert(key);
        items->append(std::move(item));
    }
    *searchingBody = object.value(QStringLiteral("searchingBody")).toBool(false);
    *hasMore = object.value(QStringLiteral("hasMore")).toBool(false);
    *revision = object.value(QStringLiteral("revision")).toString();
    *visibleRows = qMax(1, object.value(QStringLiteral("visibleRows")).toInt(15));
    return !items->isEmpty() || !*hasMore;
}

void NotesModel::reconcileFirstPage(const QList<Item> &items)
{
    using Key = QPair<QString, QString>;
    const auto key = [](const Item &item) -> Key { return { item.storageId, item.id }; };
    QList<Key> current, next;
    current.reserve(m_items.size());
    next.reserve(items.size());
    for (const auto &item : std::as_const(m_items))
        current.append(key(item));
    for (const auto &item : items)
        next.append(key(item));

    const auto previousCount = m_items.size();
    AnyKeep::reconcileProjectionRows(
        current, next,
        [this](int first, int last) {
            beginRemoveRows({}, first, last);
            m_items.remove(first, last - first + 1);
            endRemoveRows();
        },
        [this](int from, int to) {
            beginMoveRows({}, from, from, {}, from < to ? to + 1 : to);
            m_items.move(from, to);
            endMoveRows();
        },
        [this, &items](int first, int last) {
            beginInsertRows({}, first, last);
            for (int row = first; row <= last; ++row)
                m_items.insert(row, items.at(row));
            endInsertRows();
        });
    for (int row = 0; row < items.size(); ++row) {
        auto &old = m_items[row];
        const auto &item = items.at(row);
        QList<int> roles;
        if (old.title != item.title)
            roles.append(TitleRole);
        if (old.modified != item.modified)
            roles.append(ModifiedRole);
        if (old.pendingDraft != item.pendingDraft)
            roles.append(PendingDraftRole);
        old = item;
        if (!roles.isEmpty())
            emit dataChanged(index(row), index(row), roles);
    }
    if (previousCount != m_items.size())
        emit countChanged();
}

void NotesModel::requestPage(int offset, bool append)
{
    const quint64 requestSerial = ++m_requestSerial;
    if (append) {
        setLoadingMore(true);
    } else {
        setLoading(true);
        setLoadingMore(false);
    }

    const bool searchBody = wantsBodySearch();
    if (searchBody && m_bodySearchId.isEmpty())
        m_bodySearchId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto *watcher = new QDBusPendingCallWatcher(
        searchBody ? callBackendWithoutActivation(QStringLiteral("bodySearchNotesJson"),
                                                   { offset, m_pageSize, m_query, m_bodySearchId })
                   : callBackendWithoutActivation(QStringLiteral("notesJson"), { offset, m_pageSize, m_query }),
        this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, requestSerial, append, searchBody]() {
        const QDBusPendingReply<QString> reply = *watcher;
        watcher->deleteLater();
        if (requestSerial != m_requestSerial)
            return;

        // Keep pagination blocked until both the rows and hasMore have been
        // committed. QML can synchronously ask for more on model/size changes.
        const auto finish = [this, requestSerial, append] {
            if (requestSerial != m_requestSerial)
                return;
            if (append)
                setLoadingMore(false);
            else
                setLoading(false);
        };
        if (reply.isError()) {
            if (searchBody && reply.error().type() == QDBusError::UnknownMethod) {
                // A running backend from before the applet update can still
                // serve ordinary notes. Do not present those as body matches.
                m_bodySearchId.clear();
                m_searchInBody = false;
                emit searchInBodyChanged();
                setSearchingBody(false);
                refresh();
                return;
            }
            qCWarning(logPlasmoid) << "Failed to fetch notes:" << reply.error().message();
            setHasMore(false);
            setSearchingBody(false);
            finish();
            return;
        }

        QList<Item> items;
        bool hasMore = false;
        QString revision;
        int visibleRows = 15;
        bool searchingBody = false;
        if (!parseNotesResponse(reply.value(), &items, &hasMore, &revision, &visibleRows, &searchingBody)) {
            setHasMore(false);
            setSearchingBody(false);
            finish();
            return;
        }

        if (append) {
            QSet<QPair<QString, QString>> existing;
            for (const auto &item : std::as_const(m_items))
                existing.insert(qMakePair(item.storageId, item.id));
            bool shifted = revision != m_pageRevision;
            for (const auto &item : std::as_const(items))
                shifted = shifted || existing.contains(qMakePair(item.storageId, item.id));
            if (shifted) {
                // A page from a different ordered snapshot cannot be appended.
                // Re-fetch from the start; this also handles overlapping pages
                // returned by an older backend without revision support.
                refresh();
                return;
            }
        }

        if (m_visibleRows != visibleRows) {
            m_visibleRows = visibleRows;
            emit visibleRowsChanged();
        }

        if (append) {
            if (!items.isEmpty()) {
                const int first = m_items.size();
                beginInsertRows({}, first, first + items.size() - 1);
                for (auto &item : items)
                    m_items.append(std::move(item));
                endInsertRows();
                emit countChanged();
            }
        } else {
            reconcileFirstPage(items);
            m_pageRevision = revision;
        }

        setSearchingBody(searchingBody);
        setHasMore(hasMore);
        finish();
    });
}

void NotesModel::openNote(int row, QWindow *activationWindow)
{
    if (!m_available || !m_interface || row < 0 || row >= m_items.size())
        return;
    const auto &item = m_items.at(row);
    callWithActivationToken(QStringLiteral("openNote"), { item.storageId, item.id }, activationWindow);
}

void NotesModel::createNote(QWindow *activationWindow)
{
    callWithActivationToken(QStringLiteral("createNote"), {}, activationWindow);
}
void NotesModel::showNoteManager(QWindow *activationWindow)
{
    callWithActivationToken(QStringLiteral("showNoteManager"), {}, activationWindow);
}
void NotesModel::showOptions(QWindow *activationWindow)
{
    callWithActivationToken(QStringLiteral("showOptions"), {}, activationWindow);
}
void NotesModel::showAbout(QWindow *activationWindow)
{
    callWithActivationToken(QStringLiteral("showAbout"), {}, activationWindow);
}
void NotesModel::quit()
{
    m_pendingCall.clear();
    call(QStringLiteral("quit"));
}

void NotesModel::setConnectivity(int state, const QString &text)
{
    if (m_connectivityState == state && m_connectivityText == text)
        return;
    m_connectivityState = state;
    m_connectivityText  = text;
    emit connectivityChanged();
}

void NotesModel::refreshConnectivity()
{
    if (!m_available)
        return;

    const quint64 serial = ++m_connectivitySerial;
    auto         *watcher
        = new QDBusPendingCallWatcher(callBackendWithoutActivation(QStringLiteral("storageConnectivityJson")), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, serial] {
        const QDBusPendingReply<QString> reply = *watcher;
        watcher->deleteLater();
        if (serial != m_connectivitySerial || !m_available)
            return;
        if (reply.isError())
            return;
        const auto result = QJsonDocument::fromJson(reply.value().toUtf8());
        if (!result.isObject())
            return;
        const auto data = result.object();
        setConnectivity(data.value(QStringLiteral("state")).toInt(), data.value(QStringLiteral("summary")).toString());
    });
}

void NotesModel::serviceRegistered()
{
    createInterface();
    m_starting = false;
    setAvailable(true);
    refresh();
    refreshConnectivity();
    runPendingCall();
}

void NotesModel::serviceUnregistered()
{
    ++m_requestSerial;
    ++m_connectivitySerial;
    m_bodySearchId.clear();
    setSearchingBody(false);
    setConnectivity(0, {});
    m_starting = false;
    m_pendingCall.clear();
    m_queryRefreshTimer->stop();
    setAvailable(false);
    setHasMore(false);
    setLoading(false);
    setLoadingMore(false);
    m_pageRevision.clear();
    delete m_interface;
    m_interface = nullptr;
    if (!m_items.isEmpty()) {
        beginResetModel();
        m_items.clear();
        endResetModel();
        emit countChanged();
    }
}

void NotesModel::setAvailable(bool available)
{
    if (m_available == available)
        return;
    m_available = available;
    emit availableChanged();
}

void NotesModel::setLoading(bool loading)
{
    if (m_loading == loading)
        return;
    m_loading = loading;
    emit loadingChanged();
}

void NotesModel::setLoadingMore(bool loadingMore)
{
    if (m_loadingMore == loadingMore)
        return;
    m_loadingMore = loadingMore;
    emit loadingMoreChanged();
}

void NotesModel::setSearchingBody(bool searching)
{
    if (m_searchingBody == searching)
        return;
    m_searchingBody = searching;
    emit searchingBodyChanged();
}

void NotesModel::setHasMore(bool hasMore)
{
    if (m_hasMore == hasMore)
        return;
    m_hasMore = hasMore;
    emit hasMoreChanged();
}

void NotesModel::call(const QString &method)
{
    if (m_available && m_interface)
        callBackendWithoutActivation(method);
}

void NotesModel::callWithActivationToken(const QString &method, const QVariantList &arguments,
                                         QWindow *activationWindow)
{
    if (!m_available || !m_interface) {
        if (arguments.isEmpty())
            callOrStart(method);
        return;
    }

    auto callMethod = [this, method, arguments]() {
        if (!m_available || !m_interface)
            return;

        callBackendWithoutActivation(method, arguments);
    };

    if (!activationWindow || !KWindowSystem::isPlatformWayland()) {
        callMethod();
        return;
    }

    auto *watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, callMethod]() {
        const QString token = watcher->result();
        watcher->deleteLater();

        if (!token.isEmpty() && m_available && m_interface)
            callBackendWithoutActivation(QStringLiteral("setXdgActivationToken"), { token });

        callMethod();
    });
    watcher->setFuture(KWaylandExtras::xdgActivationToken(activationWindow, QStringLiteral("anykeep")));
}

bool NotesModel::requestBackend()
{
    if (m_available || m_starting)
        return true;

    auto *watcher = requestBackendActivation(this);
    if (!watcher)
        return false;

    m_starting = true;
    setLoading(true);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
        const QDBusPendingReply<quint32> reply = *watcher;
        watcher->deleteLater();
        if (!reply.isError() || m_available)
            return;

        qCWarning(logPlasmoid) << "Failed to activate AnyKeep:" << reply.error().message();
        m_starting = false;
        m_pendingCall.clear();
        setLoading(false);
    });

    QTimer::singleShot(10000, this, [this]() {
        if (m_available)
            return;

        m_starting = false;
        m_pendingCall.clear();
        setLoading(false);
    });
    return true;
}

void NotesModel::activate() { requestBackend(); }

void NotesModel::callOrStart(const QString &method)
{
    if (m_available && m_interface) {
        callBackendWithoutActivation(method);
        return;
    }

    m_pendingCall = method;
    if (!requestBackend())
        m_pendingCall.clear();
}

void NotesModel::runPendingCall()
{
    if (m_pendingCall.isEmpty() || !m_available || !m_interface)
        return;

    const QString method = std::exchange(m_pendingCall, QString());
    callBackendWithoutActivation(method);
}

void NotesModel::createInterface()
{
    delete m_interface;
    m_interface = new QDBusInterface(QLatin1String(ServiceName), QLatin1String(ObjectPath),
                                     QLatin1String(InterfaceName), QDBusConnection::sessionBus(), this);
}

StickyNoteModel::StickyNoteModel(QObject *parent) : QObject(parent)
{
    auto bus         = QDBusConnection::sessionBus();
    m_serviceWatcher = new QDBusServiceWatcher(
        QLatin1String(ServiceName), bus,
        QDBusServiceWatcher::WatchForRegistration | QDBusServiceWatcher::WatchForUnregistration, this);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceRegistered, this, &StickyNoteModel::serviceRegistered);
    connect(m_serviceWatcher, &QDBusServiceWatcher::serviceUnregistered, this, &StickyNoteModel::serviceUnregistered);
    bus.connect(QLatin1String(ServiceName), QLatin1String(ObjectPath), QLatin1String(InterfaceName),
                QStringLiteral("stickyNotesChanged"), this, SLOT(refresh()));

    const auto reply = bus.interface()->isServiceRegistered(QLatin1String(ServiceName));
    setAvailable(reply.isValid() && reply.value());
    if (m_available)
        createInterface();
}

void StickyNoteModel::setPresentationId(const QString &presentationId)
{
    if (m_presentationId == presentationId)
        return;
    m_presentationId = presentationId;
    emit presentationIdChanged();
    refresh();
}

void StickyNoteModel::refresh()
{
    if (!m_available || !m_interface || m_presentationId.isEmpty()) {
        clear();
        return;
    }

    const quint64 serial  = ++m_requestSerial;
    auto         *watcher = new QDBusPendingCallWatcher(
        callBackendWithoutActivation(QStringLiteral("stickyNoteForPresentationJson"), { m_presentationId }), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, serial]() {
        const QDBusPendingReply<QString> reply = *watcher;
        watcher->deleteLater();
        if (serial != m_requestSerial)
            return;
        if (reply.isError()) {
            qCWarning(logPlasmoid) << "Failed to fetch sticky note:" << reply.error().message();
            m_openWhenAvailable = false;
            clear();
            return;
        }

        QJsonParseError error;
        const auto      document = QJsonDocument::fromJson(reply.value().toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            m_openWhenAvailable = false;
            clear();
            return;
        }
        const auto object   = document.object();
        const auto stickyId = object.value(QStringLiteral("stickyId")).toString();
        if (stickyId.isEmpty()) {
            m_openWhenAvailable = false;
            clear();
            return;
        }
        m_stickyId = stickyId;
        m_title    = object.value(QStringLiteral("title")).toString();
        m_body     = object.value(QStringLiteral("body")).toString();
        emit noteChanged();

        if (std::exchange(m_openWhenAvailable, false) && m_available && m_interface)
            callBackendWithoutActivation(QStringLiteral("openStickyNote"), { m_stickyId });
    });
}

void StickyNoteModel::open()
{
    if (m_available && m_interface && !m_stickyId.isEmpty()) {
        callBackendWithoutActivation(QStringLiteral("openStickyNote"), { m_stickyId });
        return;
    }

    if (m_presentationId.isEmpty())
        return;

    m_openWhenAvailable = true;
    if (!requestBackend())
        m_openWhenAvailable = false;
}

void StickyNoteModel::unpin()
{
    if (m_available && m_interface && !m_stickyId.isEmpty())
        callBackendWithoutActivation(QStringLiteral("unpinStickyNote"), { m_stickyId });
}

void StickyNoteModel::serviceRegistered()
{
    m_starting = false;
    createInterface();
    setAvailable(true);
    refresh();
}

void StickyNoteModel::serviceUnregistered()
{
    ++m_requestSerial;
    m_starting          = false;
    m_openWhenAvailable = false;
    delete m_interface;
    m_interface = nullptr;
    setAvailable(false);
    clear();
}

bool StickyNoteModel::requestBackend()
{
    if (m_available || m_starting)
        return true;

    auto *watcher = requestBackendActivation(this);
    if (!watcher)
        return false;

    m_starting = true;
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher]() {
        const QDBusPendingReply<quint32> reply = *watcher;
        watcher->deleteLater();
        if (!reply.isError() || m_available)
            return;

        qCWarning(logPlasmoid) << "Failed to activate AnyKeep for sticky note:" << reply.error().message();
        m_starting          = false;
        m_openWhenAvailable = false;
    });

    QTimer::singleShot(10000, this, [this]() {
        if (m_available)
            return;

        m_starting          = false;
        m_openWhenAvailable = false;
    });
    return true;
}

void StickyNoteModel::createInterface()
{
    delete m_interface;
    m_interface = new QDBusInterface(QLatin1String(ServiceName), QLatin1String(ObjectPath),
                                     QLatin1String(InterfaceName), QDBusConnection::sessionBus(), this);
}

void StickyNoteModel::clear()
{
    if (m_stickyId.isEmpty() && m_title.isEmpty() && m_body.isEmpty())
        return;
    m_stickyId.clear();
    m_title.clear();
    m_body.clear();
    emit noteChanged();
}

void StickyNoteModel::setAvailable(bool available)
{
    if (m_available == available)
        return;
    m_available = available;
    emit availableChanged();
}
