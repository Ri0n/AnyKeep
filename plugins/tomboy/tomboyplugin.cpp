/*
AnyKeep - Simple note-taking application
Copyright (C) 2015 Sergei Ilinykh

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

#include <QtPlugin>
#include <memory>

#include "notemanager.h"
#include "pluginhostinterface.h"
#include "tomboyplugin.h"
#include "tomboystorage.h"

namespace AnyKeep {

//------------------------------------------------------------
// TomboyPlugin
//------------------------------------------------------------
TomboyPlugin::TomboyPlugin(QObject *parent) : QObject(parent), host(nullptr) {}

TomboyPlugin::~TomboyPlugin() { shutdown(); }

void TomboyPlugin::setHost(PluginHostInterface *host) { this->host = host; }

bool TomboyPlugin::initialize()
{
    shutdown();
    if (!host || !host->noteManager())
        return false;
    auto *manager = host->noteManager();
    if (!manager->registerStorageType(TomboyStorage::storageId, [](const StorageInstance &item) {
        return item.id.isEmpty() ? std::make_unique<TomboyStorage>(nullptr) : std::make_unique<TomboyStorage>(item);
    }))
        return false;
    registered_ = true;
    return true;
}

void TomboyPlugin::shutdown()
{
    if (!registered_)
        return;
    if (auto *manager = host ? host->noteManager() : nullptr)
        manager->unregisterStorageType(TomboyStorage::storageId);
    registered_ = false;
}

} // namespace AnyKeep
