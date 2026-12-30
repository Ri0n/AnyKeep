#include "traybackend.h"

#include <QAction>
#include <QBackingStore>
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QSurfaceFormat>
#include <QTimer>
#include <QWindow>
#include <QtEndian>

#ifdef ANYKEEP_DBUS_AVAILABLE
#include <QDBusArgument>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusMetaType>
#include <QDBusObjectPath>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusServiceWatcher>
#include <QDBusVariant>
#include <QUuid>
#endif
#ifdef ANYKEEP_TRAY_XCB
#include <xcb/xcb.h>
#include <cstdlib>
#endif

namespace AnyKeep {

#ifdef ANYKEEP_DBUS_AVAILABLE
namespace TrayDBus {

struct IconPixmap {
    int width = 0;
    int height = 0;
    QByteArray pixels;
};
using IconPixmaps = QList<IconPixmap>;
struct ToolTip {
    QString iconName;
    IconPixmaps icon;
    QString title;
    QString description;
};
struct MenuEvent {
    int id = 0;
    QString name;
    QDBusVariant data;
    uint timestamp = 0;
};
using MenuEvents = QList<MenuEvent>;
struct MenuLayout {
    int id = 0;
    QVariantMap properties;
    QList<QDBusVariant> children;
};
struct MenuProperties {
    int id = 0;
    QVariantMap properties;
};
using MenuPropertyList = QList<MenuProperties>;

QDBusArgument &operator<<(QDBusArgument &a, const IconPixmap &p)
{
    a.beginStructure();
    a << p.width << p.height << p.pixels;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, IconPixmap &p)
{
    a.beginStructure();
    a >> p.width >> p.height >> p.pixels;
    a.endStructure();
    return a;
}
QDBusArgument &operator<<(QDBusArgument &a, const ToolTip &p)
{
    a.beginStructure();
    a << p.iconName << p.icon << p.title << p.description;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, ToolTip &p)
{
    a.beginStructure();
    a >> p.iconName >> p.icon >> p.title >> p.description;
    a.endStructure();
    return a;
}
QDBusArgument &operator<<(QDBusArgument &a, const MenuEvent &p)
{
    a.beginStructure();
    a << p.id << p.name << p.data << p.timestamp;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, MenuEvent &p)
{
    a.beginStructure();
    a >> p.id >> p.name >> p.data >> p.timestamp;
    a.endStructure();
    return a;
}
QDBusArgument &operator<<(QDBusArgument &a, const MenuLayout &p)
{
    a.beginStructure();
    a << p.id << p.properties << p.children;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, MenuLayout &p)
{
    a.beginStructure();
    a >> p.id >> p.properties >> p.children;
    a.endStructure();
    return a;
}
QDBusArgument &operator<<(QDBusArgument &a, const MenuProperties &p)
{
    a.beginStructure();
    a << p.id << p.properties;
    a.endStructure();
    return a;
}
const QDBusArgument &operator>>(const QDBusArgument &a, MenuProperties &p)
{
    a.beginStructure();
    a >> p.id >> p.properties;
    a.endStructure();
    return a;
}

} // namespace TrayDBus
} // namespace AnyKeep

Q_DECLARE_METATYPE(AnyKeep::TrayDBus::IconPixmap)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::IconPixmaps)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::ToolTip)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::MenuEvent)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::MenuEvents)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::MenuLayout)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::MenuProperties)
Q_DECLARE_METATYPE(AnyKeep::TrayDBus::MenuPropertyList)

namespace AnyKeep {
namespace {

using TrayDBus::IconPixmaps;
using TrayDBus::MenuLayout;
using TrayDBus::MenuPropertyList;
using TrayDBus::MenuProperties;
constexpr auto watcherName = "org.kde.StatusNotifierWatcher";
constexpr auto watcherPath = "/StatusNotifierWatcher";
constexpr auto itemPath = "/StatusNotifierItem";
constexpr auto menuPath = "/MenuBar";

IconPixmaps iconPixmaps(const QIcon &icon)
{
    IconPixmaps result;
    for (int size : {16, 22, 32, 48}) {
        QImage image = icon.pixmap(size, size).toImage().convertToFormat(QImage::Format_ARGB32);
        if (image.isNull())
            continue;
        QByteArray bytes(image.width() * image.height() * 4, Qt::Uninitialized);
        for (int y = 0; y < image.height(); ++y) {
            const auto *row = reinterpret_cast<const quint32 *>(image.constScanLine(y));
            for (int x = 0; x < image.width(); ++x)
                qToBigEndian(row[x], bytes.data() + (y * image.width() + x) * 4);
        }
        result.append({image.width(), image.height(), bytes});
    }
    return result;
}

// A flat DBusMenu is enough for the base tray's list of QAction objects.
// Export a stable ID per action without a dependency on Qt Widgets.
class DBusMenu final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.canonical.dbusmenu")
    Q_PROPERTY(uint Version READ version CONSTANT)
    Q_PROPERTY(QString TextDirection READ textDirection CONSTANT)
    Q_PROPERTY(QString Status READ status CONSTANT)
    Q_PROPERTY(QStringList IconThemePath READ iconThemePath CONSTANT)
public:
    using QObject::QObject;
    uint version() const { return 3; }
    QString textDirection() const { return QStringLiteral("ltr"); }
    QString status() const { return QStringLiteral("normal"); }
    QStringList iconThemePath() const { return {}; }

