#include "xmppstorage.h"

#include "private.h"
#ifdef Q_OS_ANDROID
#include "omemostateresetpolicy.h"
#endif

#include "draftmanager.h"
#include "fileremotecachestore.h"
#include "foldercatalogmanager.h"
#include "iconutils.h"
#include "localdatakeystore.h"
#include "localmediastore.h"
#include "notedata.h"
#include "remotecachestore.h"
#include "securekeystore.h"
#include "utils.h"
#include "xmppbackend.h"
#include "xmppbackendfactory.h"
#include "xmppdialogpresenter.h"
#include "xmppkeyresolutioncontroller.h"
#include "xmppsettingscontroller.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QGuiApplication>
#include <QMetaObject>
#include <QNetworkInformation>
#include <QPointer>
#include <QSettings>
#include <QTimer>
#include <QUuid>

#include <algorithm>
#include <memory>
#include <utility>

namespace AnyKeep {

namespace {
    QString freshStorageKeySetting(const QString &jid)
    {
        // Persist the explicitly selected fresh-key policy per account,
        // bound to its actual installed key. Importing another key does not
        // inherit the permission to ignore foreign-key index records.
        const auto digest = QCryptographicHash::hash(jid.toUtf8(), QCryptographicHash::Sha256).toHex();
        return QStringLiteral("storage.xmpppubsub.freshKeyId.") + QString::fromLatin1(digest);
    }

    QIcon xmppStorageIcon()
    {
        // Storage identity must not depend on the host icon theme: several
        // themes provide no Jabber icon, while others provide a glyph with
        // incompatible metrics. The plugin ships its canonical XMPP artwork.
        return QIcon(QStringLiteral(":/icons/xmpp-logo"));
    }

} // namespace

using namespace XmppStoragePrivate;

XmppStorage::XmppStorage(QObject *parent, XmppBackend *backend, FolderCatalogManager *folderCatalogManager, StorageInstance instance) :
    NoteStorage(parent), instance_(std::move(instance)), icon_(xmppStorageIcon()),
    folderCatalogManager_(folderCatalogManager ? folderCatalogManager : FolderCatalogManager::instance())
{
    connect(this, &NoteStorage::backgroundSuspensionRequested, this, &XmppStorage::applyBackgroundSuspension);
    dialogPresenter_ = new XmppDialogPresenter(this);
    backend_         = backend ? backend : createXmppBackend();
    backend_->setParent(this);
    connect(backend_, &XmppBackend::remoteNotePublished, this, &XmppStorage::onRemoteNotePublished);
    connect(backend_, &XmppBackend::remoteNoteRetracted, this, &XmppStorage::onRemoteNoteRetracted);
    connect(backend_, &XmppBackend::remoteNodeInvalidated, this, &XmppStorage::onRemoteNodeInvalidated);
    connect(backend_, &XmppBackend::connectionChanged, this, &XmppStorage::onConnectionChanged);
    connect(backend_, &XmppBackend::transportRecoveryRequested, this, [this] {
        if (transportStopped() || (errorState_ && !isStorageKeyMismatch(errorStateMessage_)) || retryInProgress_)
            return;
        // A confirmed dead socket after wakeup should not sit in backoff.
        if (retryTimer_)
            retryTimer_->stop();
        retryDelaySeconds_ = MinimumRetryDelaySeconds;
        QTimer::singleShot(0, this, &XmppStorage::retryInitialization);
    });
    connect(backend_, &XmppBackend::backendError, this, [this](const QString &error) {
        if (transportStopped())
            return;
        if (isStorageKeyMismatch(error))
            enterErrorState(error, true);
        else
            reportError(error);
    });
    connect(backend_, &XmppBackend::keySyncTrustRequested, this,
            [this](const QString &requestId, const QByteArray &keyId) {
                if (transportStopped())
                    return;
                dialogPresenter_->presentTrustRequest(
                    requestId, keyId,
                    [this, requestId]() {
                        QMetaObject::invokeMethod(backend_,
                                                  [this, requestId]() { backend_->approveKeySyncRequest(requestId); });
                    },
                    [this, requestId]() {
                        QMetaObject::invokeMethod(backend_,
                                                  [this, requestId]() { backend_->rejectKeySyncRequest(requestId); });
                    });
            });

    retryTimer_ = new QTimer(this);
    retryTimer_->setSingleShot(true);
    connect(retryTimer_, &QTimer::timeout, this, &XmppStorage::retryInitialization);

#ifdef Q_OS_ANDROID
    if (auto *application = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(application, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (state != Qt::ApplicationActive) {
                if (backgroundSinceMs_ == 0)
                    backgroundSinceMs_ = now;
                return;
            }
            const qint64 since = std::exchange(backgroundSinceMs_, 0);
            // Ignore brief focus transitions (permission overlays,
            // notifications); a real app wakeup gets a live probe.
            if (since > 0 && now - since >= 1500)
                QTimer::singleShot(0, this, &XmppStorage::onApplicationResumed);
        });
    }
#endif

