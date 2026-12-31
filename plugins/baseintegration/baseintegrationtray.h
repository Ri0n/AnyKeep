#ifndef BASEINTEGRATIONTRAY_H
#define BASEINTEGRATIONTRAY_H

#include <QPointer>
#include <QSet>

#include "desktoptrayicon.h"
#include <functional>

#include "anykeep.h"
#include "trayimpl.h"

class QAction;
class QQuickView;

namespace AnyKeep {

class PluginHostInterface;

class Q_DECL_HIDDEN BaseIntegrationTray : public TrayImpl {
    Q_OBJECT

    friend class BaseIntegration;

    Main                 *anykeep;
    PluginHostInterface  *host;
    DesktopTrayIcon      *tray;
    bool                  nativeMenu = false;
    QAction              *actQuit, *actNew, *actAbout, *actOptions, *actManager, *actNetworkStatus;
    QPointer<QQuickView>     currentPopup;
    QSet<QQuickView *>       popupWindows;
    std::function<void()> notificationAction;

public:
    explicit BaseIntegrationTray(Main *anykeep, PluginHostInterface *host, QObject *parent = 0);
    ~BaseIntegrationTray();
    bool isAvailable() const override { return tray->isAvailable(); }
    void showNotification(const QString &title, const QString &message, const QString &actionText,
                          std::function<void()> action, bool error);

signals:

public slots:

private slots:
    void showNoteList(DesktopTrayIcon::ActivationReason reason);
};

} // namespace AnyKeep

#endif // BASEINTEGRATIONTRAY_H