    void setActions(const QList<QAction *> &actions)
    {
        for (const auto &connection : connections_)
            disconnect(connection);
        connections_.clear();
        actions_.clear();
        for (auto *action : actions) {
            actions_.append(action);
            if (action) {
                connections_.append(connect(action, &QAction::changed, this, &DBusMenu::changed));
                connections_.append(connect(action, &QObject::destroyed, this, &DBusMenu::changed));
            }
        }
        changed();
    }

public slots:
    void GetLayout(int parentId, int recursionDepth, const QStringList &propertyNames,
                   uint &revision, AnyKeep::TrayDBus::MenuLayout &layout) const
    {
        revision = revision_;
        layout = {parentId, properties(parentId, propertyNames), {}};
        if (parentId == 0 && recursionDepth != 0) {
            for (int id = 1; id <= actions_.size(); ++id)
                layout.children.append(QDBusVariant(QVariant::fromValue(MenuLayout{id, properties(id, propertyNames), {}})));
        }
    }
    AnyKeep::TrayDBus::MenuPropertyList GetGroupProperties(const QList<int> &ids, const QStringList &names) const
    {
        MenuPropertyList result;
        if (ids.isEmpty()) {
            for (int id = 0; id <= actions_.size(); ++id)
                result.append({id, properties(id, names)});
        } else {
            for (int id : ids)
                result.append({id, properties(id, names)});
        }
        return result;
    }
    QDBusVariant GetProperty(int id, const QString &name) const
    {
        return QDBusVariant(properties(id, {name}).value(name, QString()));
    }
    void Event(int id, const QString &event, const QDBusVariant &, uint)
    {
        if (event == QStringLiteral("clicked") && id > 0 && id <= actions_.size()
            && actions_[id - 1] && actions_[id - 1]->isEnabled())
            actions_[id - 1]->trigger();
    }
    QList<int> EventGroup(const AnyKeep::TrayDBus::MenuEvents &events)
    {
        QList<int> errors;
        for (const auto &event : events) {
            if (event.id > 0 && event.id <= actions_.size())
                Event(event.id, event.name, event.data, event.timestamp);
            else
                errors.append(event.id);
        }
        return errors;
    }
    bool AboutToShow(int) const { return false; }
    void AboutToShowGroup(const QList<int> &ids, QList<int> &updates, QList<int> &errors) const
    {
        updates.clear();
        errors.clear();
        for (int id : ids) {
            if (id < 0 || id > actions_.size())
                errors.append(id);
        }
    }

signals:
    void LayoutUpdated(uint revision, int parent);

private:
    QVariantMap properties(int id, const QStringList &names) const
    {
        QVariantMap map;
        if (id == 0) {
            map.insert(QStringLiteral("children-display"), QStringLiteral("submenu"));
        } else if (id > 0 && id <= actions_.size()) {
            const auto action = actions_[id - 1];
            if (!action) {
                map.insert(QStringLiteral("type"), QStringLiteral("separator"));
            } else {
                QString label = action->text();
                label.replace('_', QStringLiteral("__"));
                label.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
                label.replace('&', '_');
                label.replace(QChar(1), '&');
                map = {{QStringLiteral("label"), label}, {QStringLiteral("enabled"), action->isEnabled()},
                       {QStringLiteral("visible"), action->isVisible()}};
                if (!action->icon().name().isEmpty())
                    map.insert(QStringLiteral("icon-name"), action->icon().name());
                if (action->isCheckable()) {
                    map.insert(QStringLiteral("toggle-type"), QStringLiteral("checkmark"));
                    map.insert(QStringLiteral("toggle-state"), action->isChecked() ? 1 : 0);
                }
            }
        }
        if (!names.isEmpty()) {
            for (auto it = map.begin(); it != map.end();) {
                if (!names.contains(it.key()))
                    it = map.erase(it);
                else
                    ++it;
            }
        }
        return map;
    }
    void changed() { emit LayoutUpdated(++revision_, 0); }
    uint revision_ = 1;
    QList<QPointer<QAction>> actions_;
    QList<QMetaObject::Connection> connections_;
};

class SniItem final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.StatusNotifierItem")
    Q_PROPERTY(QString Category READ category CONSTANT)
    Q_PROPERTY(QString Id READ id CONSTANT)
    Q_PROPERTY(QString Title READ title)
    Q_PROPERTY(QString Status READ status CONSTANT)
    Q_PROPERTY(int WindowId READ windowId CONSTANT)
    Q_PROPERTY(QString IconName READ iconName CONSTANT)
    Q_PROPERTY(AnyKeep::TrayDBus::IconPixmaps IconPixmap READ pixmaps)
    Q_PROPERTY(QString AttentionIconName READ iconName CONSTANT)
    Q_PROPERTY(QString OverlayIconName READ iconName CONSTANT)
    Q_PROPERTY(AnyKeep::TrayDBus::IconPixmaps OverlayIconPixmap READ emptyPixmaps CONSTANT)
    Q_PROPERTY(AnyKeep::TrayDBus::IconPixmaps AttentionIconPixmap READ emptyPixmaps CONSTANT)
    Q_PROPERTY(AnyKeep::TrayDBus::ToolTip ToolTip READ toolTip)
    Q_PROPERTY(QDBusObjectPath Menu READ menu CONSTANT)
    Q_PROPERTY(bool ItemIsMenu READ itemIsMenu CONSTANT)
public:
    explicit SniItem(DesktopTrayIcon *owner) : owner_(owner) {}
    QString category() const { return QStringLiteral("ApplicationStatus"); }
    QString id() const { return QStringLiteral("anykeep"); }
    QString title() const { return title_; }
    QString status() const { return QStringLiteral("Active"); }
    int windowId() const { return 0; }
    QString iconName() const { return {}; }
    IconPixmaps pixmaps() const { return pixmaps_; }
    IconPixmaps emptyPixmaps() const { return {}; }
    TrayDBus::ToolTip toolTip() const { return {{}, pixmaps_, title_, {}}; }
    QDBusObjectPath menu() const { return QDBusObjectPath(QLatin1String(menuPath)); }
    bool itemIsMenu() const { return false; }
    void setIcon(const QIcon &icon) { pixmaps_ = iconPixmaps(icon); emit NewIcon(); emit NewToolTip(); }
    void setTitle(const QString &text) { title_ = text; emit NewTitle(); emit NewToolTip(); }

public slots:
    void Activate(int, int) { emit owner_->activated(DesktopTrayIcon::Trigger); }
    void SecondaryActivate(int, int) { emit owner_->activated(DesktopTrayIcon::MiddleClick); }
    void ContextMenu(int, int) { emit owner_->activated(DesktopTrayIcon::Context); }
    void Scroll(int, const QString &) {}

signals:
    void NewIcon();
    void NewTitle();
    void NewToolTip();

private:
    DesktopTrayIcon *owner_;
    QString title_ = QStringLiteral("AnyKeep");
    IconPixmaps pixmaps_;
};

} // namespace
#endif // ANYKEEP_DBUS_AVAILABLE