    if (folderCatalogManager_) {
        connect(folderCatalogManager_, &FolderCatalogManager::availabilityChanged, this, [this](bool available) {
            if (!available)
                return;
            reconcileCachedFolders();
            scheduleFolderPathSynchronization();
            emit invalidated();
        });
        connect(folderCatalogManager_, &FolderCatalogManager::catalogChanged, this,
                &XmppStorage::scheduleFolderPathSynchronization);
    }

#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
    QNetworkInformation::loadDefaultBackend();
    if (auto *network = QNetworkInformation::instance()) {
        connect(network, &QNetworkInformation::reachabilityChanged, this,
                [this](QNetworkInformation::Reachability reachability) {
                    if (transportStopped() || reachability == QNetworkInformation::Reachability::Disconnected
                        || reachability == QNetworkInformation::Reachability::Unknown
                        || (errorState_ && !isStorageKeyMismatch(errorStateMessage_))) {
                        return;
                    }
                    if (retryTimer_->isActive())
                        retryTimer_->stop();
                    retryDelaySeconds_ = MinimumRetryDelaySeconds;
                    QTimer::singleShot(0, this, &XmppStorage::retryInitialization);
                });
    }
#endif

    // Make the last confirmed snapshot available before the network probe.
    config_ = readConfig();
    openPersistentCache(config_);
}

bool XmppStorage::installReceivedStorageKey(const QString &jid, const QByteArray &key, bool freshStart)
{
    const auto            epoch = configEpoch_;
    QPointer<XmppStorage> guard(this);
    const auto            error = SecureKeyStore::write(storageKeyName(accountScope(instance_, jid)), key);
    // The keychain bridge may dispatch Qt events while completing the write.
    if (!guard || transportStopped() || epoch != configEpoch_)
        return false;
    if (error) {
        emit encryptionKeyChanged({}, error.message);
        reportError(error.message);
        return false;
    }
    const auto keyId = SecureEnvelope::keyId(key, KeyDerivationProfile::PrivateNotes);
    QSettings settings;
    instance_.selectSettings(settings);
    if (freshStart)
        settings.setValue(freshStorageKeySetting(jid), QString::fromLatin1(keyId.toHex()));
    else
        settings.remove(freshStorageKeySetting(jid));

    // The storage key is part of the backend configuration. Invalidate every
    // operation started with the previous (keyless) snapshot before reconnecting.
    cancelRefreshAttempt();
    ++configEpoch_;
    cancelInitJobs();
    config_ = readConfig();
    clearErrorState();
    qInfo().noquote() << (freshStart ? "XMPP fresh storage key installed: key="
                                     : "XMPP recovered storage key installed: key=")
                      << QString::fromLatin1(keyId.left(8).toHex());
    emit encryptionKeyChanged(keyId,
                              freshStart ? tr("New XMPP storage key created on this device")
                                         : tr("Storage key received from a trusted device"));

    backend_->start();

    // Reinitialize with the recovered key, then let the normal storage model
    // invalidation path perform exactly one shared index refresh. Previously an
    // explicit refresh here raced the refresh triggered by connectionChanged(),
    // producing duplicate PubSub IQs and leaving one cancelled UI job waiting
    // if the backend was reset during the race.
    auto      *initJob       = initAsync(this);
    const auto finishInitJob = [this, initJob]() {
        if (initJob->state() != StorageJob::Succeeded) {
            qWarning().noquote() << "XMPP storage key was installed, but storage initialization failed:"
                                 << initJob->error().message;
            initJob->deleteLater();
            emit invalidated();
            return;
        }
        initJob->deleteLater();
        qInfo() << "XMPP recovery initialization completed; refreshing the note model";
        emit invalidated();
    };
    connect(initJob, &StorageJob::finished, this, finishInitJob);
    if (initJob->isFinished())
        finishInitJob();
    return true;
}

