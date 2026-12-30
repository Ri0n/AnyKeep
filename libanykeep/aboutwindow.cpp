/*
AnyKeep - Simple note-taking application
Copyright (C) 2010 Sergei Ilinykh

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

#include "aboutwindow.h"
#include "anykeep_config.h"

#include <QCoreApplication>
#include <QIcon>
#include <QQuickItem>
#include <QVariant>

AboutWindow::AboutWindow()
{
    setFlags(Qt::Dialog);
    setTitle(QCoreApplication::translate("AboutDlg", "About AnyKeep"));
    setIcon(QIcon(QStringLiteral(":/svg/anykeep")));
    setResizeMode(QQuickView::SizeRootObjectToView);
    setMinimumSize(QSize(380, 300));
    resize(520, 390);
    setInitialProperties({ { QStringLiteral("appVersion"), QString::fromUtf8(ANYKEEP_DISPLAY_VERSION_STR) } });
    setSource(QUrl(QStringLiteral("qrc:/qml/AboutWindow.qml")));
    if (auto *root = rootObject()) {
        connect(root, SIGNAL(instructionsRequested()), this, SIGNAL(instructionsRequested()));
        connect(root, SIGNAL(closeRequested()), this, SLOT(close()));
    }

    // This is a transient utility window, not a permanent application shell.
    connect(this, &QWindow::visibleChanged, this, [this](bool visible) {
        if (!visible)
            deleteLater();
    });
}
