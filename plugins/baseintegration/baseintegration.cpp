#include <QAction>
#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QWindow>
#include <QtPlugin>
#include <utility>

#include "baseintegration.h"
#include "baseintegrationtray.h"
#include "pluginhostinterface.h"
#include "qxtglobalshortcut.h"
#include "stickynotewindow.h"

#ifdef ANYKEEP_ENABLE_X11
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#endif

namespace AnyKeep {
static const QLatin1String stickyGeometryGroup("baseintegration/stickyPresentations");

#ifdef ANYKEEP_ENABLE_X11
static void prepareX11StickyWindowHints(QWindow *window)
{
    if (!window || QGuiApplication::platformName() != QLatin1String("xcb"))
        return;
    Display *display = XOpenDisplay(nullptr);
    if (!display)
        return;

    const ::Window xid        = window->winId();
    const Atom     atomType   = XInternAtom(display, "_NET_WM_WINDOW_TYPE", False);
    const Atom     typeNormal = XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    XChangeProperty(display, xid, atomType, XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char *>(&typeNormal), 1);

    const Atom atomState = XInternAtom(display, "_NET_WM_STATE", False);
    const Atom states[]  = { XInternAtom(display, "_NET_WM_STATE_BELOW", False),
                             XInternAtom(display, "_NET_WM_STATE_SKIP_TASKBAR", False),
                             XInternAtom(display, "_NET_WM_STATE_SKIP_PAGER", False) };
    XChangeProperty(display, xid, atomState, XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char *>(states), 3);
    XFlush(display);
    XCloseDisplay(display);
}

static void applyX11StickyWindowHints(QWindow *window)
{
    if (!window || QGuiApplication::platformName() != QLatin1String("xcb"))
        return;
    Display *display = XOpenDisplay(nullptr);
    if (!display)
        return;

    const ::Window xid        = window->winId();
    const Atom     atomType   = XInternAtom(display, "_NET_WM_WINDOW_TYPE", False);
    const Atom     typeNormal = XInternAtom(display, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    XChangeProperty(display, xid, atomType, XA_ATOM, 32, PropModeReplace,
                    reinterpret_cast<const unsigned char *>(&typeNormal), 1);

    XEvent event {};
    event.xclient.type         = ClientMessage;
    event.xclient.window       = xid;
    event.xclient.message_type = XInternAtom(display, "_NET_WM_STATE", False);
    event.xclient.format       = 32;
    event.xclient.data.l[0]    = 1; // _NET_WM_STATE_ADD
    event.xclient.data.l[1]    = XInternAtom(display, "_NET_WM_STATE_SKIP_TASKBAR", False);
    event.xclient.data.l[2]    = XInternAtom(display, "_NET_WM_STATE_SKIP_PAGER", False);
    XSendEvent(display, DefaultRootWindow(display), False, SubstructureRedirectMask | SubstructureNotifyMask, &event);
    event.xclient.data.l[1] = XInternAtom(display, "_NET_WM_STATE_BELOW", False);
    event.xclient.data.l[2] = None;
    XSendEvent(display, DefaultRootWindow(display), False, SubstructureRedirectMask | SubstructureNotifyMask, &event);
    XFlush(display);
    XCloseDisplay(display);
}
#endif

//******************************************
// BaseIntegration
//******************************************
BaseIntegration::BaseIntegration(QObject *parent) :
    QObject(parent), tray(0), isWayland(qgetenv("XDG_SESSION_TYPE") == "wayland")
{
}

BaseIntegration::~BaseIntegration()
{
    // Destruction also invokes each window's destroyed handler.
    const auto windows = std::exchange(stickyWindows, {});
    for (auto window : windows)
        delete window;
}

void BaseIntegration::setHost(PluginHostInterface *host) { this->host = host; }

void BaseIntegration::activateWindow(QWindow *window)
{
    if (!window)
        return;
    window->showNormal();
    window->raise();
    window->requestActivate();
}

TrayImpl *BaseIntegration::initTray(Main *anykeep)
{
    tray = new BaseIntegrationTray(anykeep, host, this);
    return tray;
}

bool BaseIntegration::registerGlobalShortcut(const QString &id, const QKeySequence &key, QAction *action)
{
    if (!isWayland && !_shortcuts.contains(id)) {
        auto gs = new QxtGlobalShortcut(key, this);
        _shortcuts.insert(id, gs);
        connect(gs, SIGNAL(activated()), action, SLOT(trigger()));
        return true;
    }
    return false;
}

bool BaseIntegration::updateGlobalShortcut(const QString &id, const QKeySequence &key)
{
    auto sc = _shortcuts.value(id);
    if (sc) {
        return sc->setShortcut(key);
    }
    return false;
}

void BaseIntegration::setGlobalShortcutEnabled(const QString &id, bool enabled)
{
    auto sc = _shortcuts.value(id);
    if (sc) {
        sc->setEnabled(enabled);
    }
}

void BaseIntegration::initializeStickyNotes(StickyNotesServiceInterface *service) { stickyNotes = service; }

bool BaseIntegration::isStickyNotesAvailable() const { return stickyNotes != nullptr; }

bool BaseIntegration::presentStickyNote(const QUuid &stickyId, const QRect &preferredGeometry)
{
    if (stickyId.isNull() || !stickyNotes)
        return false;
    if (auto window = stickyWindows.value(stickyId)) {
        window->refresh();
        window->show();
        return true;
    }

    QSettings settings;
    settings.beginGroup(stickyGeometryGroup);
    QRect geometry = settings.value(stickyId.toString(QUuid::WithoutBraces)).toRect();
    settings.endGroup();
    if (!geometry.isValid())
        geometry = preferredGeometry;
    if (!geometry.isValid()) {
        geometry = QRect(QPoint(), QSize(300, 220));
        if (const auto *screen = QGuiApplication::primaryScreen())
            geometry.moveCenter(screen->availableGeometry().center());
    }

    const bool restoring = !preferredGeometry.isValid();
    auto      *window    = new StickyNoteWindow(stickyId, stickyNotes, restoring);
    if (window->status() != QQuickView::Ready) {
        delete window;
        return false;
    }
    window->setGeometry(geometry);
    connect(window, &StickyNoteWindow::geometryCommitted, this, [stickyId](const QRect &rect) {
        QSettings settings;
        settings.beginGroup(stickyGeometryGroup);
        settings.setValue(stickyId.toString(QUuid::WithoutBraces), rect);
    });
    connect(window, &QObject::destroyed, this, [this, stickyId] {
        // A replacement may have been inserted before the deferred deletion
        // of the previous presentation completed.
        if (stickyWindows.value(stickyId).isNull())
            stickyWindows.remove(stickyId);
    });
    stickyWindows.insert(stickyId, window);
#ifdef ANYKEEP_ENABLE_X11
    prepareX11StickyWindowHints(window);
#endif
    window->show();
#ifdef ANYKEEP_ENABLE_X11
    QPointer<StickyNoteWindow> guardedWindow(window);
    const auto                 applyHints = [guardedWindow] {
        if (guardedWindow)
            applyX11StickyWindowHints(guardedWindow);
    };
    QTimer::singleShot(0, window, applyHints);
    QTimer::singleShot(100, window, applyHints);
#endif
    return true;
}

bool BaseIntegration::dismissStickyNote(const QUuid &stickyId)
{
    auto window = stickyWindows.take(stickyId);
    if (window) {
        window->hide();
        window->deleteLater();
    }
    QSettings settings;
    settings.beginGroup(stickyGeometryGroup);
    settings.remove(stickyId.toString(QUuid::WithoutBraces));
    return true;
}

QUuid BaseIntegration::stickyNoteIdForPresentation(const QString &presentationId) const
{
    return QUuid(presentationId);
}

void BaseIntegration::notifyError(const QString &message)
{
    if (tray)
        static_cast<BaseIntegrationTray *>(tray)->showNotification(tr("Error"), message, {}, {}, true);
}

void BaseIntegration::notify(const QString &title, const QString &message, const QString &actionText,
                             std::function<void()> action)
{
    if (!tray)
        return;
    QString displayedMessage = message;
    if (!actionText.isEmpty())
        displayedMessage += QStringLiteral("\n") + tr("Click the notification to %1.").arg(actionText.toLower());
    static_cast<BaseIntegrationTray *>(tray)->showNotification(title, displayedMessage, actionText, std::move(action),
                                                               false);
}

} // namespace AnyKeep
