/*
AnyKeep - Simple note-taking application
Copyright (C) 2010-2020 Sergey Ilinykh

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.

Contacts:
E-Mail: rion4ik@gmail.com XMPP: rion@jabber.ru
*/

#include <QAction>
#include <QtAlgorithms>
#include <QMetaType>
#include <QSettings>
#include <QTimer>

#include "anykeep.h"
#include "desktoptrayicon.h"
#include "macosxtray.h"
#include "notemanager.h"
#include "pluginhostinterface.h"
#include "trayiconsetup.h"
#include "utils.h"

typedef QPair<QString, QString> NoteIdent;
Q_DECLARE_METATYPE(NoteIdent)

namespace AnyKeep {

MacOSXTray::MacOSXTray(Main *anykeep, PluginHostInterface *host, QObject *parent) :
    TrayImpl(parent), anykeep(anykeep), host(host)
{
    menuUpdateTimer = new QTimer(this);
    menuUpdateTimer->setInterval(1000);
    menuUpdateTimer->setSingleShot(true);
    connect(menuUpdateTimer, SIGNAL(timeout()), SLOT(rebuildMenu()));

    sti = new DesktopTrayIcon(this);
    connect(sti, &DesktopTrayIcon::menuClosed, this, [this] {
        if (pendingMenuRebuild)
            rebuildMenu();
    }, Qt::QueuedConnection);

    actQuit          = new QAction(QIcon(":/icons/exit"), tr("&Quit"), this);
    actNew           = new QAction(QIcon(":/icons/new"), tr("&New"), this);
    actAbout         = new QAction(QIcon(":/icons/trayicon"), tr("&About"), this);
    actOptions       = new QAction(QIcon(":/icons/options"), tr("&Options"), this);
    actManager       = new QAction(QIcon(":/icons/manager"), tr("&Note Manager"), this);
    actNetworkStatus = new QAction(this);
    actNetworkStatus->setEnabled(false);
    setupNativeTrayIcon(sti, actNetworkStatus);

    connect(actQuit, SIGNAL(triggered()), SIGNAL(exitTriggered()));
    connect(actNew, SIGNAL(triggered()), SIGNAL(newNoteTriggered()));
    connect(actManager, SIGNAL(triggered()), SIGNAL(noteManagerTriggered()));
    connect(actOptions, SIGNAL(triggered()), SIGNAL(optionsTriggered()));
    connect(actAbout, SIGNAL(triggered()), SIGNAL(aboutTriggered()));

    connect(host->noteManager(), SIGNAL(storageAdded(NoteStorage::Ptr)), menuUpdateTimer, SLOT(start()));
    connect(host->noteManager(), SIGNAL(storageRemoved(NoteStorage::Ptr)), menuUpdateTimer, SLOT(start()));
    connect(host->noteManager(), SIGNAL(storageChanged(NoteStorage::Ptr)), menuUpdateTimer, SLOT(start()));
    rebuildMenu();
}

MacOSXTray::~MacOSXTray()
{
    delete sti;
}

bool MacOSXTray::isAvailable() const { return sti->isAvailable(); }

void MacOSXTray::rebuildMenu()
{
    if (sti->isMenuTracking()) {
        pendingMenuRebuild = true;
        return;
    }
    pendingMenuRebuild = false;
    // Native menus scroll and retain every note. Build new actions before
    // swapping the platform menu so no native item references a deleted action.
    QList<QAction *> replacement;
    QList<QAction *> menu {actNew, nullptr};
    const auto notes = host->noteManager()->noteList();
    for (const auto &note : notes) {
        auto *action = new QAction(note.storage() ? note.storage()->noteIcon() : QIcon(),
                                  host->utilsCuttedDots(note.displayTitle(), 48).replace('&', "&&"), this);
        action->setData(QVariant::fromValue(NoteIdent(note.storageId(), note.id())));
        connect(action, &QAction::triggered, this, &MacOSXTray::noteSelected);
        replacement.append(action);
        menu.append(action);
    }
    menu += QList<QAction *>{nullptr, actNetworkStatus, actOptions, actManager, actAbout, nullptr, actQuit};
    if (sti->setMenuActions(menu)) {
        qDeleteAll(noteActions);
        noteActions = replacement;
        sti->show();
    } else {
        qDeleteAll(replacement);
        sti->show();
        connect(sti, &DesktopTrayIcon::activated, actManager, &QAction::trigger, Qt::UniqueConnection);
    }
}

void MacOSXTray::noteSelected()
{
    NoteIdent ni = ((QAction *)sender())->data().value<NoteIdent>();
    emit      showNoteTriggered(ni.first, ni.second);
}

} // namespace AnyKeep