void XmppStorage::resolveStorageKeys(const QString &jid, XmppSettingsController *settings)
{
    if (transportStopped())
        return;
    if (jid.isEmpty() || keyResolutionInProgress_)
        return;
    auto config = readConfig();
    if (config.jid != jid) {
        const auto message = tr("Apply the XMPP account settings before synchronizing its key.");
        if (settings)
            settings->setKeyState({}, message);
        else
            reportError(message);
        return;
    }
    QString configurationError;
    if (!connectionConfigIsValid(config, &configurationError)) {
        if (settings)
            settings->setKeyState({}, configurationError);
        else
            reportError(configurationError);
        return;
    }
    if (config.omemoStateKey.size() != SecureEnvelope::MasterKeySize) {
        const auto message = tr("The local OMEMO key is unavailable. XMPP key synchronization cannot start.");
        if (settings)
            settings->setKeyState({}, message);
        else
            reportError(message);
        return;
    }
    keyResolutionInProgress_               = true;
    const auto                       epoch = configEpoch_;
    QPointer<XmppSettingsController> settingsGuard(settings);
    QMetaObject::invokeMethod(backend_, [this, config, jid, settingsGuard, epoch]() {
        if (transportStopped() || epoch != configEpoch_) {
            keyResolutionInProgress_ = false;
            return;
        }
        backend_->setConfig(config);
        backend_->ownOmemoDevicesAsync([this, jid, settingsGuard, epoch](auto devices, QString deviceError) mutable {
            QMetaObject::invokeMethod(
                this,
                [this, devices = std::move(devices), deviceError = std::move(deviceError), jid, settingsGuard,
                 epoch]() mutable {
                    if (transportStopped() || epoch != configEpoch_) {
                        keyResolutionInProgress_ = false;
                        return;
                    }

                    const bool localKeyMissing = readConfig().masterKey.size() != SecureEnvelope::MasterKeySize;
                    auto      *controller      = new XmppKeyResolutionController(
                        localKeyMissing, devices, deviceError,
                        [this, epoch](const QList<QByteArray>                      &keyIds,
                                      XmppKeyResolutionController::StatusCompletion completion) {
                            QMetaObject::invokeMethod(
                                backend_, [this, epoch, keyIds, completion = std::move(completion)]() mutable {
                                    if (transportStopped() || epoch != configEpoch_)
                                        return;
                                    backend_->trustOwnOmemoDevicesAsync(
                                        keyIds,
                                        [this, epoch,
                                         completion = std::move(completion)](XmppStatusResult result) mutable {
                                            QMetaObject::invokeMethod(
                                                this,
                                                [this, epoch, completion = std::move(completion),
                                                 result = std::move(result)]() mutable {
                                                    if (transportStopped() || epoch != configEpoch_)
                                                        return;
                                                    completion(std::move(result));
                                                },
                                                Qt::QueuedConnection);
                                        });
                                });
                        },
                        [this, epoch](quint32 deviceId, XmppKeyResolutionController::StatusCompletion completion) {
                            QMetaObject::invokeMethod(
                                backend_, [this, epoch, deviceId, completion = std::move(completion)]() mutable {
                                    if (transportStopped() || epoch != configEpoch_)
                                        return;
                                    backend_->removeOwnOmemoDeviceAsync(
                                        deviceId,
                                        [this, epoch,
                                         completion = std::move(completion)](XmppStatusResult result) mutable {
                                            QMetaObject::invokeMethod(
                                                this,
                                                [this, epoch, completion = std::move(completion),
                                                 result = std::move(result)]() mutable {
                                                    if (transportStopped() || epoch != configEpoch_)
                                                        return;
                                                    completion(std::move(result));
                                                },
                                                Qt::QueuedConnection);
                                        });
                                });
                        },
                        [this, epoch](XmppKeyResolutionController::AuditCompletion completion) {
                            auto progress = recoveryProgressCallback();
                            QMetaObject::invokeMethod(backend_,
                                                      [this, epoch, completion = std::move(completion),
                                                       progress = std::move(progress)]() mutable {
                                                          if (transportStopped() || epoch != configEpoch_)
                                                              return;
                                                          backend_->auditStorageKeysAsync(
                                                              [this, epoch, completion = std::move(completion)](
                                                                  XmppKeyAuditResult result) mutable {
                                                                  QMetaObject::invokeMethod(
                                                                      this,
                                                                      [this, epoch, completion = std::move(completion),
                                                                       result = std::move(result)]() mutable {
                                                                          if (transportStopped() || epoch != configEpoch_)
                                                                              return;
                                                                          completion(std::move(result));
                                                                      },
                                                                      Qt::QueuedConnection);
                                                              },
                                                              std::move(progress));
                                                      });
                        },
                        [this, epoch](const QList<QByteArray> &keys, const QByteArray &canonical,
                                      XmppKeyResolutionController::RekeyCompletion completion) {
                            auto progress = recoveryProgressCallback();
                            QMetaObject::invokeMethod(backend_,
                                                      [this, epoch, keys, canonical, completion = std::move(completion),
                                                       progress = std::move(progress)]() mutable {
                                                          if (transportStopped() || epoch != configEpoch_)
                                                              return;
                                                          backend_->rekeyStorageAsync(
                                                              keys, canonical,
                                                              [this, epoch, completion = std::move(completion)](
                                                                  XmppRekeyResult result) mutable {
                                                                  QMetaObject::invokeMethod(
                                                                      this,
                                                                      [this, epoch, completion = std::move(completion),
                                                                       result = std::move(result)]() mutable {
                                                                          if (transportStopped() || epoch != configEpoch_)
                                                                              return;
                                                                          completion(std::move(result));
                                                                      },
                                                                      Qt::QueuedConnection);
                                                              },
                                                              std::move(progress));
                                                      });
                        },
                        qBound(15000, readConfig().timeoutMs * 3, 120000),
                        [](XmppKeyResolutionController::KeyCompletion completion) {
                            XmppStatusResult result;
                            result.ok      = true;
                            const auto key = SecureEnvelope::generateMasterKey();
                            completion(std::move(result), key,
                                       SecureEnvelope::keyId(key, KeyDerivationProfile::PrivateNotes));
                        },
                        this,
                        [this, epoch](XmppBackend::ResourcesCallback completion) {
                            QMetaObject::invokeMethod(
                                backend_,
                                [this, epoch, completion = std::move(completion)]() mutable {
                                    if (transportStopped() || epoch != configEpoch_)
                                        return;
                                    backend_->onlineResourcesAsync([this, epoch, completion = std::move(completion)](
                                                                       QStringList resources, QString error) mutable {
                                        QMetaObject::invokeMethod(
                                            this,
                                            [this, epoch, completion = std::move(completion),
                                             resources = std::move(resources), error = std::move(error)]() mutable {
                                                if (transportStopped() || epoch != configEpoch_)
                                                    return;
                                                completion(std::move(resources), std::move(error));
                                            },
                                            Qt::QueuedConnection);
                                    });
                                },
                                Qt::QueuedConnection);
                        });

                    // Automatic retries are scoped to newly online resources;
                    // do not solicit keys repeatedly from unchanged peers.
                    controller->setNewResourceAuditor(
                        [this, epoch](QStringList resources, XmppKeyResolutionController::AuditCompletion completion) {
                            auto progress = recoveryProgressCallback();
                            QMetaObject::invokeMethod(
                                backend_,
                                [this, epoch, resources = std::move(resources), completion = std::move(completion),
                                 progress = std::move(progress)]() mutable {
                                    if (transportStopped() || epoch != configEpoch_)
                                        return;
                                    backend_->auditStorageKeysAsync(
                                        [this, epoch,
                                         completion = std::move(completion)](XmppKeyAuditResult result) mutable {
                                            QMetaObject::invokeMethod(
                                                this,
                                                [this, epoch, completion = std::move(completion),
                                                 result = std::move(result)]() mutable {
                                                    if (transportStopped() || epoch != configEpoch_)
                                                        return;
                                                    completion(std::move(result));
                                                },
                                                Qt::QueuedConnection);
                                        },
                                        std::move(progress), std::move(resources));
                                },
                                Qt::QueuedConnection);
                        });
                    keyResolutionController_ = controller;
                    QPointer<XmppKeyResolutionController> controllerGuard(controller);
                    controller->setKeyInstaller(
                        [this, jid, epoch, controllerGuard](QByteArray key, bool freshStart,
                                                            XmppKeyResolutionController::StatusCompletion completion) {
                            QMetaObject::invokeMethod(
                                this,
                                [this, jid, epoch, controllerGuard, key = std::move(key), freshStart,
                                 completion = std::move(completion)]() mutable {
                                    if (!controllerGuard || controllerGuard->completed() || transportStopped()
                                        || epoch != configEpoch_) {
                                        completion({ false, false, false, tr("The XMPP configuration changed") });
                                        return;
                                    }
                                    XmppStatusResult status;
                                    status.ok = installReceivedStorageKey(jid, key, freshStart);
                                    if (!status.ok)
                                        status.error = tr("The selected key could not be saved in the system keychain");
                                    completion(std::move(status));
                                },
                                Qt::QueuedConnection);
                        });
                    connect(controller, &XmppKeyResolutionController::finished, this,
                            [this, controller, settingsGuard, epoch](bool accepted) {
                                const auto rekeyed    = controller->rekeyResult();
                                const auto canonical  = controller->canonicalKey();
                                const auto freshStart = controller->freshStart();
                                if (keyResolutionController_ == controller)
                                    keyResolutionController_.clear();
                                keyResolutionInProgress_ = false;
                                controller->deleteLater();

                                // Successful acceptance includes the key installation,
                                // which advances the configuration epoch exactly once.
                                if (transportStopped() || epoch + 1 != configEpoch_ || !accepted)
                                    return;
                                if (!rekeyed.ok) {
                                    if (settingsGuard)
                                        settingsGuard->setKeyState(
                                            SecureEnvelope::keyId(canonical, KeyDerivationProfile::PrivateNotes),
                                            rekeyed.error);
                                    return;
                                }
                                if (settingsGuard) {
                                    settingsGuard->setKeyState(
                                        SecureEnvelope::keyId(canonical, KeyDerivationProfile::PrivateNotes),
                                        freshStart
                                            ? tr("New empty storage created; old encrypted notes were left unchanged")
                                            : tr("Recovery complete: %1 notes use the canonical key")
                                                  .arg(rekeyed.migrated + rekeyed.unchanged));
                                }
                            });
                    dialogPresenter_->presentKeyResolution(controller);
                },
                Qt::QueuedConnection);
        });
    });
}

