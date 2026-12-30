#include "desktoptrayicon.h"

#include <QAction>
#include <QBackingStore>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QSurfaceFormat>
#include <QWindow>
#include <qpa/qplatformnativeinterface.h>
#include <qpa/qplatformscreen.h>
#ifdef ANYKEEP_DBUS_AVAILABLE
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#endif
#include <QGuiApplication>
#include <private/qguiapplication_p.h>
#include <qpa/qplatformmenu.h>
#include <qpa/qplatformsystemtrayicon.h>
#include <qpa/qplatformtheme.h>

namespace AnyKeep {

namespace {
    // X11 panels using the XEmbed tray protocol may not expose a native QPA
    // system tray icon (unlike StatusNotifierItem hosts). Use a raster QWindow
    // and let Qt's XCB integration handle docking, visuals and reparenting.
    class XembedIconWindow final : public QWindow {
    public:
        explicit XembedIconWindow(DesktopTrayIcon *tray) : tray_(tray), backing_(this)
        {
            setObjectName(QStringLiteral("QSystemTrayIconSysWindow"));
            setFlags(Qt::Window | Qt::FramelessWindowHint | Qt::BypassWindowManagerHint);
            setSurfaceType(QSurface::RasterSurface);
            QSurfaceFormat format;
            format.setAlphaBufferSize(8);
            setFormat(format);
            resize(22, 22);
        }
        void setIcon(const QIcon &icon)
        {
            icon_ = icon;
            requestUpdate();
        }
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
            if (event->button() == Qt::LeftButton)
                emit tray_->activated(DesktopTrayIcon::Trigger);
            else if (event->button() == Qt::RightButton)
                emit tray_->activated(DesktopTrayIcon::Context);
            else if (event->button() == Qt::MiddleButton)
                emit tray_->activated(DesktopTrayIcon::MiddleClick);
        }
        void mouseDoubleClickEvent(QMouseEvent *event) override
        {
            if (event->button() == Qt::LeftButton)
                emit tray_->activated(DesktopTrayIcon::DoubleClick);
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
        DesktopTrayIcon *tray_;
        QBackingStore backing_;
        QIcon icon_;
    };
}

struct DesktopTrayIcon::Private {
    std::unique_ptr<QPlatformSystemTrayIcon> native;
    std::unique_ptr<QPlatformMenu> menu;
    std::unique_ptr<XembedIconWindow> xembed;
    uint notificationId = 0;
    uint notificationGeneration = 0;
    QIcon icon;
    QString toolTip;
    bool shown = false;
};

DesktopTrayIcon::DesktopTrayIcon(QObject *parent) : QObject(parent), d(std::make_unique<Private>())
{
    auto *theme = QGuiApplicationPrivate::platformTheme();
    if (theme)
        d->native.reset(theme->createPlatformSystemTrayIcon());
    if (!d->native) {
        if (QGuiApplication::platformName() == QStringLiteral("xcb")) {
            // The signal is defined in the XCB platform plugin, not QtGui's
            // abstract native interface.
            connect(QGuiApplication::platformNativeInterface(), SIGNAL(systemTrayWindowChanged(QScreen*)),
                    this, SLOT(refreshXembed()));
        }
#ifdef ANYKEEP_DBUS_AVAILABLE
        QDBusConnection::sessionBus().connect(QStringLiteral("org.freedesktop.Notifications"),
            QStringLiteral("/org/freedesktop/Notifications"), QStringLiteral("org.freedesktop.Notifications"),
            QStringLiteral("ActionInvoked"), this, SLOT(notificationInvoked(uint,QString)));
#endif
        return;
    }

    connect(d->native.get(), &QPlatformSystemTrayIcon::activated, this,
            [this](QPlatformSystemTrayIcon::ActivationReason reason) {
        switch (reason) {
        case QPlatformSystemTrayIcon::Context:
            // Windows requests the actual context menu through the separate
            // QPA signal; avoid opening then immediately closing it twice.
            if (QGuiApplication::platformName() != QStringLiteral("windows"))
                emit activated(Context);
            break;
        case QPlatformSystemTrayIcon::DoubleClick: emit activated(DoubleClick); break;
        case QPlatformSystemTrayIcon::Trigger: emit activated(Trigger); break;
        case QPlatformSystemTrayIcon::MiddleClick: emit activated(MiddleClick); break;
        default: emit activated(Unknown); break;
        }
    });
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        connect(d->native.get(), &QPlatformSystemTrayIcon::contextMenuRequested, this,
                [this](QPoint, const QPlatformScreen *) { emit activated(Context); });
    }
    connect(d->native.get(), &QPlatformSystemTrayIcon::messageClicked, this, &DesktopTrayIcon::messageClicked);
}

DesktopTrayIcon::~DesktopTrayIcon()
{
    if (d->native && d->shown) {
        d->native->updateMenu(nullptr);
        d->native->cleanup();
    }
}

