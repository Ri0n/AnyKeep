#pragma once

#include <QtGlobal>

class QAction;

namespace AnyKeep {

class DesktopTrayIcon;

// Both native-tray integrations use the same provider-neutral status badge
// and tooltip binding. The platform adapter is an implementation detail.
Q_DECL_HIDDEN void setupNativeTrayIcon(DesktopTrayIcon *trayIcon, QAction *statusAction = nullptr);

} // namespace AnyKeep