XmppProgressCallback XmppStorage::recoveryProgressCallback()
{
    if (!keyResolutionController_)
        return {};
    const auto            epoch   = configEpoch_;
    auto                  handler = keyResolutionController_->progressCallback();
    QPointer<XmppStorage> guard(this);
    return [guard, epoch, handler = std::move(handler)](XmppSyncProgress progress) {
        if (!guard)
            return;
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, epoch, handler, progress = std::move(progress)]() mutable {
                if (!guard || guard->transportStopped() || epoch != guard->configEpoch_)
                    return;
                handler(std::move(progress));
            },
            Qt::QueuedConnection);
    };
}

void XmppStorage::abortKeyResolution()
{
    if (dialogPresenter_)
        dialogPresenter_->cancelAll();
    else if (keyResolutionController_)
        keyResolutionController_->abort();
    keyResolutionController_.clear();
    keyResolutionInProgress_ = false;
}

XmppStorage::~XmppStorage() { shutdown(); }

void XmppStorage::shutdown()
{
    if (shuttingDown_)
        return;
    shuttingDown_ = true;
    observedNotes_.clear();
    stopTransport();
}

void XmppStorage::applyBackgroundSuspension(bool suspended)
{
    if (shuttingDown_ || backgroundSuspended_ == suspended)
        return;
    backgroundSuspended_ = suspended;
    if (suspended) {
        stopTransport();
        recordSyncStep(tr("Synchronization paused"), false);
        emit invalidated();
        return;
    }
    if (errorState_ && !isStorageKeyMismatch(errorStateMessage_)) {
        emit invalidated();
        return;
    }
    backend_->start();
    resetRetryBackoff();
    retryInitialization();
}