#ifdef ANYKEEP_TRAY_XCB
namespace {

class XembedWindow final : public QWindow {
public:
    explicit XembedWindow(DesktopTrayIcon *owner) : owner_(owner), backing_(this)
    {
        setFlags(Qt::Window | Qt::FramelessWindowHint | Qt::BypassWindowManagerHint);
        setSurfaceType(QSurface::RasterSurface);
        QSurfaceFormat format;
        format.setAlphaBufferSize(8);
        setFormat(format);
        resize(22, 22);
    }
    void setIcon(const QIcon &icon) { icon_ = icon; requestUpdate(); }
protected:
    void exposeEvent(QExposeEvent *) override { render(); }
    void resizeEvent(QResizeEvent *) override { requestUpdate(); }
    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::UpdateRequest) {
            render();
            return true;
        }
        return QWindow::event(event);
    }
    void mousePressEvent(QMouseEvent *event) override
    {
        switch (event->button()) {
        case Qt::LeftButton: emit owner_->activated(DesktopTrayIcon::Trigger); break;
        case Qt::RightButton: emit owner_->activated(DesktopTrayIcon::Context); break;
        case Qt::MiddleButton: emit owner_->activated(DesktopTrayIcon::MiddleClick); break;
        default: break;
        }
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton)
            emit owner_->activated(DesktopTrayIcon::DoubleClick);
    }
