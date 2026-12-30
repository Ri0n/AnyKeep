#include "trayiconutils.h"

#include "iconutils.h"
#include "notemanager.h"
#include "notestorage.h"

#include <QColor>
#include <QIcon>
#include <QStringList>


namespace AnyKeep {

namespace {
    constexpr auto TrayIconName         = "anykeep";
    constexpr auto SymbolicTrayIconName = "anykeep-symbolic";
    constexpr auto ColorTrayIconPath    = ":/icons/trayicon";
    constexpr auto SymbolicTrayIconPath = ":/icons/trayicon-symbolic";

#ifdef Q_OS_WIN
    QIcon windowsTrayIcon()
    {
        const QColor color = IconUtils::isDarkColorScheme() ? Qt::white : Qt::black;
        auto         icon  = IconUtils::tintedSymbolicIcon(QLatin1String(SymbolicTrayIconPath), color);

        return icon.isNull() ? QIcon(ColorTrayIconPath) : icon;
    }
#endif
} // namespace

QString TrayIconUtils::themedTrayIconName() { return QLatin1String(SymbolicTrayIconName); }

QIcon TrayIconUtils::themedTrayIcon()
{
#ifdef Q_OS_WIN
    return windowsTrayIcon();
#else
    return QIcon::fromTheme(SymbolicTrayIconName, QIcon::fromTheme(TrayIconName, QIcon(ColorTrayIconPath)));
#endif
}

QString TrayIconUtils::connectionSummary()
{
    QStringList lines;
    for (const auto &storage : NoteManager::instance()->prioritizedStorages(true)) {
        if (!storage)
            continue;
        const auto state = storage->connectivityState();
        if (state == NoteStorage::ConnectivityState::NotApplicable)
            continue;
        QString label;
        switch (state) {
        case NoteStorage::ConnectivityState::Online:
            label = QObject::tr("Online");
            break;
        case NoteStorage::ConnectivityState::Offline:
            label = QObject::tr("Offline");
            break;
        case NoteStorage::ConnectivityState::Connecting:
            label = QObject::tr("Reconnecting");
            break;
        case NoteStorage::ConnectivityState::Error:
            label = QObject::tr("Needs attention");
            break;
        case NoteStorage::ConnectivityState::NotApplicable:
            break;
        }
        lines.append(QObject::tr("%1: %2").arg(storage->name(), label));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace AnyKeep
