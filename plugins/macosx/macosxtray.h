#ifndef MACOSXTRAY_H
#define MACOSXTRAY_H

#include "trayimpl.h"
#include <QList>

class QAction;
class QTimer;

namespace AnyKeep {

class Main;
class DesktopTrayIcon;
class PluginHostInterface;

class MacOSXTray : public TrayImpl {
    Q_OBJECT
public:
    explicit MacOSXTray(Main *anykeep, PluginHostInterface *host, QObject *parent);
    ~MacOSXTray();
    bool isAvailable() const override;

signals:

public slots:

private slots:
    void rebuildMenu();
    void noteSelected();

private:
    friend class MacOSXPlugin;
    Main                *anykeep;
    PluginHostInterface *host;
    DesktopTrayIcon     *sti;
    QAction             *actQuit, *actNew, *actAbout, *actOptions, *actManager, *actNetworkStatus;
    QTimer              *menuUpdateTimer;
    QList<QAction *>     noteActions;
    bool                 pendingMenuRebuild = false;
};

}

#endif // MACOSXTRAY_H
