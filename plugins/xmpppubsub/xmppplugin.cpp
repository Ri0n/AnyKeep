#include "xmppplugin.h"

#include <memory>

#include <QResource>

#include "notemanager.h"
#include "pluginhostinterface.h"
#include "xmppstorage.h"

#ifdef ANYKEEP_XMPP_BACKEND_IRIS
#include "iris/irisjinglepublicationprovider.h"
#endif

#ifdef ANYKEEP_BUNDLED_PLUGIN_BUILD
static int initializeXmppPluginResources()
{
    Q_INIT_RESOURCE(xmppsettings);
    return 0;
}
#endif

namespace AnyKeep {

XmppPlugin::XmppPlugin(QObject *parent) : QObject(parent)
{
#ifdef ANYKEEP_BUNDLED_PLUGIN_BUILD
    static const int resourcesInitialized = initializeXmppPluginResources();
    Q_UNUSED(resourcesInitialized);
#endif
}

void XmppPlugin::registerMediaRoots()
{
#ifdef ANYKEEP_XMPP_BACKEND_IRIS
    IrisJinglePublicationProvider::registerMediaRoots();
#endif
}

XmppPlugin::~XmppPlugin() { shutdown(); }

void XmppPlugin::setHost(PluginHostInterface *host) { host_ = host; }

bool XmppPlugin::initialize()
{
    shutdown();
    auto *manager = host_ && host_->noteManager() ? host_->noteManager() : NoteManager::instance();
    if (!manager)
        return false;

    if (!manager->registerStorageType(XmppStorage::storageId, [](const StorageInstance &item) {
#ifdef ANYKEEP_XMPP_BACKEND_IRIS
        if (!item.id.isEmpty())
            IrisJinglePublicationProvider::registerMediaRoot(item);
#endif
        return std::make_unique<XmppStorage>(nullptr, nullptr, nullptr, item);
    }))
        return false;
    storage_ = manager->storage(XmppStorage::storageId);
    return true;
}

void XmppPlugin::shutdown()
{
    if (!storage_)
        return;
    if (auto *manager = host_ && host_->noteManager() ? host_->noteManager() : NoteManager::instance())
        manager->unregisterStorageType(XmppStorage::storageId);
    storage_.clear();
}

} // namespace AnyKeep

#ifndef ANYKEEP_BUNDLED_PLUGIN_BUILD
extern "C" Q_DECL_EXPORT void anykeepRegisterMediaRoots() { AnyKeep::XmppPlugin::registerMediaRoots(); }
#endif
