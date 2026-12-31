#include "nextcloudplugin.h"

#include <memory>

#include "localmediastore.h"
#include "mediagarbagecollector.h"
#include "mediasource.h"
#include "nextcloudstorage.h"
#include "notemanager.h"
#include "pluginhostinterface.h"

namespace AnyKeep {

NextcloudPlugin::NextcloudPlugin(QObject *parent) : QObject(parent) {}

NextcloudPlugin::~NextcloudPlugin() { shutdown(); }

void NextcloudPlugin::registerMediaRoots()
{
    MediaGarbageCollector::instance()->registerProvider(
        QStringLiteral("nextcloud"),
        [](QObject *, const QString &, std::function<void(MediaGarbageCollector::Provider)> ready) {
            MediaGarbageCollector::Provider provider;
            provider.markRemote  = NextcloudStorage::markPartialMedia;
            ready(std::move(provider));
        }, NextcloudStorage::cachedMediaSource);
}

void NextcloudPlugin::setHost(PluginHostInterface *host) { host_ = host; }

bool NextcloudPlugin::initialize()
{
    shutdown();
    auto *manager = NoteManager::instance();
    if (!manager->registerStorageType(NextcloudStorage::storageId, [](const StorageInstance &item) {
        return std::make_unique<NextcloudStorage>(nullptr, nullptr, nullptr, item);
    }))
        return false;
    storage_ = manager->storage(NextcloudStorage::storageId);
    return true;
}

void NextcloudPlugin::shutdown()
{
    if (!storage_)
        return;
    if (auto *manager = NoteManager::instance())
        manager->unregisterStorageType(NextcloudStorage::storageId);
    storage_.clear();
}

} // namespace AnyKeep

#ifndef ANYKEEP_BUNDLED_PLUGIN_BUILD
extern "C" Q_DECL_EXPORT void anykeepRegisterMediaRoots() { AnyKeep::NextcloudPlugin::registerMediaRoots(); }
#endif
