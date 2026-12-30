#ifndef ANYKEEP_DESKTOPDIALOGS_H
#define ANYKEEP_DESKTOPDIALOGS_H

#include "anykeep_export.h"

#include <QStringList>
#include <QUrl>

class QWindow;

namespace AnyKeep::DesktopDialogs {

// The same synchronous contract as the old desktop dialogs. Closing a dialog
// without accepting it always returns -1 or an empty URL.
ANYKEEP_EXPORT int choose(const QString &title, const QString &message, const QStringList &choices,
                          int defaultChoice = -1, QWindow *parent = nullptr);
ANYKEEP_EXPORT bool question(QWindow *parent, const QString &title, const QString &message);
ANYKEEP_EXPORT void warning(QWindow *parent, const QString &title, const QString &message);
ANYKEEP_EXPORT QString getOpenFileName(QWindow *parent, const QString &title, const QString &path = {},
                                       const QString &filters = {});
ANYKEEP_EXPORT QString getSaveFileName(QWindow *parent, const QString &title, const QString &path = {},
                                       const QString &filters = {}, QString *selectedFilter = nullptr);
ANYKEEP_EXPORT QUrl chooseDirectory(QWindow *parent, const QString &title, const QUrl &directory = {});

}

#endif
