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
    LocalMediaStore::registerCachedMediaFactory(QCoreApplication::instance(), [](const MediaReference &reference) {
        return NextcloudStorage::cachedMediaSource(reference);
    });
    MediaGarbageCollector::instance()->registerProvider(
        QStringLiteral("nextcloud"),
        [](QObject *, const QString &, std::function<void(MediaGarbageCollector::Provider)> ready) {
            MediaGarbageCollector::Provider provider;
            provider.markRemote  = NextcloudStorage::markPartialMedia;
            provider.cachedMedia = NextcloudStorage::cachedMediaSource;
            ready(std::move(provider));
        });
}

void NextcloudPlugin::setHost(PluginHostInterface *host) { host_ = host; }

bool NextcloudPlugin::initialize()
{
    shutdown();
    auto ownedStorage = std::make_unique<NextcloudStorage>(nullptr);
    storage_          = ownedStorage.get();
    NoteManager::instance()->registerStorage(std::move(ownedStorage));
    // Keep the backend registered while it is not configured so its QML
    // settings remain reachable on both desktop and Android.
    return true;
}

void NextcloudPlugin::shutdown()
{
    if (!storage_)
        return;
    NoteManager::instance()->unregisterStorage(storage_.data());
    storage_.clear();
}

} // namespace AnyKeep

#ifndef ANYKEEP_BUNDLED_PLUGIN_BUILD
extern "C" Q_DECL_EXPORT void anykeepRegisterMediaRoots() { AnyKeep::NextcloudPlugin::registerMediaRoots(); }
#endif