void XmppStorage::stopTransport()
{
    ++configEpoch_;
    backgroundBodyRequests_.clear();
    bodyPrefetchQueue_.clear();
    bodyPrefetchRunning_ = false;
    accessible_ = false;
    cacheValid_ = false;
    transportOnline_   = false;
    backgroundSinceMs_ = 0;
    abortKeyResolution();
    cancelRefreshAttempt();
    folderPathUpdateQueue_.clear();
    folderPathUpdateQueued_.clear();
    folderPathUpdateInFlight_.clear();
    folderPathUpdateRunning_   = false;
    folderPathUpdateScheduled_ = false;
    cancelInitJobs();
    if (retryTimer_)
        retryTimer_->stop();
    if (backend_)
        backend_->shutdown();
}

XmppConfig XmppStorage::readConfig() const
{
    QSettings settings;
    instance_.selectSettings(settings);
    XmppConfig config;
    config.instanceId = settings.value(QStringLiteral("storage.xmpppubsub.instanceId")).toString();
    if (config.instanceId.isEmpty()) {
        config.instanceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings.setValue(QStringLiteral("storage.xmpppubsub.instanceId"), config.instanceId);
    }
    config.originId = settings.value(QStringLiteral("storage.xmpppubsub.originId")).toString();
    if (config.originId.isEmpty()) {
        config.originId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings.setValue(QStringLiteral("storage.xmpppubsub.originId"), config.originId);
    }

    config.jid = configuredJid(settings);
    if (!config.jid.isEmpty()) {
        const auto ownPassword = SecureKeyStore::readPassword(AnyKeepKeychainService, passwordKeyName(accountScope(instance_, config.jid)));
        if (ownPassword) {
            config.password = ownPassword.value;
            settings.remove(QStringLiteral("storage.xmpppubsub.password"));
        } else {
            // Psi uses service "xmpp" and the bare JID as its key. Importing it
            // also keeps AnyKeep usable on keychain backends that restrict
            // cross-application access later.
            const auto psiPassword = SecureKeyStore::readPassword(PsiKeychainService, config.jid);
            if (psiPassword) {
                config.password = psiPassword.value;
                if (!SecureKeyStore::writePassword(AnyKeepKeychainService, passwordKeyName(accountScope(instance_, config.jid)),
                                                   config.password))
                    settings.remove(QStringLiteral("storage.xmpppubsub.password"));
            } else {
                const auto legacy = settings.value(QStringLiteral("storage.xmpppubsub.password")).toString();
                if (!legacy.isEmpty()) {
                    config.password = legacy;
                    if (!SecureKeyStore::writePassword(AnyKeepKeychainService, passwordKeyName(accountScope(instance_, config.jid)), legacy))
                        settings.remove(QStringLiteral("storage.xmpppubsub.password"));
                }
            }
        }
    }
    config.host = settings.value(QStringLiteral("storage.xmpppubsub.host")).toString();
    config.port = settings.value(QStringLiteral("storage.xmpppubsub.port"), 0).toInt();

    const QString defaultResource = QStringLiteral("private-notes-") + config.originId.left(8);
    config.resource = settings.value(QStringLiteral("storage.xmpppubsub.resource"), defaultResource).toString();
    config.nodeName           = configuredNodeName(settings);
    config.timeoutMs          = settings.value(QStringLiteral("storage.xmpppubsub.timeoutMs"), 15000).toInt();
    if (!config.jid.isEmpty()) {
        const auto key = SecureKeyStore::read(storageKeyName(accountScope(instance_, config.jid)));
        if (key)
            config.masterKey = key.value;
        if (config.masterKey.size() == SecureEnvelope::MasterKeySize) {
            const auto currentKeyId       = SecureEnvelope::keyId(config.masterKey, KeyDerivationProfile::PrivateNotes);
            config.allowForeignKeyIndices = settings.value(freshStorageKeySetting(config.jid)).toString()
                == QString::fromLatin1(currentKeyId.toHex());
        }
        config.omemoStatePath   = omemoStatePath(Utils::anykeepDataDir(), accountScope(instance_, config.jid));
        const auto omemoKeyName = omemoStateKeyName(accountScope(instance_, config.jid));
#ifdef Q_OS_ANDROID
        const auto omemoKey = SecureKeyStore::read(omemoKeyName);
        if (omemoKey) {
            config.omemoStateKey = omemoKey.value;
        } else {
            // Android restores QtKeychain settings without their hardware-backed
            // private keys. An OMEMO identity is local device state, unlike the
            // XMPP note-storage master key: it can be recreated independently.
            const bool missingPrivateKey = omemoKey.error.code == CryptoError::Unavailable
                && omemoKey.error.message.contains(QStringLiteral("retrieve private key from keystore"),
                                                   Qt::CaseInsensitive);
            if (omemoKey.error.code == CryptoError::InvalidArgument || missingPrivateKey) {
                const auto change = LocalMediaStore::beginManifestChange();
                QString stagedPath, stageError;
                if (!XmppOmemoStateReset::stage(config.omemoStatePath, &stagedPath, &stageError)) {
                    qWarning().noquote() << "Could not stage old local OMEMO state:" << stageError;
                } else {
                    // A stale Android Keystore entry must be deleted before
                    // rewriting: getEntry() may fail even when containsAlias()
                    // still reports an alias. Never apply this to the XMPP
                    // note-storage key, whose value must be recovered.
                    CryptoError resetError;
                    if (missingPrivateKey)
                        resetError = SecureKeyStore::remove(omemoKeyName);
                    QByteArray replacement;
                    if (!resetError)
                        replacement = SecureEnvelope::generateMasterKey();
                    if (!resetError && replacement.size() != SecureEnvelope::MasterKeySize)
                        resetError = { CryptoError::Unavailable, QStringLiteral("Could not generate OMEMO state key") };
                    if (!resetError)
                        resetError = SecureKeyStore::write(omemoKeyName, replacement);
                    if (!resetError) {
                        config.omemoStateKey = replacement;
                        if (!XmppOmemoStateReset::discard(stagedPath))
                            qWarning() << "Could not remove temporary unreadable OMEMO state";
                        if (missingPrivateKey)
                            qWarning() << "Android Keystore lost the local OMEMO identity; a new device identity will "
                                          "be initialized";
                    } else {
                        if (!XmppOmemoStateReset::restore(config.omemoStatePath, stagedPath))
                            qWarning() << "Could not restore staged OMEMO state after failed key reset";
                        qWarning().noquote() << "Could not initialize the local OMEMO state key:" << resetError.message;
                    }
                }
            } else {
                qWarning().noquote() << "Could not access the local OMEMO state key:" << omemoKey.error.message;
            }
        }
#else
        const auto omemoKey = SecureKeyStore::loadOrCreate(omemoKeyName);
        if (omemoKey)
            config.omemoStateKey = omemoKey.value;
#endif
    }
    return config;
}

