#include "trayiconsetup.h"

#include "desktoptrayicon.h"
#include "notemanager.h"
#include "notestorage.h"
#include "trayiconutils.h"

#include <QAction>
#include <QColor>
#include <QGuiApplication>
#include <QPainter>
#include <QPixmap>

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QStyleHints>
#endif

namespace AnyKeep {

void setupNativeTrayIcon(DesktopTrayIcon *trayIcon, QAction *statusAction)
{
    if (!trayIcon)
        return;

    // Keep the tray in sync with the same storage events used by the models.
    // A local offline cache must not be interpreted as an active XMPP session.
    const auto refresh = [trayIcon, statusAction] {
        const QString summary = TrayIconUtils::connectionSummary();
        trayIcon->setToolTip(summary.isEmpty() ? QObject::tr("AnyKeep") : QObject::tr("AnyKeep\n%1").arg(summary));
        if (statusAction) {
            statusAction->setVisible(!summary.isEmpty());
            statusAction->setText(QString(summary).replace(QLatin1Char('\n'), QStringLiteral("; ")));
        }

        int    priority = 0;
        QColor dot;
        for (const auto &storage : NoteManager::instance()->prioritizedStorages(true)) {
            if (!storage)
                continue;
            int    p = 0;
            QColor color;
            switch (storage->connectivityState()) {
            case NoteStorage::ConnectivityState::Online:
                p     = 1;
                color = QColor("#2c995a");
                break;
            case NoteStorage::ConnectivityState::Connecting:
                p     = 3;
                color = QColor("#b98a32");
                break;
            case NoteStorage::ConnectivityState::Offline:
                p     = 2;
                color = QColor("#858b95");
                break;
            case NoteStorage::ConnectivityState::Error:
                p     = 4;
                color = QColor("#c44a4a");
                break;
            case NoteStorage::ConnectivityState::NotApplicable:
                break;
            }
            if (p > priority) {
                priority = p;
                dot      = color;
            }
        }
        const auto baseIcon = TrayIconUtils::themedTrayIcon();
        if (priority == 0) {
            trayIcon->setIcon(baseIcon);
            return;
        }
        QIcon composed;
        for (const int size : { 16, 22, 32, 48, 64 }) {
            // A raster icon may return a smaller pixmap than requested (and
            // its device pixel ratio may differ). Paint into a fixed logical
            // canvas so the badge always stays inside the resulting icon.
            QPixmap canvas(size, size);
            canvas.fill(Qt::transparent);
            QPainter painter(&canvas);
            baseIcon.paint(&painter, canvas.rect());
            painter.setRenderHint(QPainter::Antialiasing);
            const qreal  diameter = qMax(6.0, size * 0.36);
            const QRectF badge(size - diameter, size - diameter, diameter, diameter);
            painter.setPen(QPen(QColor("#ffffff"), qMax(1.0, size * 0.055)));
            painter.setBrush(dot);
            painter.drawEllipse(badge.adjusted(1, 1, -1, -1));
            painter.end();
            composed.addPixmap(canvas);
        }
        trayIcon->setIcon(composed.isNull() ? baseIcon : composed);
    };

    const auto manager = NoteManager::instance();
    QObject::connect(manager, &NoteManager::storageAdded, trayIcon, [refresh](const NoteStorage::Ptr &) { refresh(); });
    QObject::connect(manager, &NoteManager::storageRemoved, trayIcon,
                     [refresh](const NoteStorage::Ptr &) { refresh(); });
    QObject::connect(manager, &NoteManager::storageChanged, trayIcon,
                     [refresh](const NoteStorage::Ptr &) { refresh(); });
    QObject::connect(manager, &NoteManager::storageReady, trayIcon, [refresh](const NoteStorage::Ptr &) { refresh(); });
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, trayIcon, refresh);
#endif
    refresh();
}

} // namespace AnyKeep