void DesktopTrayIcon::show()
{
    if (d->shown)
        return;
    d->shown = true;
    if (d->native) {
        d->native->init();
        d->native->updateIcon(d->icon);
        d->native->updateToolTip(d->toolTip);
        if (d->menu)
            d->native->updateMenu(d->menu.get());
    } else {
        refreshXembed();
    }
}

void DesktopTrayIcon::refreshXembed()
{
    d->xembed.reset();
    if (!d->shown || d->native || QGuiApplication::platformName() != QStringLiteral("xcb"))
        return;
    auto *interface = QGuiApplication::platformNativeInterface();
    if (!interface || !QGuiApplication::primaryScreen()
        || !interface->nativeResourceForScreen(QByteArrayLiteral("traywindow"), QGuiApplication::primaryScreen()))
        return;
    d->xembed = std::make_unique<XembedIconWindow>(this);
    d->xembed->setIcon(d->icon);
    d->xembed->setTitle(d->toolTip);
    d->xembed->show();
}

bool DesktopTrayIcon::isAvailable() const
{
    return d->native ? d->native->isSystemTrayAvailable() : bool(d->xembed);
}

void DesktopTrayIcon::setIcon(const QIcon &icon)
{
    d->icon = icon;
    if (d->native && d->shown)
        d->native->updateIcon(icon);
    if (d->xembed)
        d->xembed->setIcon(icon);
}

void DesktopTrayIcon::setToolTip(const QString &text)
{
    d->toolTip = text;
    if (d->native && d->shown)
        d->native->updateToolTip(text);
    if (d->xembed)
        d->xembed->setTitle(text);
}

QRect DesktopTrayIcon::geometry() const
{
    if (d->xembed)
        return QRect(d->xembed->mapToGlobal(QPoint()), d->xembed->size());
    return d->native && d->shown ? d->native->geometry() : QRect();
}

bool DesktopTrayIcon::setMenuActions(const QList<QAction *> &actions)
{
    if (!d->native || QGuiApplication::platformName() == QStringLiteral("windows"))
        return false;
    std::unique_ptr<QPlatformMenu> menu(d->native->createMenu());
    if (!menu)
        return false;

    for (auto *action : actions) {
        auto *item = menu->createMenuItem();
        if (!item)
            return false;
        item->setParent(menu.get());
        item->setTag(reinterpret_cast<quintptr>(item));
        if (!action) {
            item->setIsSeparator(true);
        } else {
            const auto sync = [nativeMenu = menu.get(), item, action] {
                item->setText(action->text());
                item->setIcon(action->icon());
                item->setVisible(action->isVisible());
                item->setEnabled(action->isEnabled());
                nativeMenu->syncMenuItem(item);
            };
            item->setRole(QPlatformMenuItem::NoRole);
            item->setText(action->text());
            item->setIcon(action->icon());
            item->setVisible(action->isVisible());
            item->setEnabled(action->isEnabled());
            connect(action, &QAction::changed, menu.get(), sync);
            connect(item, &QPlatformMenuItem::activated, action, &QAction::trigger);
        }
        menu->insertMenuItem(item, nullptr);
    }

    if (d->shown)
        d->native->updateMenu(menu.get());
    d->menu = std::move(menu);
    return true;
}

void DesktopTrayIcon::showMessage(const QString &title, const QString &message, bool error, int timeout)
{
    if (d->native && d->shown) {
        d->native->showMessage(title, message, QIcon(), error ? QPlatformSystemTrayIcon::Warning
                                                             : QPlatformSystemTrayIcon::Information, timeout);
        return;
    }
#ifdef ANYKEEP_DBUS_AVAILABLE
    // XEmbed has no QtGui balloon implementation. Desktop notification
    // servers are independent of the panel and can still provide actions.
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;
    const uint generation = ++d->notificationGeneration;
    d->notificationId = 0;
    auto call = QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("/org/freedesktop/Notifications"), QStringLiteral("org.freedesktop.Notifications"),
        QStringLiteral("Notify"));
    const QVariantMap hints{{QStringLiteral("urgency"), QVariant::fromValue(uchar(error ? 2 : 1))}};
    call << QStringLiteral("AnyKeep") << uint(0) << QStringLiteral("anykeep") << title << message
         << QStringList{QStringLiteral("default"), tr("Open")} << hints << timeout;
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, generation, watcher] {
        QDBusPendingReply<uint> reply = *watcher;
        if (!reply.isError() && generation == d->notificationGeneration)
            d->notificationId = reply.value();
        watcher->deleteLater();
    });
#endif
}

void DesktopTrayIcon::notificationInvoked(uint id, const QString &action)
{
    if (d->notificationId && id == d->notificationId && action == QStringLiteral("default")) {
        d->notificationId = 0;
        emit messageClicked();
    }
}

}