bool XmppStorage::connectionConfigIsValid(const XmppConfig &config, QString *error) const
{
    const QString bareJid = config.jid.section(QLatin1Char('/'), 0, 0);
    const int     at      = bareJid.indexOf(QLatin1Char('@'));
    if (at <= 0 || at == bareJid.size() - 1) {
        if (error)
            *error = tr("Enter a valid XMPP JID such as user@example.org.");
        return false;
    }
    if (config.password.isEmpty()) {
        if (error)
            *error = tr("Enter the XMPP account password.");
        return false;
    }
    if (config.resource.isEmpty()) {
        if (error)
            *error = tr("Enter an XMPP resource name.");
        return false;
    }
    if (config.nodeName.isEmpty()) {
        if (error)
            *error = tr("Enter a PubSub node name.");
        return false;
    }
    return true;
}

bool XmppStorage::configIsValid(const XmppConfig &config, QString *error) const
{
    if (!connectionConfigIsValid(config, error))
        return false;
    if (config.masterKey.size() != SecureEnvelope::MasterKeySize) {
        if (error)
            *error = tr("Create, import, or synchronize the XMPP storage encryption key.");
        return false;
    }
    if (config.omemoStateKey.size() != SecureEnvelope::MasterKeySize || config.omemoStatePath.isEmpty()) {
        if (error)
            *error = tr("The local OMEMO state cannot be protected by the system keychain.");
        return false;
    }
    return true;
}

