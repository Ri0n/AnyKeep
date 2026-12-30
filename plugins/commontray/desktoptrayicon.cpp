#include "desktoptrayicon.h"
#include "traybackend.h"

namespace AnyKeep {

DesktopTrayIcon::DesktopTrayIcon(QObject *parent) : QObject(parent), backend_(createTrayBackend(this)) {}
DesktopTrayIcon::~DesktopTrayIcon() = default;

void DesktopTrayIcon::show() { backend_->show(); }
bool DesktopTrayIcon::isAvailable() const { return backend_->isAvailable(); }
void DesktopTrayIcon::setIcon(const QIcon &icon) { backend_->setIcon(icon); }
void DesktopTrayIcon::setToolTip(const QString &text) { backend_->setToolTip(text); }
QRect DesktopTrayIcon::geometry() const { return backend_->geometry(); }
bool DesktopTrayIcon::isMenuTracking() const { return backend_->isMenuTracking(); }
bool DesktopTrayIcon::setMenuActions(const QList<QAction *> &actions) { return backend_->setMenuActions(actions); }
void DesktopTrayIcon::showMessage(const QString &title, const QString &message, bool error, int timeout)
{
    backend_->showMessage(title, message, error, timeout);
}

} // namespace AnyKeep
