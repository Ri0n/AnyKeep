#pragma once

#include "desktoptrayicon.h"

namespace AnyKeep {

class Q_DECL_HIDDEN TrayBackend {
public:
    explicit TrayBackend(DesktopTrayIcon *owner) : owner_(owner) {}
    virtual ~TrayBackend() = default;
    virtual void show() = 0;
    virtual bool isAvailable() const = 0;
    virtual void setIcon(const QIcon &icon) = 0;
    virtual void setToolTip(const QString &text) = 0;
    virtual QRect geometry() const { return {}; }
    virtual bool isMenuTracking() const { return false; }
    virtual bool setMenuActions(const QList<QAction *> &) { return false; }
    virtual void showMessage(const QString &, const QString &, bool, int) = 0;

protected:
    DesktopTrayIcon *const owner_;
};

Q_DECL_HIDDEN std::unique_ptr<TrayBackend> createTrayBackend(DesktopTrayIcon *owner);

} // namespace AnyKeep