bool XmppStorage::init()
{
    if (errorState_ && !isStorageKeyMismatch(errorStateMessage_)) {
        return false;
    }

    // Authentication is independent of both OMEMO state and the encrypted
    // private-note storage key. initAsync() negotiates TLS/SASL first.
    auto *job = initAsync(this);
    connect(job, &StorageJob::finished, job, &QObject::deleteLater);
    return accessible_;
}

StorageInitJob *XmppStorage::initAsync(QObject *owner)
{
    auto *job = new StorageInitJob(owner ? owner : this);
    job->start();
    if (transportStopped()) {
        job->cancel();
        return job;
    }
    if (errorState_ && !isStorageKeyMismatch(errorStateMessage_)) {
        job->fail({ StorageError::Unavailable, errorStateMessage_, false });
        return job;
    }
    config_ = readConfig();
    // Credentials, address and resource are required for SASL. OMEMO and
    // private-note keys must not prevent the XMPP session from authenticating.
    QString validationError;
    if (!connectionConfigIsValid(config_, &validationError)) {
        job->fail({ StorageError::NotConfigured, validationError, false });
        return job;
    }
    activeInitJobs_.insert(job);
    // Connection bootstrap is asynchronous. Expose it to the storage status
    // UI immediately instead of appearing idle until the first network signal.
    const auto clearPending = [this, job](const QString &summary) {
        if (!activeInitJobs_.remove(job))
            return;
        recordSyncStep(summary, false);
        if (activeInitJobs_.isEmpty())
            emit invalidated();
    };
    connect(job, &StorageJob::finished, this, [this, job, clearPending] {
        disconnect(job, &QObject::destroyed, this, nullptr);
        switch (job->state()) {
        case StorageJob::Succeeded:
            clearPending(tr("XMPP connected; ready to synchronize notes"));
            break;
        case StorageJob::Failed:
            clearPending(transportOnline_ ? tr("XMPP authenticated; encrypted notes need attention")
                                          : tr("XMPP connection failed"));
            break;
        default:
            clearPending(tr("XMPP connection cancelled"));
            break;
        }
    });
    connect(job, &QObject::destroyed, this, [this, clearPending] { clearPending(tr("XMPP connection cancelled")); });
    recordSyncStep(tr("Connecting to the XMPP server…"), true);
    if (activeInitJobs_.size() == 1)
        emit invalidated();
    openPersistentCache(config_);
    if (cacheAvailable_)
        emit invalidated();
    const auto config = config_;
    const auto epoch  = configEpoch_;
    QString    noteKeyError;
    bool       encryptedStoreReady = configIsValid(config, &noteKeyError);
    if (errorState_ && isStorageKeyMismatch(errorStateMessage_)) {
        // A wrong remote-storage key must never terminate an authenticated
        // XMPP session, including when that session needs to reconnect.
        encryptedStoreReady = false;
        noteKeyError        = errorStateMessage_;
    }
    QPointer<StorageInitJob> guard(job);
    QMetaObject::invokeMethod(
        backend_,
        [this, guard, config, epoch, encryptedStoreReady, noteKeyError = std::move(noteKeyError)]() mutable {
            if (!guard || guard->isFinished())
                return;
            if (transportStopped() || epoch != configEpoch_) {
                if (guard)
                    guard->cancel();
                return;
            }
            backend_->setConfig(config);
            const auto handleResult = [this, guard, epoch](XmppStatusResult result, bool authenticated,
                                                           QString missingKeyError) {
                QMetaObject::invokeMethod(
                    this,
                    [this, guard, epoch, result = std::move(result), authenticated,
                     missingKeyError = std::move(missingKeyError)]() mutable {
                        if (!guard || guard->isFinished())
                            return;
                        if (transportStopped() || epoch != configEpoch_) {
                            guard->cancel();
                            return;
                        }
                        if (authenticated && !missingKeyError.isEmpty()) {
                            // SASL succeeded. The note store is not ready, but
                            // this is NOT an authentication or transport error.
                            transportOnline_ = true;
                            accessible_      = false;
                            cacheValid_      = false;
                            resetRetryBackoff();
                            emit invalidated();
                            if (config_.masterKey.size() != SecureEnvelope::MasterKeySize
                                && config_.omemoStateKey.size() == SecureEnvelope::MasterKeySize) {
                                QTimer::singleShot(0, this, [this, jid = config_.jid] { resolveStorageKeys(jid); });
                            }
                            guard->fail({ StorageError::NotConfigured, missingKeyError, false });
                            return;
                        }
                        accessible_ = result.ok;
                        cacheValid_ = false;
                        if (result.ok) {
                            resetRetryBackoff();
                            refreshObservedNotes();
                            scheduleFolderPathSynchronization();
                            guard->complete();
                        } else {
                            if (result.retryable())
                                handleTransientFailure(result.error);
                            else
                                enterErrorState(result.error, true);
                            guard->fail(storageError(result, StorageError::Network));
                        }
                    },
                    Qt::QueuedConnection);
            };
            backend_->connectAsync([this, handleResult, encryptedStoreReady,
                                    noteKeyError = std::move(noteKeyError)](XmppStatusResult authenticated) mutable {
                if (!authenticated.ok) {
                    handleResult(std::move(authenticated), false, {});
                    return;
                }
                if (!encryptedStoreReady) {
                    handleResult(std::move(authenticated), true, std::move(noteKeyError));
                    return;
                }
                // Only a fully keyed store proceeds to OMEMO/PEP and index
                // preparation. Authentication itself has already succeeded.
                backend_->probeAsync(
                    [handleResult](XmppStatusResult result) mutable { handleResult(std::move(result), false, {}); });
            });
        },
        Qt::QueuedConnection);
    return job;
}