private:
    void render()
    {
        if (!isExposed() || size().isEmpty())
            return;
        backing_.resize(size());
        const QRect rect(QPoint(), size());
        backing_.beginPaint(rect);
        {
            QPainter painter(backing_.paintDevice());
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(rect, Qt::transparent);
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            icon_.paint(&painter, rect);
        }
        backing_.endPaint();
        backing_.flush(rect);
    }
    DesktopTrayIcon *owner_;
    QBackingStore backing_;
    QIcon icon_;
};

class XembedTray {
public:
    explicit XembedTray(DesktopTrayIcon *owner) : owner_(owner)
    {
        if (QGuiApplication::platformName() != QStringLiteral("xcb"))
            return;
        int screen = 0;
        connection_ = xcb_connect(nullptr, &screen);
        if (!connection_ || xcb_connection_has_error(connection_))
            return;
        selection_ = atom(QByteArrayLiteral("_NET_SYSTEM_TRAY_S") + QByteArray::number(screen));
        opcode_ = atom(QByteArrayLiteral("_NET_SYSTEM_TRAY_OPCODE"));
        info_ = atom(QByteArrayLiteral("_XEMBED_INFO"));
    }
    ~XembedTray()
    {
        window_.reset();
        if (connection_)
            xcb_disconnect(connection_);
    }
    bool available() const { return bool(window_); }
    QRect geometry() const { return window_ ? QRect(window_->mapToGlobal(QPoint()), window_->size()) : QRect(); }
    void setIcon(const QIcon &icon) { if (window_) window_->setIcon(icon); }
    void setToolTip(const QString &text) { if (window_) window_->setTitle(text); }
    void hide() { window_.reset(); manager_ = XCB_WINDOW_NONE; }

    void refresh(const QIcon &icon, const QString &toolTip)
    {
        if (!connection_ || !selection_ || !opcode_ || !info_ || xcb_connection_has_error(connection_))
            return;
        auto *reply = xcb_get_selection_owner_reply(connection_, xcb_get_selection_owner(connection_, selection_), nullptr);
        if (!reply)
            return;
        const auto manager = reply->owner;
        std::free(reply);
        if (manager == manager_ && window_)
            return;
        hide();
        if (manager == XCB_WINDOW_NONE)
            return;

        auto window = std::make_unique<XembedWindow>(owner_);
        window->setIcon(icon);
        window->setTitle(toolTip);
        window->create();
        QGuiApplication::sync();
        const auto id = xcb_window_t(window->winId());
        const uint32_t info[] = {0, 1}; // XEmbed version 0, mapped
        if (!checked(xcb_change_property_checked(connection_, XCB_PROP_MODE_REPLACE, id, info_, info_, 32, 2, info)))
            return;
        xcb_client_message_event_t event {};
        event.response_type = XCB_CLIENT_MESSAGE;
        event.format = 32;
        event.window = manager;
        event.type = opcode_;
        event.data.data32[0] = XCB_CURRENT_TIME;
        event.data.data32[1] = 0; // SYSTEM_TRAY_REQUEST_DOCK
        event.data.data32[2] = id;
        if (!checked(xcb_send_event_checked(connection_, false, manager, XCB_EVENT_MASK_NO_EVENT,
                                            reinterpret_cast<const char *>(&event))))
            return;
        manager_ = manager;
        window_ = std::move(window);
        window_->show();
    }
private:
    xcb_atom_t atom(const QByteArray &name)
    {
        auto *reply = xcb_intern_atom_reply(connection_, xcb_intern_atom(connection_, false, name.size(), name.data()), nullptr);
        if (!reply)
            return XCB_ATOM_NONE;
        const auto result = reply->atom;
        std::free(reply);
        return result;
    }
    bool checked(xcb_void_cookie_t cookie)
    {
        auto *error = xcb_request_check(connection_, cookie);
        const bool ok = !error;
        std::free(error);
        return ok;
    }
    DesktopTrayIcon *owner_;
    xcb_connection_t *connection_ = nullptr;
    xcb_atom_t selection_ = XCB_ATOM_NONE;
    xcb_atom_t opcode_ = XCB_ATOM_NONE;
    xcb_atom_t info_ = XCB_ATOM_NONE;
    xcb_window_t manager_ = XCB_WINDOW_NONE;
    std::unique_ptr<XembedWindow> window_;
};

} // namespace
#endif // ANYKEEP_TRAY_XCB

