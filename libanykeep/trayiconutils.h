#ifndef TRAYICONUTILS_H
#define TRAYICONUTILS_H

#include <QString>

#include "anykeep_export.h"

class QIcon;

namespace AnyKeep {

class ANYKEEP_EXPORT TrayIconUtils {
public:
    static QString themedTrayIconName();
    static QIcon   themedTrayIcon();
    // Empty when there are no remote/network storages.
    static QString connectionSummary();
};

} // namespace AnyKeep

#endif // TRAYICONUTILS_H