void XmppStorage::cancelInitJobs()
{
    QList<QPointer<StorageInitJob>> jobs;
    for (auto *job : std::as_const(activeInitJobs_))
        jobs.append(job);
    for (const auto &job : jobs) {
        if (job)
            job->cancel();
    }
}

const QString XmppStorage::systemName() const { return instance_.systemName(storageId); }

const QString XmppStorage::name() const { return instance_.name(tr("XMPP Private Notes")); }

QIcon XmppStorage::storageIcon() const { return icon_; }

QIcon XmppStorage::noteIcon() const { return icon_; }

bool XmppStorage::isAccessible() const { return accessible_ || cacheAvailable_; }

NoteStorage::ConnectivityState XmppStorage::connectivityState() const
{
    if (shuttingDown_)
        return ConnectivityState::Error;
    if (backgroundSuspended_)
        return ConnectivityState::Offline;
    // A transport already authenticated with SASL is online regardless of
    // the later availability of local encryption keys or credentials.
    if (transportOnline_)
        return ConnectivityState::Online;
    if (!connectionConfigIsValid(config_, nullptr) || errorState_)
        return ConnectivityState::Error;
    if (!activeInitJobs_.isEmpty() || retryInProgress_ || (retryTimer_ && retryTimer_->isActive()))
        return ConnectivityState::Connecting;
    return ConnectivityState::Offline;
}

bool XmppStorage::supportsMedia() const { return backend_ && backend_->supportsMedia(); }

bool XmppStorage::canAcceptWrites() const
{
    if (shuttingDown_ || errorState_)
        return false;
    return configIsValid(config_, nullptr);
}

QList<Note::Format> XmppStorage::availableFormats() const { return { Note::Markdown }; }

} // namespace AnyKeep