namespace {

class UnixTray final : public QObject, public TrayBackend {
    Q_OBJECT
public:
    explicit UnixTray(DesktopTrayIcon *owner) :
        TrayBackend(owner)
#ifdef ANYKEEP_DBUS_AVAILABLE
        , item_(owner)
#endif
#ifdef ANYKEEP_TRAY_XCB
        , xembed_(owner)
#endif
    {
#ifdef ANYKEEP_DBUS_AVAILABLE
        qDBusRegisterMetaType<TrayDBus::IconPixmap>();
        qDBusRegisterMetaType<TrayDBus::IconPixmaps>();
        qDBusRegisterMetaType<TrayDBus::ToolTip>();
        qDBusRegisterMetaType<TrayDBus::MenuEvent>();
        qDBusRegisterMetaType<TrayDBus::MenuEvents>();
        qDBusRegisterMetaType<TrayDBus::MenuLayout>();
        qDBusRegisterMetaType<TrayDBus::MenuProperties>();
        qDBusRegisterMetaType<TrayDBus::MenuPropertyList>();
        if (bus_.isConnected()) {
            exported_ = bus_.registerObject(QLatin1String(itemPath), &item_, QDBusConnection::ExportAllContents);
            if (exported_ && !bus_.registerObject(QLatin1String(menuPath), &menu_, QDBusConnection::ExportAllContents)) {
                bus_.unregisterObject(QLatin1String(itemPath));
                exported_ = false;
            }
            auto *watcher = new QDBusServiceWatcher(QLatin1String(watcherName), bus_,
                QDBusServiceWatcher::WatchForOwnerChange, this);
            connect(watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this] {
                registered_ = false;
                if (shown_)
                    registerSni();
            });
            bus_.connect(QLatin1String(watcherName), QLatin1String(watcherPath), QLatin1String(watcherName),
                         QStringLiteral("StatusNotifierHostRegistered"), this, SLOT(hostChanged()));
            bus_.connect(QLatin1String(watcherName), QLatin1String(watcherPath), QLatin1String(watcherName),
                         QStringLiteral("StatusNotifierHostUnregistered"), this, SLOT(hostChanged()));
            bus_.connect(QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("/org/freedesktop/Notifications"),
                         QStringLiteral("org.freedesktop.Notifications"), QStringLiteral("ActionInvoked"),
                         this, SLOT(notificationInvoked(uint,QString)));
        }
#endif
        // External tray managers can disappear and return independently of our
        // windows. Recheck the X11 selection owner, not the UI model.
        refresh_.setInterval(1500);
        connect(&refresh_, &QTimer::timeout, this, &UnixTray::refreshXembed);
    }

    ~UnixTray() override
    {
#ifdef ANYKEEP_DBUS_AVAILABLE
        if (exported_) {
            bus_.unregisterObject(QLatin1String(itemPath));
            bus_.unregisterObject(QLatin1String(menuPath));
        }
        // This tray has its own bus connection. Closing it also removes the
        // registered SNI service from hosts when the integration is switched.
        QDBusConnection::disconnectFromBus(connectionName_);
#endif
    }

    void show() override
    {
        if (shown_)
            return;
        shown_ = true;
#ifdef ANYKEEP_DBUS_AVAILABLE
        registerSni();
#endif
        refreshXembed();
#ifdef ANYKEEP_TRAY_XCB
        if (QGuiApplication::platformName() == QStringLiteral("xcb"))
            refresh_.start();
#endif
    }

    bool isAvailable() const override
    {
#ifdef ANYKEEP_DBUS_AVAILABLE
        if (registered_)
            return true;
#endif
#ifdef ANYKEEP_TRAY_XCB
        return xembed_.available();
#else
        return false;
#endif
    }

    void setIcon(const QIcon &icon) override
    {
        icon_ = icon;
#ifdef ANYKEEP_DBUS_AVAILABLE
        item_.setIcon(icon);
#endif
#ifdef ANYKEEP_TRAY_XCB
        xembed_.setIcon(icon);
#endif
    }
    void setToolTip(const QString &text) override
    {
        toolTip_ = text;
#ifdef ANYKEEP_DBUS_AVAILABLE
        item_.setTitle(text);
#endif
#ifdef ANYKEEP_TRAY_XCB
        xembed_.setToolTip(text);
#endif
    }

    QRect geometry() const override
    {
#ifdef ANYKEEP_TRAY_XCB
        return xembed_.geometry();
#else
        return {};
#endif
    }

    bool setMenuActions(const QList<QAction *> &actions) override
    {
#ifdef ANYKEEP_DBUS_AVAILABLE
        menu_.setActions(actions);
#else
        Q_UNUSED(actions)
#endif
        // Some hosts call ContextMenu directly instead of consuming DBusMenu,
        // and XEmbed has no menu at all. Keep the Quick context fallback.
        return false;
    }

    void showMessage(const QString &title, const QString &message, bool error, int timeout) override
    {
#ifdef ANYKEEP_DBUS_AVAILABLE
        if (!bus_.isConnected())
            return;
        const uint generation = ++notificationGeneration_;
        notificationId_ = 0;
        auto call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"),
            QStringLiteral("/org/freedesktop/Notifications"), QStringLiteral("org.freedesktop.Notifications"),
            QStringLiteral("Notify"));
        const QVariantMap hints{{QStringLiteral("urgency"), QVariant::fromValue(uchar(error ? 2 : 1))}};
        call << QStringLiteral("AnyKeep") << uint(0) << QStringLiteral("anykeep") << title << message
             << QStringList{QStringLiteral("default"), tr("Open")} << hints << timeout;
        auto *watcher = new QDBusPendingCallWatcher(bus_.asyncCall(call), this);
        connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation, watcher] {
            QDBusPendingReply<uint> reply = *watcher;
            if (!reply.isError() && generation == notificationGeneration_)
                notificationId_ = reply.value();
            watcher->deleteLater();
        });
#else
        Q_UNUSED(title)
        Q_UNUSED(message)
        Q_UNUSED(error)
        Q_UNUSED(timeout)
#endif
    }

private slots:
#ifdef ANYKEEP_DBUS_AVAILABLE
    void notificationInvoked(uint id, const QString &action)
    {
        if (notificationId_ && id == notificationId_ && action == QStringLiteral("default")) {
            notificationId_ = 0;
            emit owner_->messageClicked();
        }
    }
    void hostChanged()
    {
        if (shown_)
            registerSni();
    }
#endif

private:
    void refreshXembed()
    {
#ifdef ANYKEEP_TRAY_XCB
#ifdef ANYKEEP_DBUS_AVAILABLE
        if (registered_) {
            xembed_.hide();
            return;
        }
#endif
        if (shown_)
            xembed_.refresh(icon_, toolTip_);
#endif
    }

#ifdef ANYKEEP_DBUS_AVAILABLE
    void registerSni()
    {
        // Local D-Bus configuration is checked only on host changes, not on
        // every timer tick. Register using a path on our unique bus name.
        registered_ = false;
        if (exported_) {
            QDBusInterface watcher(QLatin1String(watcherName), QLatin1String(watcherPath),
                                   QLatin1String(watcherName), bus_);
            watcher.setTimeout(1000);
            if (watcher.isValid() && watcher.property("IsStatusNotifierHostRegistered").toBool()) {
                const auto result = watcher.call(QStringLiteral("RegisterStatusNotifierItem"), QString::fromLatin1(itemPath));
                registered_ = result.type() == QDBusMessage::ReplyMessage;
            }
        }
        refreshXembed();
    }

    const QString connectionName_ = QStringLiteral("anykeep-tray-") + QUuid::createUuid().toString(QUuid::Id128);
    QDBusConnection bus_ = QDBusConnection::connectToBus(QDBusConnection::SessionBus, connectionName_);
    SniItem item_;
    DBusMenu menu_;
    bool exported_ = false;
    bool registered_ = false;
    uint notificationId_ = 0;
    uint notificationGeneration_ = 0;
#endif
#ifdef ANYKEEP_TRAY_XCB
    XembedTray xembed_;
#endif
    QTimer refresh_;
    QIcon icon_;
    QString toolTip_;
    bool shown_ = false;
};

} // namespace

std::unique_ptr<TrayBackend> createTrayBackend(DesktopTrayIcon *owner)
{
    return std::make_unique<UnixTray>(owner);
}

} // namespace AnyKeep

#include "traybackend_unix.moc"
