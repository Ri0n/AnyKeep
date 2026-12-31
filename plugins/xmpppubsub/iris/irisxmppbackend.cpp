#include "irisxmppbackend.h"

#include "irischunkedmediasource.h"
#include "irisjinglepublicationprovider.h"
#include "iriskeysynctask.h"
#include "irismediasync.h"
#include "irisomemostorage.h"
#include "iristruststorage.h"
#include "localmediastore.h"
#include "mediachunkscheduler.h"
#include "mediachunkwirestream.h"
#include "mediapartialchunkcache.h"
#include "mediasource.h"
#include "mediastream.h"
#include "mediasyncservice.h"
#include "secureenvelope.h"
#include "utils.h"
#include "xmppnotecodec.h"
#include "xmpppayloadxml.h"
#include "xmppxmllog.h"
#include <QDir>
#include <QFile>
#include <QSaveFile>

#include <iris/httpfileupload.h>
#include <iris/jingle-ft.h>
#include <iris/jingle-pub.h>
#include <iris/jingle-session.h>
#include <iris/jingle.h>
#include <iris/s5b.h>
#include <iris/tcpportreserver.h>
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_clientstream.h>
#include <iris/xmpp_discoinfotask.h>
#include <iris/xmpp_encryption.h>
#include <iris/xmpp_features.h>
#include <iris/xmpp_file-sharing.h>
#include <iris/xmpp_omemo.h>
#include <iris/xmpp_pubsub.h>
#include <iris/xmpp_pubsubitem.h>
#include <iris/xmpp_resourcelist.h>
#include <iris/xmpp_status.h>
#include <iris/xmpp_tasks.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QtCrypto>

#include <QBuffer>
#include <QDomDocument>
#include <QLoggingCategory>
#include <QMetaObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QRunnable>
#include <QTemporaryFile>
#include <QThreadPool>
#include <QTimer>
#include <QUuid>
#include <QXmlStreamReader>

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

Q_LOGGING_CATEGORY(lcIrisXmpp, "anykeep.xmpp.iris")

namespace AnyKeep {
namespace {

    class BoundedRangeBuffer final : public QBuffer {
    public:
        BoundedRangeBuffer(std::shared_ptr<QByteArray> bytes, quint64 limit, QObject *parent) :
            QBuffer(bytes.get(), parent), bytes_(std::move(bytes)), limit_(limit)
        {
        }

    protected:
        qint64 writeData(const char *data, qint64 size) override
        {
            if (size < 0 || quint64(pos()) > limit_ || quint64(size) > limit_ - quint64(pos())) {
                setErrorString(QStringLiteral("Peer exceeded the requested media range"));
                return -1;
            }
            return QBuffer::writeData(data, size);
        }

    private:
        std::shared_ptr<QByteArray> bytes_;
        quint64                     limit_;
    };

    constexpr auto PublishOptionsFeature = "http://jabber.org/protocol/pubsub#publish-options";
    constexpr int  BatchSize             = 50;

    XMPP::Jid bareJid(const XmppConfig &config) { return XMPP::Jid(config.jid).withResource({}); }

    // Before Iris 1.6.5 the client decrypted incoming IQs internally. Newer
    // clients delegate session selection to the application.
    template<typename Client>
    void installKeySyncDecryption(Client *client, XMPP::OmemoEncryption *omemo, const XMPP::Jid &owner)
    {
        if constexpr (requires { typename Client::IncomingEncryptedStanzaHandler; }) {
            using Purpose = typename Client::EncryptionSessionPurpose;
            client->setIncomingEncryptedStanzaHandler(
                [owner, omemo](const QDomElement &xml, const QString &method, const XMPP::EncryptionContext &context,
                               Purpose purpose) -> XMPP::EncryptionJob * {
                    const XMPP::Jid from(xml.attribute(QStringLiteral("from")));
                    if (purpose != Purpose::Protocol || xml.tagName() != QStringLiteral("iq")
                        || method != XMPP::OmemoEncryption::methodId() || !from.isValid() || from.resource().isEmpty()
                        || !from.compare(owner, false))
                        return nullptr;
                    auto *session = omemo->startSession(XMPP::EncryptionMethod::XmppStanza, context);
                    if (!session)
                        return nullptr;
                    auto *job = session->decrypt(xml);
                    session->close();
                    return job;
                });
        }
    }

    XMPP::PubSubOptions privateNodeOptions(const QString &payloadType = XmppPayloadXml::payloadNamespace)
    {
        return {
            { QStringLiteral("pubsub#access_model"), { QStringLiteral("whitelist") } },
            { QStringLiteral("pubsub#persist_items"), { QStringLiteral("1") } },
            { QStringLiteral("pubsub#max_items"), { QStringLiteral("max") } },
            { QStringLiteral("pubsub#deliver_payloads"), { QStringLiteral("1") } },
            { QStringLiteral("pubsub#notify_retract"), { QStringLiteral("1") } },
            { QStringLiteral("pubsub#node_type"), { QStringLiteral("leaf") } },
            { QStringLiteral("pubsub#type"), { payloadType } },
        };
    }

    XMPP::PubSubOptions privatePublishOptions()
    {
        return { { QStringLiteral("pubsub#access_model"), { QStringLiteral("whitelist") } },
                 { QStringLiteral("pubsub#persist_items"), { QStringLiteral("1") } } };
    }

    bool optionTrue(const XMPP::PubSubOptions &options, const QString &key)
    {
        const auto values = options.value(key);
        if (values.isEmpty())
            return false;
        const auto value = values.constFirst().trimmed().toLower();
        return value == QStringLiteral("1") || value == QStringLiteral("true");
    }

    bool nodeConfigIsPrivate(const XMPP::PubSubOptions &options)
    {
        const auto access = options.value(QStringLiteral("pubsub#access_model"));
        return !access.isEmpty() && access.constFirst() == QStringLiteral("whitelist")
            && optionTrue(options, QStringLiteral("pubsub#persist_items"));
    }

    bool isItemNotFound(const XMPP::Task *task)
    {
        return task && !task->success() && task->error().condition == XMPP::Stanza::Error::ErrorCond::ItemNotFound;
    }

    bool isConflict(const XMPP::Task *task)
    {
        return task && !task->success() && task->error().condition == XMPP::Stanza::Error::ErrorCond::Conflict;
    }

    XmppTrustLevel toBackendTrust(XMPP::EncryptionTrustLevel trust)
    {
        switch (trust) {
        case XMPP::EncryptionTrustLevel::AutomaticallyTrusted:
            return XmppTrustLevel::AutomaticallyTrusted;
        case XMPP::EncryptionTrustLevel::ManuallyTrusted:
            return XmppTrustLevel::ManuallyTrusted;
        case XMPP::EncryptionTrustLevel::Authenticated:
            return XmppTrustLevel::Authenticated;
        case XMPP::EncryptionTrustLevel::Distrusted:
            return XmppTrustLevel::Distrusted;
        case XMPP::EncryptionTrustLevel::Undecided:
            return XmppTrustLevel::Undecided;
        }
        return XmppTrustLevel::Undecided;
    }

    bool trustedForRecovery(XMPP::EncryptionTrustLevel trust)
    {
        return trust == XMPP::EncryptionTrustLevel::ManuallyTrusted
            || trust == XMPP::EncryptionTrustLevel::Authenticated;
    }

    template <typename TaskType, typename Callback>
    void runIrisTask(TaskType *task, QObject *context, int timeoutMs, Callback callback)
    {
        if (!task) {
            callback(static_cast<TaskType *>(nullptr));
            return;
        }
        task->setTimeout(qMax(1, (timeoutMs + 999) / 1000));
        QObject::connect(task, &XMPP::Task::finished, context,
                         [task, callback = std::move(callback)]() mutable { callback(task); });
        task->go(true);
    }

    template <typename Callback> void runEncryptionJob(XMPP::EncryptionJob *job, QObject *context, Callback callback)
    {
        if (!job) {
            callback(static_cast<XMPP::EncryptionJob *>(nullptr));
            return;
        }
        if (job->isFinished()) {
            QTimer::singleShot(0, context, [job, callback = std::move(callback)]() mutable {
                callback(job);
                job->deleteLater();
            });
            return;
        }
        QObject::connect(job, &XMPP::EncryptionJob::finished, context, [job, callback = std::move(callback)]() mutable {
            callback(job);
            job->deleteLater();
        });
    }

    XmppStatusResult encryptionFailure(const XMPP::EncryptionJob *job, const QString &fallback)
    {
        XmppStatusResult result;
        result.error     = job && !job->errorString().isEmpty() ? job->errorString() : fallback;
        result.errorKind = XmppErrorKind::Security;
        if (job
            && (job->error() == XMPP::EncryptionJob::Error::NetworkError
                || job->error() == XMPP::EncryptionJob::Error::Cancelled))
            result.errorKind = XmppErrorKind::Transient;
        return result;
    }

    XMPP::PubSubItem pubSubItem(const XmppEncryptedPayload &payload)
    {
        QDomDocument document;
        auto         element = XmppPayloadXml::serialize(document, payload);
        document.appendChild(element);
        return XMPP::PubSubItem(payload.id, document.documentElement());
    }

    XmppPayloadParseResult parsePubSubItem(const XMPP::PubSubItem &item)
    {
        return XmppPayloadXml::parse(item.id(), item.payload());
    }

    QString firstTaskError(const XMPP::Task *task)
    {
        if (!task)
            return QStringLiteral("Iris could not start the XMPP operation");
        if (!task->statusString().isEmpty())
            return task->statusString();
        const auto description = task->error().description();
        if (!description.second.isEmpty())
            return description.second;
        if (!task->error().text.isEmpty())
            return task->error().text;
        return QStringLiteral("Unknown XMPP error");
    }

    QByteArray serializeFileSharing(const XMPP::StatelessFileSharing::FileSharing &sharing)
    {
        QDomDocument document;
        const auto   element = sharing.toXml(&document);
        if (element.isNull())
            return {};
        document.appendChild(element);
        return document.toByteArray(-1);
    }

    std::optional<XMPP::StatelessFileSharing::EncryptedSource>
    encryptedSource(const XMPP::StatelessFileSharing::FileSharing &sharing)
    {
        const auto sources = sharing.sources().items();
        if (sources.size() != 1 || sources.constFirst().type() != XMPP::StatelessFileSharing::Source::Type::Encrypted)
            return std::nullopt;
        const auto encrypted = sources.constFirst().encrypted();
        return encrypted.isValid() ? std::optional<XMPP::StatelessFileSharing::EncryptedSource>(encrypted)
                                   : std::nullopt;
    }

    XMPP::Hash sha256Hash(const QList<XMPP::Hash> &hashes)
    {
        for (const auto &hash : hashes) {
            if (hash.type() == XMPP::Hash::Sha256)
                return hash;
        }
        return {};
    }

    bool isHttpUrl(const QUrl &url)
    {
        return url.isValid()
            && (url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) == 0
                || url.scheme().compare(QStringLiteral("http"), Qt::CaseInsensitive) == 0);
    }

    QUrl durableUrl(const XMPP::StatelessFileSharing::EncryptedSource &encrypted)
    {
        for (const auto &source : encrypted.sources().items()) {
            if (source.type() == XMPP::StatelessFileSharing::Source::Type::UrlData && isHttpUrl(source.url()))
                return source.url();
        }
        return {};
    }

    XMPP::Jingle::JinglePub jinglePublication(const XMPP::StatelessFileSharing::EncryptedSource &encrypted)
    {
        for (const auto &source : encrypted.sources().items()) {
            if (source.type() == XMPP::StatelessFileSharing::Source::Type::JinglePub)
                return source.jinglePub();
        }
        return {};
    }

    bool usableCipherHash(const XMPP::Hash &hash)
    {
        return hash.type() == XMPP::Hash::Sha256 && (hash.data().isEmpty() || hash.data().size() == 32);
    }

    XmppStatusResult mediaFailure(QString error, XmppErrorKind kind = XmppErrorKind::Protocol)
    {
        XmppStatusResult result;
        result.error     = std::move(error);
        result.errorKind = kind;
        return result;
    }

} // namespace

struct IrisXmppBackend::ConnectionAttempt {
    bool                  finished { false };
    quint64               generation { 0 };
    QPointer<QObject>     guard;
    QPointer<QTimer>      timer;
    QList<StatusCallback> callbacks;
};

struct IrisXmppBackend::ReadyAttempt {
    bool                  finished { false };
    quint64               generation { 0 };
    QList<StatusCallback> callbacks;
};

IrisXmppBackend::IrisXmppBackend(QObject *parent) : XmppBackend(parent)
{
    wakeProbeTimer_ = new QTimer(this);
    wakeProbeTimer_->setSingleShot(true);
    connect(wakeProbeTimer_, &QTimer::timeout, this, &IrisXmppBackend::failWakeProbe);
    qRegisterMetaType<XmppRemoteNote>();
    connect(this, &XmppBackend::connectionChanged, this, [this](bool online) {
#ifdef IRIS_FT_DEFERRED_RECEIPTS
        for (const auto &job : std::as_const(mediaSyncJobs_))
            if (job)
                job->setConnected(online, client_);
#endif
        if (online && QCoreApplication::instance()) {
            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [guard = QPointer<IrisXmppBackend>(this)] {
                    if (guard)
                        MediaSyncService::instance()->refreshProvider(guard);
                },
                Qt::QueuedConnection);
        }
    });
}

IrisXmppBackend::~IrisXmppBackend()
{
    acceptingWork_ = false;
    resetClient();
}

void IrisXmppBackend::start() { acceptingWork_ = true; }

bool IrisXmppBackend::sameConfig(const XmppConfig &left, const XmppConfig &right)
{
    return left.jid == right.jid && left.password == right.password && left.host == right.host
        && left.port == right.port && left.resource == right.resource && left.nodeName == right.nodeName
        && left.originId == right.originId && left.timeoutMs == right.timeoutMs && left.masterKey == right.masterKey
        && left.omemoStateKey == right.omemoStateKey && left.omemoStatePath == right.omemoStatePath
        && left.allowForeignKeyIndices == right.allowForeignKeyIndices;
}

void IrisXmppBackend::setConfig(const XmppConfig &config)
{
    if (sameConfig(config_, config))
        return;
    config_ = config;
    resetClient();
    if (QCoreApplication::instance()) {
        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [guard = QPointer<IrisXmppBackend>(this), instanceId = config_.instanceId] {
                if (!guard)
                    return;
                MediaSyncService::instance()->registerObserver(
                    guard,
                    [instanceId](const MediaReference &reference) {
                        return reference.remoteData.value(QStringLiteral("xmpp.instance")).toString() == instanceId
                            && !reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray().isEmpty();
                    },
                    [guard](const MediaReference &reference) {
                        if (guard)
                            guard->observeMedia(reference);
                    });
            },
            Qt::QueuedConnection);
    }
    MediaRangeService::registerResolver(
        this,
        [instanceId = config_.instanceId](const MediaReference &reference) {
            return reference.remoteData.value(QStringLiteral("xmpp.instance")).toString() == instanceId
                && !reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray().isEmpty();
        },
        [this](MediaReference reference, qint64 offset, qint64 length, bool prioritize,
               MediaRangeService::Completion callback) {
            readMediaRangeAsync(std::move(reference), offset, length, std::move(callback), prioritize);
        });
}

void IrisXmppBackend::shutdown()
{
    acceptingWork_ = false;
    resetClient();
}

XmppStatusResult IrisXmppBackend::cancelledResult() const
{
    return { false, false,
             false, QStringLiteral("The XMPP configuration changed during initialization"),
             {},    XmppErrorKind::Configuration };
}

void IrisXmppBackend::resetClient()
{
    finishWakeProbe();
    streamManagementActive_ = false;
    ++generation_;
#ifdef IRIS_FT_DEFERRED_RECEIPTS
    const auto syncJobs = std::exchange(mediaSyncJobs_, {});
    for (const auto &job : syncJobs)
        if (job)
            delete job;
#endif
    mediaRangeTransfers_.clear();
    activeMediaRangeTransfers_ = 0;
    cachedLegacyMedia_.clear();
    cachedMediaChunk_.clear();
    cachedMediaPlain_.clear();
    const auto pendingChunks = std::exchange(pendingMediaChunks_, {});
    for (const auto &callbacks : pendingChunks) {
        for (const auto &callback : callbacks)
            callback({}, QStringLiteral("Media request cancelled"));
    }
    connected_  = false;
    omemoReady_ = false;
    prepared_   = false;

    auto cancelAttempt = [this](auto &attempt) {
        if (!attempt)
            return;
        auto old = std::exchange(attempt, {});
        if (old->finished)
            return;
        old->finished     = true;
        const auto result = cancelledResult();
        for (auto &callback : old->callbacks)
            callback(result);
    };
    cancelAttempt(connectionAttempt_);
    cancelAttempt(omemoAttempt_);
    cancelAttempt(readyAttempt_);

    destroyClientObjects();
}

void IrisXmppBackend::destroyClientObjects()
{
    pendingInboundKeyRequests_.clear();
    jinglePublicationProvider_ = nullptr;
    mediaReplicaWatches_.clear();
    pendingMediaPublicationNotes_.clear();
    reconcilingMediaNotes_.clear();
    pendingMediaReconciliations_.clear();
    publishingMediaNotes_.clear();
    keySyncTask_ = nullptr;
    pubSub_      = nullptr;
    omemo_       = nullptr;

    if (client_) {
        client_->close(true);
        delete client_;
        client_ = nullptr;
    }
    delete stream_;
    stream_ = nullptr;
    delete tlsHandler_;
    tlsHandler_ = nullptr;
    delete connector_;
    connector_ = nullptr;
    delete trustStorage_;
    trustStorage_ = nullptr;
    delete omemoStorage_;
    omemoStorage_        = nullptr;
    freshClientRequired_ = false;
}

void IrisXmppBackend::markDisconnected()
{
    finishWakeProbe();
    const bool wasConnected = connected_;
    connected_              = false;
    omemoReady_             = false;
    prepared_               = false;
    freshClientRequired_    = client_ != nullptr;
    if (wasConnected)
        emit connectionChanged(false);
}

void IrisXmppBackend::createClient()
{
    if (client_)
        return;

    connector_ = new XMPP::AdvancedConnector(this);
    connect(connector_, &XMPP::Connector::connected, this, [this]() {
        qInfo().noquote() << "Iris XMPP connector connected: host=" << connector_->host()
                          << "peer=" << connector_->peerAddress().toString() << "port=" << connector_->peerPort();
    });
    connect(connector_, &XMPP::Connector::error, this,
            [this]() { qInfo() << "Iris XMPP connector error:" << connector_->errorCode(); });
    if (!config_.host.isEmpty() || config_.port > 0) {
        const auto explicitHost = config_.host.isEmpty() ? XMPP::Jid(config_.jid).domain() : config_.host;
        connector_->setOptHostPort(explicitHost, config_.port > 0 ? quint16(config_.port) : quint16(5222));
    }
    connector_->setOptSSL(false);

    tlsHandler_ = XMPP::QCATLSHandler::createOwned(this);
    tlsHandler_->tls()->setTrustedCertificates(QCA::systemStore());
    tlsHandler_->setXMPPCertCheck(true);
    stream_ = new XMPP::ClientStream(connector_, tlsHandler_, this);
    stream_->setAllowPlain(XMPP::ClientStream::AllowPlainOverTLS);
    // Unlike Psi, AnyKeep previously left Iris's XEP-0198 disabled (its
    // SMState defaults to false). Enable stream resumption before login.
    stream_->setSMEnabled(true);
    streamManagementActive_ = false;
    connect(stream_, &XMPP::ClientStream::incomingXml, this, [this](const QString &xml) { handleWakeProbeXml(xml); });
    connect(stream_, &XMPP::ClientStream::stanzasAcked, this, [this](int) {
        if (wakeProbe_ == WakeProbe::StreamManagement)
            finishWakeProbe();
    });

    client_ = new XMPP::Client(this);
    client_->setNetworkAccessManager(new QNetworkAccessManager(client_));
#ifdef IRIS_FT_DEFERRED_RECEIPTS
    // Availability is per publishing resource, not the account's connection.
    // Only the matching media task is resumed when its device returns.
    connect(client_, &XMPP::Client::resourceAvailable, this, [this](const XMPP::Jid &jid, const XMPP::Resource &) {
        // A snapshot avoids invalidated QHash iterators if status
        // observers create another media job synchronously.
        const auto jobs = mediaSyncJobs_.values();
        for (const auto &job : jobs)
            if (job)
                job->setPublisherAvailable(jid, true);
    });
    connect(client_, &XMPP::Client::resourceUnavailable, this, [this](const XMPP::Jid &jid, const XMPP::Resource &) {
        const auto jobs = mediaSyncJobs_.values();
        for (const auto &job : jobs)
            if (job)
                job->setPublisherAvailable(jid, false);
    });
#endif
    client_->jingleManager()->setRemoteJidChecker(
        [owner = bareJid(config_)](const XMPP::Jid &requester) { return requester.compare(owner, false); });
    auto *tcpPortReserver = new XMPP::TcpPortReserver(client_);
    tcpPortReserver->registerScope(QStringLiteral("s5b"), new XMPP::S5BServersProducer);
    client_->setTcpPortReserver(tcpPortReserver);
    client_->setCaps(XMPP::CapsSpec(QStringLiteral("https://anykeep.net"), QCryptographicHash::Sha1));
    if (XmppXmlLog::isEnabled()) {
        connect(client_, &XMPP::Client::xmlIncoming, this,
                [](const QString &xml) { qCInfo(lcIrisXmpp).noquote() << "XMPP <<" << XmppXmlLog::sanitized(xml); });
        connect(client_, &XMPP::Client::xmlOutgoing, this,
                [](const QString &xml) { qCInfo(lcIrisXmpp).noquote() << "XMPP >>" << XmppXmlLog::sanitized(xml); });
    }
    pubSub_ = client_->pubSubManager();

    const auto irisStatePath = config_.omemoStatePath + QStringLiteral(".iris");
    omemoStorage_            = new IrisOmemoStorage(irisStatePath, config_.omemoStateKey, config_.jid);
    trustStorage_ = new IrisTrustStorage(irisStatePath + QStringLiteral(".trust"), config_.omemoStateKey, config_.jid);
    omemo_        = new XMPP::OmemoEncryption(client_, omemoStorage_, trustStorage_, client_);
    omemo_->setAcceptedSessionBuildingTrustLevels(XMPP::EncryptionTrustLevel::ManuallyTrusted
                                                  | XMPP::EncryptionTrustLevel::Authenticated);
    omemo_->setNewIdentityTrustLevel(XMPP::EncryptionTrustLevel::Undecided);
    client_->encryptionManager()->registerMethod(omemo_);
    installKeySyncDecryption(client_, omemo_, bareJid(config_));

    jinglePublicationProvider_ = new IrisJinglePublicationProvider(
        this, config_, irisStatePath + QStringLiteral(".jinglepub"), config_.omemoStateKey, client_);
    connect(client_, &XMPP::Client::xmlIncoming, jinglePublicationProvider_,
            &IrisJinglePublicationProvider::traceIncomingStart);
    connect(
        client_->jingleManager()->publicationManager(), &XMPP::Jingle::PublicationManager::publishedSessionStateChanged,
        jinglePublicationProvider_, [](const QString &id, XMPP::Jingle::PublicationManager::SessionState state) {
            qCDebug(lcIrisJingleMedia) << "Jingle publication registry state: publication=" << id << "state=" << state;
        });
    client_->jingleManager()->publicationManager()->registerProvider(jinglePublicationProvider_);
    connect(jinglePublicationProvider_, &XMPP::Jingle::PublishedSessionProvider::stateChanged, this,
            [this](XMPP::Jingle::PublishedSessionProvider::State state) {
                if (state != XMPP::Jingle::PublishedSessionProvider::State::Synchronized)
                    return;
                const auto pending = std::exchange(pendingMediaPublicationNotes_, {});
                for (const auto &note : pending)
                    checkMediaPublicationsAsync(note);
            });
    if (!jinglePublicationProvider_->errorString().isEmpty())
        qCWarning(lcIrisXmpp).noquote() << "Could not load the Jingle capability store:"
                                        << jinglePublicationProvider_->errorString();

    auto features = client_->features();
    features += client_->encryptionManager()->features();
    features.addFeature(IrisKeySyncTask::feature);
    features.addFeature(XmppNoteCodec::mediaFeature);
    features.addFeature(config_.indexNodeName() + QStringLiteral("+notify"));
    client_->setFeatures(features);

    keySyncTask_ = new IrisKeySyncTask(client_);
    connect(keySyncTask_, &IrisKeySyncTask::requestReceived, this, &IrisXmppBackend::handleKeySyncRequest,
            Qt::QueuedConnection);
    connect(keySyncTask_, &IrisKeySyncTask::trustRequestReceived, this, &IrisXmppBackend::handleKeySyncTrustRequest,
            Qt::QueuedConnection);

    connect(tlsHandler_, &XMPP::QCATLSHandler::tlsHandshaken, this, [this]() {
        const bool identityValid = tlsHandler_->peerIdentityValid();
        const bool hostnameValid = tlsHandler_->certMatchesHostname();
        if (!identityValid || !hostnameValid) {
            const auto *tls = tlsHandler_->tls();
            qCWarning(lcIrisXmpp) << "Rejecting XMPP TLS certificate for" << XMPP::Jid(config_.jid).domain()
                                  << "peerIdentityResult=" << (tls ? tls->peerIdentityResult() : -1)
                                  << "certificateValidity="
                                  << (tls ? static_cast<int>(tls->peerCertificateValidity()) : -1)
                                  << "hostnameMatch=" << hostnameValid;
            if (connectionAttempt_ && !connectionAttempt_->finished) {
                auto attempt      = connectionAttempt_;
                attempt->finished = true;
                if (attempt->timer)
                    attempt->timer->stop();
                if (attempt->guard)
                    attempt->guard->deleteLater();
                connectionAttempt_.reset();
                XmppStatusResult result { false, false,
                                          false, QStringLiteral("The XMPP server TLS certificate is invalid"),
                                          {},    XmppErrorKind::Security };
                for (auto &callback : attempt->callbacks)
                    callback(result);
            }
            stream_->close();
            return;
        }
        tlsHandler_->continueAfterHandshake();
    });

    connect(stream_, &XMPP::ClientStream::needAuthParams, this, [this](bool user, bool pass, bool realm) {
        const XMPP::Jid jid(config_.jid);
        if (user)
            stream_->setUsername(jid.node());
        if (pass)
            stream_->setPassword(config_.password);
        if (realm)
            stream_->setRealm(jid.domain());
        stream_->continueAfterParams();
    });
    connect(stream_, &XMPP::ClientStream::warning, this, [this](int warning) {
        if (warning == XMPP::ClientStream::WarnSMReconnection) {
            // Iris has already recognized a dead stream and is trying native
            // XEP-0198 resumption. Do not race that with our wake watchdog.
            finishWakeProbe();
            qInfo() << "Iris is reconnecting the managed XMPP stream";
            return;
        }
        if (warning == XMPP::ClientStream::WarnNoTLS) {
            if (connectionAttempt_ && !connectionAttempt_->finished) {
                auto attempt      = connectionAttempt_;
                attempt->finished = true;
                if (attempt->timer)
                    attempt->timer->stop();
                if (attempt->guard)
                    attempt->guard->deleteLater();
                connectionAttempt_.reset();
                const XmppStatusResult result { false, false,
                                                false, QStringLiteral("The XMPP server does not offer TLS"),
                                                {},    XmppErrorKind::Security };
                for (auto &callback : attempt->callbacks)
                    callback(result);
            }
            stream_->close();
            return;
        }
        stream_->continueAfterWarning();
    });
    connect(stream_, &XMPP::ClientStream::authenticated, this, [this]() {
        qInfo().noquote() << "Iris XMPP authenticated; publishing presence for resource" << stream_->jid().resource();
        const XMPP::Jid jid(config_.jid);
        client_->start(jid.domain(), jid.node(), config_.password, stream_->jid().resource());
        // Keep presence for PEP and full-JID key sync without accepting
        // ordinary chats addressed to the account's bare JID.
        XMPP::Status presence;
        presence.setPriority(-1);
        client_->setPresence(presence);
        connected_ = true;
        prepared_  = false;
        emit connectionChanged(true);

        if (connectionAttempt_ && !connectionAttempt_->finished) {
            auto attempt      = connectionAttempt_;
            attempt->finished = true;
            if (attempt->timer)
                attempt->timer->stop();
            if (attempt->guard)
                attempt->guard->deleteLater();
            connectionAttempt_.reset();
            for (auto &callback : attempt->callbacks)
                callback({ true });
        }
    });
    connect(stream_, &XMPP::ClientStream::connectionClosed, this, [this]() {
        qInfo() << "Iris XMPP connection closed before or after authentication; authenticated="
                << (stream_ && stream_->isAuthenticated());
        const bool wakeProbeInterrupted = wakeProbe_ != WakeProbe::None;
        markDisconnected();
        if (wakeProbeInterrupted)
            emit transportRecoveryRequested();
        if (client_ && client_->hasStream())
            client_->close(true);
        if (connectionAttempt_ && !connectionAttempt_->finished) {
            auto attempt      = connectionAttempt_;
            attempt->finished = true;
            if (attempt->timer)
                attempt->timer->stop();
            if (attempt->guard)
                attempt->guard->deleteLater();
            connectionAttempt_.reset();
            const XmppStatusResult result { false, false,
                                            false, QStringLiteral("XMPP connection closed before authentication"),
                                            {},    XmppErrorKind::Transient };
            for (auto &callback : attempt->callbacks)
                callback(result);
        }
    });
    connect(stream_, qOverload<int>(&XMPP::ClientStream::error), this, [this](int code) {
        qInfo() << "Iris XMPP stream error:" << code;
        const bool wakeProbeInterrupted = wakeProbe_ != WakeProbe::None;
        markDisconnected();
        if (wakeProbeInterrupted)
            emit transportRecoveryRequested();
        const auto errorKind
            = code == XMPP::ClientStream::ErrAuth ? XmppErrorKind::Authentication : XmppErrorKind::Transient;
        const auto message = code == XMPP::ClientStream::ErrAuth
            ? QStringLiteral("XMPP authentication failed")
            : QStringLiteral("Iris XMPP stream error %1").arg(code);
        if (connectionAttempt_ && !connectionAttempt_->finished) {
            auto attempt      = connectionAttempt_;
            attempt->finished = true;
            if (attempt->timer)
                attempt->timer->stop();
            if (attempt->guard)
                attempt->guard->deleteLater();
            connectionAttempt_.reset();
            const XmppStatusResult result { false, false, false, message, {}, errorKind };
            for (auto &callback : attempt->callbacks)
                callback(result);
        } else {
            emit backendError(message);
        }
    });

    connect(pubSub_, &XMPP::PubSubManager::itemPublished, this,
            [this](const XMPP::Jid &service, const QString &node, const XMPP::PubSubItem &item) {
                if (service.bare() != bareJid(config_).bare() || node != config_.indexNodeName())
                    return;
                const auto parsed = parsePubSubItem(item);
                if (!parsed.valid) {
                    qCWarning(lcIrisXmpp).noquote() << "Ignoring malformed private-note PEP item:" << parsed.error;
                    emit remoteNodeInvalidated();
                    return;
                }
                auto note = XmppNoteCodec::decodeIndex(parsed.payload, config_.masterKey, config_.indexNodeName());
                if (note) {
                    reconcilePublishedMediaAsync(note.value.id);
                    emit remoteNotePublished(note.value);
                } else
                    emit remoteNodeInvalidated();
            });
    connect(pubSub_, &XMPP::PubSubManager::itemRetracted, this,
            [this](const XMPP::Jid &service, const QString &node, const QString &id) {
                if (service.bare() == bareJid(config_).bare() && node == config_.indexNodeName()) {
                    reconcilePublishedMediaAsync(id);
                    emit remoteNoteRetracted(id);
                }
            });
    connect(pubSub_, &XMPP::PubSubManager::nodePurged, this, [this](const XMPP::Jid &service, const QString &node) {
        if (service.bare() == bareJid(config_).bare()
            && (node == config_.indexNodeName() || node == config_.contentNodeName()))
            emit remoteNodeInvalidated();
    });
    connect(pubSub_, &XMPP::PubSubManager::nodeDeleted, this, [this](const XMPP::Jid &service, const QString &node) {
        if (service.bare() == bareJid(config_).bare()
            && (node == config_.indexNodeName() || node == config_.contentNodeName()))
            emit remoteNodeInvalidated();
    });
}

void IrisXmppBackend::finishWakeProbe()
{
    if (wakeProbeTimer_)
        wakeProbeTimer_->stop();
    wakeProbe_ = WakeProbe::None;
    wakePingId_.clear();
}

void IrisXmppBackend::handleWakeProbeXml(const QString &xml)
{
    // Stream::incomingXml also sees every encrypted note stanza; avoid
    // needlessly reparsing those large payloads in normal operation.
    if (wakeProbe_ != WakeProbe::ServerPing
        && (streamManagementActive_ || !xml.contains(QStringLiteral("urn:xmpp:sm:3"))))
        return;
    QXmlStreamReader reader(xml);
    if (!reader.readNextStartElement())
        return;

    const QString name = reader.name().toString();
    const QString ns   = reader.namespaceUri().toString();
    if (ns == QStringLiteral("urn:xmpp:sm:3")
        && (name == QStringLiteral("enabled") || name == QStringLiteral("resumed"))) {
        // Iris authenticates only after SM negotiation completed. A matching
        // acknowledgement request is legal on this active stream.
        streamManagementActive_ = true;
        return;
    }
    if (wakeProbe_ == WakeProbe::ServerPing && name == QStringLiteral("iq")
        && reader.attributes().value(QStringLiteral("id")).toString() == wakePingId_
        && (reader.attributes().value(QStringLiteral("type")).toString() == QStringLiteral("result")
            || reader.attributes().value(QStringLiteral("type")).toString() == QStringLiteral("error"))) {
        // Even service-unavailable is a valid response proving the stream is
        // alive. Servers without XEP-0198 must never receive an SM <r/>.
        finishWakeProbe();
    }
}

void IrisXmppBackend::failWakeProbe()
{
    if (wakeProbe_ == WakeProbe::None || !connected_ || !acceptingWork_)
        return;
    qCWarning(lcIrisXmpp) << "XMPP wakeup liveness probe timed out; replacing stale transport";
    finishWakeProbe();
    markDisconnected();
    // close() alone can wait forever on a half-open Android TCP socket.
    // Retire the old stream and preserve the storage's encrypted cache.
    resetClient();
    emit transportRecoveryRequested();
}

void IrisXmppBackend::checkConnectionAfterResume()
{
    if (!acceptingWork_ || !connected_ || !stream_ || !stream_->isAuthenticated() || wakeProbe_ != WakeProbe::None)
        return;

    constexpr int WakeProbeTimeoutMs = 15000;
    wakeProbeTimer_->start(WakeProbeTimeoutMs);
    if (streamManagementActive_) {
        wakeProbe_ = WakeProbe::StreamManagement;
        qInfo() << "XMPP resume: checking XEP-0198 acknowledgement";
        stream_->writeDirect(QStringLiteral("<r xmlns='urn:xmpp:sm:3'/>"));
    } else {
        // Old servers can lack SM entirely. Probe with an ordinary XEP-0199
        // server IQ ping rather than sending them an invalid SM element.
        wakeProbe_  = WakeProbe::ServerPing;
        wakePingId_ = QStringLiteral("anykeep-wake-") + newUuid();
        qInfo() << "XMPP resume: checking server IQ ping (SM not negotiated)";
        stream_->writeDirect(
            QStringLiteral("<iq type='get' id='%1'><ping xmlns='urn:xmpp:ping'/></iq>").arg(wakePingId_));
    }
}

void IrisXmppBackend::connectToServerAsync(StatusCallback callback)
{
    if (!acceptingWork_) {
        callback({ false,
                   false,
                   false,
                   QStringLiteral("The XMPP backend is shutting down"),
                   {},
                   XmppErrorKind::Configuration });
        return;
    }
    const XMPP::Jid jid(config_.jid);
    if (!jid.isValid() || jid.node().isEmpty()) {
        callback(
            { false, false, false, QStringLiteral("A valid XMPP JID is required"), {}, XmppErrorKind::Configuration });
        return;
    }
    if (config_.password.isEmpty()) {
        callback(
            { false, false, false, QStringLiteral("The XMPP password is empty"), {}, XmppErrorKind::Authentication });
        return;
    }

    if (freshClientRequired_)
        destroyClientObjects();
    createClient();
    if (connected_ && stream_ && stream_->isAuthenticated()) {
        callback({ true });
        return;
    }
    if (connectionAttempt_ && connectionAttempt_->generation == generation_ && !connectionAttempt_->finished) {
        connectionAttempt_->callbacks.append(std::move(callback));
        return;
    }

    const auto attempt  = std::make_shared<ConnectionAttempt>();
    attempt->generation = generation_;
    attempt->callbacks.append(std::move(callback));
    auto *guard = new QObject(this);
    auto *timer = new QTimer(guard);
    timer->setSingleShot(true);
    attempt->guard     = guard;
    attempt->timer     = timer;
    connectionAttempt_ = attempt;

    connect(timer, &QTimer::timeout, guard, [this, attempt]() {
        if (attempt->finished)
            return;
        attempt->finished = true;
        if (connectionAttempt_ == attempt)
            connectionAttempt_.reset();
        const XmppStatusResult result {
            false, false,
            false, QStringLiteral("XMPP connection timed out after %1 ms").arg(config_.timeoutMs),
            {},    XmppErrorKind::Transient
        };
        qInfo().noquote() << result.error;
        for (auto &callback : attempt->callbacks)
            callback(result);
        if (stream_)
            stream_->close();
    });
    timer->start(qMax(1000, config_.timeoutMs));

    qInfo().noquote() << "Iris XMPP connecting: domain=" << jid.domain()
                      << "explicit-host=" << (!config_.host.isEmpty()) << "explicit-port=" << config_.port
                      << "timeout-ms=" << config_.timeoutMs << "resource=" << config_.resource;
    client_->connectToServer(stream_, jid.withResource(config_.resource));
}

XmppStatusResult IrisXmppBackend::taskFailure(const XMPP::Task *task, QString context) const
{
    XmppStatusResult result;
    const auto       detail = firstTaskError(task);
    result.error            = context.isEmpty() ? detail : QStringLiteral("%1: %2").arg(context, detail);
    if (!task) {
        result.errorKind = XmppErrorKind::Protocol;
        return result;
    }
    if (task->statusCode() == XMPP::Task::ErrTimeout || task->statusCode() == XMPP::Task::ErrDisc) {
        result.errorKind = XmppErrorKind::Transient;
        return result;
    }
    switch (task->error().condition) {
    case XMPP::Stanza::Error::ErrorCond::NotAuthorized:
        result.errorKind = XmppErrorKind::Authentication;
        break;
    case XMPP::Stanza::Error::ErrorCond::RemoteServerNotFound:
    case XMPP::Stanza::Error::ErrorCond::RemoteServerTimeout:
    case XMPP::Stanza::Error::ErrorCond::ResourceConstraint:
    case XMPP::Stanza::Error::ErrorCond::InternalServerError:
        result.errorKind = XmppErrorKind::Transient;
        break;
    case XMPP::Stanza::Error::ErrorCond::Forbidden:
    case XMPP::Stanza::Error::ErrorCond::NotAllowed:
    case XMPP::Stanza::Error::ErrorCond::RegistrationRequired:
        result.errorKind = XmppErrorKind::Configuration;
        break;
    default:
        result.errorKind = XmppErrorKind::Protocol;
        break;
    }
    return result;
}

void IrisXmppBackend::completeStatusForTask(XMPP::Task *task, StatusCallback callback, QString context)
{
    if (task && task->success())
        callback({ true });
    else
        callback(taskFailure(task, std::move(context)));
}

void IrisXmppBackend::ensureOmemoReadyAsync(StatusCallback callback)
{
    if (!acceptingWork_) {
        callback({ false,
                   false,
                   false,
                   QStringLiteral("The XMPP backend is shutting down"),
                   {},
                   XmppErrorKind::Configuration });
        return;
    }
    if (connected_ && omemoReady_ && omemo_ && omemo_->isReady()) {
        callback({ true });
        return;
    }
    if (omemoAttempt_ && omemoAttempt_->generation == generation_ && !omemoAttempt_->finished) {
        omemoAttempt_->callbacks.append(std::move(callback));
        return;
    }

    const auto attempt  = std::make_shared<ReadyAttempt>();
    attempt->generation = generation_;
    attempt->callbacks.append(std::move(callback));
    omemoAttempt_     = attempt;
    const auto finish = [this, attempt](XmppStatusResult result) {
        if (attempt->finished)
            return;
        attempt->finished = true;
        if (attempt->generation != generation_)
            result = cancelledResult();
        if (omemoAttempt_ == attempt)
            omemoAttempt_.reset();
        for (auto &callback : attempt->callbacks)
            callback(result);
    };

    connectToServerAsync([this, attempt, finish](XmppStatusResult status) mutable {
        if (!status.ok) {
            finish(std::move(status));
            return;
        }
        if (attempt->generation != generation_) {
            finish(cancelledResult());
            return;
        }
        if (!omemoStorage_ || !omemoStorage_->isValid()) {
            finish({ false,
                     false,
                     false,
                     omemoStorage_ ? omemoStorage_->errorString() : QStringLiteral("Iris OMEMO storage is unavailable"),
                     {},
                     XmppErrorKind::Security });
            return;
        }
        if (!trustStorage_ || !trustStorage_->isValid()) {
            finish({ false,
                     false,
                     false,
                     trustStorage_ ? trustStorage_->errorString() : QStringLiteral("Iris trust storage is unavailable"),
                     {},
                     XmppErrorKind::Security });
            return;
        }
        if (omemo_->isReady()) {
            omemoReady_ = true;
            finish({ true });
            return;
        }

        runEncryptionJob(
            omemo_->setUp(config_.resource), this, [this, attempt, finish](XMPP::EncryptionJob *job) mutable {
                if (attempt->generation != generation_) {
                    finish(cancelledResult());
                    return;
                }
                if (!job || !job->success()) {
                    finish(encryptionFailure(job, QStringLiteral("Could not initialize the OMEMO device")));
                    return;
                }
                omemoReady_ = omemo_->isReady();
                finish(omemoReady_
                           ? XmppStatusResult { true }
                           : XmppStatusResult { false,
                                                false,
                                                false,
                                                QStringLiteral("Iris OMEMO setup completed without a ready device"),
                                                {},
                                                XmppErrorKind::Security });
            });
    });
}

void IrisXmppBackend::verifyPrivateStorageSupportAsync(StatusCallback callback)
{
    auto *task = new XMPP::DiscoInfoTask(client_->rootTask());
    task->get(bareJid(config_));
    runIrisTask(task, this, config_.timeoutMs,
                [this, callback = std::move(callback)](XMPP::DiscoInfoTask *task) mutable {
                    if (!task || !task->success()) {
                        callback(taskFailure(task, QStringLiteral("Could not discover the PEP service")));
                        return;
                    }
                    const auto &item = task->item();
                    const bool  hasPepIdentity
                        = std::any_of(item.identities().cbegin(), item.identities().cend(), [](const auto &id) {
                              return id.category == QStringLiteral("pubsub") && id.type == QStringLiteral("pep");
                          });
                    if (!hasPepIdentity) {
                        callback({ false,
                                   false,
                                   false,
                                   QStringLiteral("The XMPP server does not advertise a pubsub/pep identity"),
                                   {},
                                   XmppErrorKind::Configuration });
                        return;
                    }
                    if (!item.features().test(QLatin1String(PublishOptionsFeature))) {
                        callback({ false,
                                   false,
                                   false,
                                   QStringLiteral("The server does not advertise PubSub publish-options; the client "
                                                  "will not store private notes there"),
                                   {},
                                   XmppErrorKind::Configuration });
                        return;
                    }
                    callback({ true });
                });
}

void IrisXmppBackend::verifyNodeAsync(QString nodeName, StatusCallback callback)
{
    auto *task = pubSub_->nodeConfig(bareJid(config_), nodeName);
    runIrisTask(task, this, config_.timeoutMs,
                [this, callback = std::move(callback)](XMPP::PubSubNodeConfigTask *task) mutable {
                    if (!task || !task->success()) {
                        callback(taskFailure(task, QStringLiteral("Could not verify the private-note PEP node")));
                        return;
                    }
                    if (!nodeConfigIsPrivate(task->options())) {
                        callback({ false,
                                   false,
                                   false,
                                   QStringLiteral(
                                       "The private-note PEP node is not persistent and private after configuration"),
                                   {},
                                   XmppErrorKind::Configuration });
                        return;
                    }
                    callback({ true });
                });
}

void IrisXmppBackend::ensureNodeAsync(QString nodeName, StatusCallback callback, QString payloadType)
{
    if (payloadType.isEmpty())
        payloadType = XmppPayloadXml::payloadNamespace;
    auto *task = pubSub_->nodeConfig(bareJid(config_), nodeName);
    runIrisTask(
        task, this, config_.timeoutMs,
        [this, nodeName = std::move(nodeName), payloadType = std::move(payloadType),
         callback = std::move(callback)](XMPP::PubSubNodeConfigTask *task) mutable {
            if (!task) {
                callback({ false,
                           false,
                           false,
                           QStringLiteral("Could not inspect the private-note PEP node"),
                           {},
                           XmppErrorKind::Protocol });
                return;
            }
            if (!task->success()) {
                if (!isItemNotFound(task)) {
                    callback(
                        taskFailure(task, QStringLiteral("Could not read the private-note PEP node configuration")));
                    return;
                }
                auto *create = pubSub_->createNode(bareJid(config_), nodeName, privateNodeOptions(payloadType));
                runIrisTask(
                    create, this, config_.timeoutMs,
                    [this, nodeName, callback = std::move(callback)](XMPP::PubSubCreateTask *create) mutable {
                        if (create && !create->success() && !isConflict(create)) {
                            callback(taskFailure(create, QStringLiteral("Could not create the private-note PEP node")));
                            return;
                        }
                        verifyNodeAsync(nodeName, std::move(callback));
                    });
                return;
            }
            if (nodeConfigIsPrivate(task->options())) {
                callback({ true });
                return;
            }
            auto       options  = task->options();
            const auto required = privateNodeOptions(payloadType);
            for (auto it = required.cbegin(); it != required.cend(); ++it)
                options.insert(it.key(), it.value());
            auto *configure = pubSub_->configureNode(bareJid(config_), nodeName, options);
            runIrisTask(configure, this, config_.timeoutMs,
                        [this, nodeName, callback = std::move(callback)](XMPP::PubSubConfigureTask *configure) mutable {
                            if (!configure || !configure->success()) {
                                callback(taskFailure(configure,
                                                     QStringLiteral("Could not configure the private-note PEP node")));
                                return;
                            }
                            verifyNodeAsync(nodeName, std::move(callback));
                        });
        });
}

void IrisXmppBackend::ensureReadyAsync(StatusCallback callback)
{
    if (prepared_) {
        callback({ true });
        return;
    }
    if (readyAttempt_ && readyAttempt_->generation == generation_ && !readyAttempt_->finished) {
        readyAttempt_->callbacks.append(std::move(callback));
        return;
    }

    const auto attempt  = std::make_shared<ReadyAttempt>();
    attempt->generation = generation_;
    attempt->callbacks.append(std::move(callback));
    readyAttempt_     = attempt;
    const auto finish = [this, attempt](XmppStatusResult result) {
        if (attempt->finished)
            return;
        attempt->finished = true;
        if (attempt->generation != generation_)
            result = cancelledResult();
        if (readyAttempt_ == attempt)
            readyAttempt_.reset();
        for (auto &callback : attempt->callbacks)
            callback(result);
    };

    ensureOmemoReadyAsync([this, attempt, finish](XmppStatusResult status) mutable {
        if (!status.ok) {
            finish(std::move(status));
            return;
        }
        verifyPrivateStorageSupportAsync([this, attempt, finish](XmppStatusResult status) mutable {
            if (!status.ok) {
                finish(std::move(status));
                return;
            }
            ensureNodeAsync(config_.indexNodeName(), [this, attempt, finish](XmppStatusResult status) mutable {
                if (!status.ok) {
                    finish(std::move(status));
                    return;
                }
                ensureNodeAsync(config_.contentNodeName(), [this, attempt, finish](XmppStatusResult status) mutable {
                    if (!status.ok) {
                        finish(std::move(status));
                        return;
                    }
                    ensureNodeAsync(
                        config_.jinglePubNodeName(),
                        [this, attempt, finish](XmppStatusResult status) mutable {
                            if (status.ok)
                                prepared_ = true;
                            finish(std::move(status));
                        },
                        XMPP::Jingle::JINGLEPUB_NS);
                });
            });
        });
    });
}

void IrisXmppBackend::connectAsync(StatusCallback callback) { connectToServerAsync(std::move(callback)); }

void IrisXmppBackend::probeAsync(StatusCallback callback) { ensureReadyAsync(std::move(callback)); }

QString IrisXmppBackend::newUuid() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

void IrisXmppBackend::listNodeItemIdsAsync(QString                                            nodeName,
                                           std::function<void(QStringList, XmppStatusResult)> callback)
{
    auto *task = new XMPP::JT_DiscoItems(client_->rootTask());
    task->get(bareJid(config_), nodeName);
    runIrisTask(task, this, config_.timeoutMs, [callback = std::move(callback)](XMPP::JT_DiscoItems *task) mutable {
        if (!task || !task->success()) {
            XmppStatusResult status;
            status.error = firstTaskError(task);
            status.errorKind
                = task && (task->statusCode() == XMPP::Task::ErrTimeout || task->statusCode() == XMPP::Task::ErrDisc)
                ? XmppErrorKind::Transient
                : XmppErrorKind::Protocol;
            callback({}, std::move(status));
            return;
        }
        QStringList ids;
        for (const auto &item : task->items()) {
            if (!item.name().isEmpty())
                ids.append(item.name());
        }
        callback(std::move(ids), { true });
    });
}

void IrisXmppBackend::fetchPayloadAsync(
    QString nodeName, QString id, std::function<void(std::optional<XmppEncryptedPayload>, XmppStatusResult)> callback)
{
    auto *task = pubSub_->items(bareJid(config_), nodeName, { id });
    runIrisTask(task, this, config_.timeoutMs,
                [this, id = std::move(id), callback = std::move(callback)](XMPP::PubSubItemsTask *task) mutable {
                    if (!task || !task->success()) {
                        auto status     = taskFailure(task);
                        status.notFound = isItemNotFound(task);
                        callback({}, std::move(status));
                        return;
                    }
                    const auto &items = task->items();
                    if (items.isEmpty()) {
                        callback({}, { false, false, true, QStringLiteral("The XMPP PubSub item was not found") });
                        return;
                    }
                    const auto parsed = parsePubSubItem(items.constFirst());
                    if (!parsed.valid || parsed.payload.id != id || items.constFirst().id() != id) {
                        callback({}, { false, false, false, parsed.valid ? QStringLiteral("Unexpected XMPP PubSub item identity")
                                                                     : parsed.error, {}, XmppErrorKind::Protocol });
                        return;
                    }
                    callback(parsed.payload, { true });
                });
}

void IrisXmppBackend::publishPayloadAsync(QString nodeName, XmppEncryptedPayload payload, StatusCallback callback)
{
    auto *task = pubSub_->publish(bareJid(config_), nodeName, pubSubItem(payload), privatePublishOptions());
    runIrisTask(
        task, this, config_.timeoutMs, [this, callback = std::move(callback)](XMPP::PubSubPublishTask *task) mutable {
            completeStatusForTask(task, std::move(callback), QStringLiteral("Could not publish the XMPP PubSub item"));
        });
}

void IrisXmppBackend::retractItemAsync(QString nodeName, QString id, StatusCallback callback)
{
    auto *task = pubSub_->retract(bareJid(config_), nodeName, id, true);
    runIrisTask(
        task, this, config_.timeoutMs, [this, callback = std::move(callback)](XMPP::PubSubRetractTask *task) mutable {
            if (task && (!task->success() && isItemNotFound(task))) {
                callback({ true });
                return;
            }
            completeStatusForTask(task, std::move(callback), QStringLiteral("Could not retract the XMPP PubSub item"));
        });
}

void IrisXmppBackend::listNotesAsync(ListCallback callback)
{
    const auto generation = generation_;
    ensureReadyAsync([this, generation, callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (generation != generation_) {
            XmppListResult result;
            static_cast<XmppStatusResult &>(result) = cancelledResult();
            callback(std::move(result));
            return;
        }
        if (!ready.ok) {
            XmppListResult result;
            static_cast<XmppStatusResult &>(result) = std::move(ready);
            callback(std::move(result));
            return;
        }

        const auto decode = [this](const QList<XMPP::PubSubItem> &items, XmppListResult &output) {
            for (const auto &item : items) {
                const auto parsed = parsePubSubItem(item);
                if (!parsed.valid) {
                    output.partial = true;
                    qCWarning(lcIrisXmpp).noquote()
                        << "Skipping unreadable XMPP index item" << item.id() << ':' << parsed.error;
                    continue;
                }
                if (const auto error = appendIndexPayload(config_, parsed.payload, output); error)
                    qCWarning(lcIrisXmpp).noquote()
                        << "Skipping unreadable XMPP index item" << item.id() << ':' << error.message;
            }
        };

        listNodeItemIdsAsync(
            config_.indexNodeName(),
            [this, generation, decode, callback = std::move(callback)](QStringList      ids,
                                                                       XmppStatusResult idsStatus) mutable {
                if (generation != generation_) {
                    XmppListResult result;
                    static_cast<XmppStatusResult &>(result) = cancelledResult();
                    callback(std::move(result));
                    return;
                }
                if (!idsStatus.ok) {
                    auto *all = pubSub_->items(bareJid(config_), config_.indexNodeName());
                    runIrisTask(all, this, config_.timeoutMs,
                                [this, decode, callback = std::move(callback)](XMPP::PubSubItemsTask *task) mutable {
                                    XmppListResult output;
                                    if (!task || !task->success()) {
                                        static_cast<XmppStatusResult &>(output) = taskFailure(
                                            task, QStringLiteral("Could not load the private-note index"));
                                        callback(std::move(output));
                                        return;
                                    }
                                    decode(task->items(), output);
                                    completeIndexList(config_, output);
                                    reconcilePublishedMediaAfterList(output);
                                    callback(std::move(output));
                                });
                    return;
                }

                auto                                       output       = std::make_shared<XmppListResult>();
                auto                                       offset       = std::make_shared<int>(0);
                auto                                       loadNext     = std::make_shared<std::function<void()>>();
                const std::weak_ptr<std::function<void()>> weakLoadNext = loadNext;
                *loadNext = [this, generation, ids = std::move(ids), decode, output, offset, weakLoadNext,
                             callback = std::move(callback)]() mutable {
                    if (generation != generation_) {
                        static_cast<XmppStatusResult &>(*output) = cancelledResult();
                        callback(std::move(*output));
                        return;
                    }
                    if (*offset >= ids.size()) {
                        completeIndexList(config_, *output);
                        reconcilePublishedMediaAfterList(*output);
                        callback(std::move(*output));
                        return;
                    }
                    const auto batch = ids.mid(*offset, BatchSize);
                    *offset += batch.size();
                    auto      *items = pubSub_->items(bareJid(config_), config_.indexNodeName(), batch);
                    const auto next  = weakLoadNext.lock();
                    if (!next) {
                        XmppListResult result;
                        static_cast<XmppStatusResult &>(result) = cancelledResult();
                        callback(std::move(result));
                        return;
                    }
                    runIrisTask(items, this, config_.timeoutMs,
                                [this, decode, output, next, callback](XMPP::PubSubItemsTask *task) mutable {
                                    if (!task || !task->success()) {
                                        static_cast<XmppStatusResult &>(*output) = taskFailure(
                                            task, QStringLiteral("Could not load the private-note index"));
                                        callback(std::move(*output));
                                        return;
                                    }
                                    decode(task->items(), *output);
                                    (*next)();
                                });
                };
                (*loadNext)();
            });
    });
}

void IrisXmppBackend::requestIndexAsync(QString id, quint64 generation, NoteCallback callback)
{
    fetchPayloadAsync(config_.indexNodeName(), id,
                      [this, generation, callback = std::move(callback)](std::optional<XmppEncryptedPayload> payload,
                                                                         XmppStatusResult status) mutable {
                          XmppNoteResult output;
                          if (generation != generation_) {
                              static_cast<XmppStatusResult &>(output) = cancelledResult();
                              callback(std::move(output));
                              return;
                          }
                          if (!status.ok || !payload) {
                              static_cast<XmppStatusResult &>(output) = std::move(status);
                              callback(std::move(output));
                              return;
                          }
                          auto decoded
                              = XmppNoteCodec::decodeIndex(*payload, config_.masterKey, config_.indexNodeName());
                          if (!decoded) {
                              output.error     = decoded.error.message;
                              output.errorKind = decoded.error.code == CryptoError::Unsupported
                                  ? XmppErrorKind::Protocol
                                  : XmppErrorKind::Security;
                              callback(std::move(output));
                              return;
                          }
                          output.note = std::move(decoded.value);
                          output.ok   = true;
                          callback(std::move(output));
                      });
}

XMPP::Jingle::Session *IrisXmppBackend::createPublishedMediaSession(const IrisJingleCapability &capability,
                                                                    const XMPP::Jid            &requester)
{
    if (!client_ || !capability.isValid() || !requester.compare(bareJid(config_), false))
        return nullptr;
    auto *manager = client_->jingleManager();
    auto *session = manager ? manager->newSession(requester) : nullptr;
    if (!session)
        return nullptr;
    auto *app = static_cast<XMPP::Jingle::FileTransfer::Application *>(
        session->newContent(XMPP::Jingle::FileTransfer::NS, session->role()));
    if (!app) {
        session->deleteLater();
        return nullptr;
    }

    XMPP::Jingle::FileTransfer::File file;
    file.setName(capability.reference.portableName + QStringLiteral(".encrypted"));
    file.setMediaType(QStringLiteral("application/octet-stream"));
    file.setSize(capability.wireSize);
    file.addHash(XMPP::Hash(XMPP::Hash::Sha256, capability.cipherHash));
    app->setFile(file);
    QObject::connect(app, &XMPP::Jingle::FileTransfer::Application::deviceRequested, app,
                     [app, capability](quint64 offset, std::optional<quint64> size) {
                         Q_UNUSED(size)
                         if (offset != 0)
                             return;
                         auto *plain = new MediaStream(capability.reference, app);
                         if (!plain->open(QIODevice::ReadOnly)) {
                             plain->deleteLater();
                             return;
                         }
                         auto *encrypted = new XMPP::StatelessFileSharing::EncryptingDevice(
                             plain, capability.cipher, capability.key, capability.iv, app);
                         if (!encrypted->open(QIODevice::ReadOnly)) {
                             encrypted->deleteLater();
                             return;
                         }
                         app->setDevice(encrypted);
                     });
    session->addContent(app);
    return session;
}

void IrisXmppBackend::prepareMediaAsync(XmppRemoteNote note, quint64 generation,
                                        std::function<void(XmppRemoteNote, XmppStatusResult)> callback)
{
    struct State {
        IrisXmppBackend                                      *backend = nullptr;
        XmppRemoteNote                                        note;
        quint64                                               generation = 0;
        qsizetype                                             index      = 0;
        std::function<void(XmppRemoteNote, XmppStatusResult)> callback;
    };
    auto state        = std::make_shared<State>();
    state->backend    = this;
    state->note       = std::move(note);
    state->generation = generation;
    state->callback   = std::move(callback);

    auto                                       next     = std::make_shared<std::function<void()>>();
    const std::weak_ptr<std::function<void()>> weakNext = next;
    *next                                               = [state, weakNext]() mutable {
        const auto next = weakNext.lock();
        if (!next)
            return;
        auto *backend = state->backend;
        if (state->generation != backend->generation_ || !backend->client_) {
            state->callback(std::move(state->note), backend->cancelledResult());
            return;
        }
        if (state->index >= state->note.media.size()) {
            XmppStatusResult ok;
            ok.ok = true;
            state->callback(std::move(state->note), std::move(ok));
            return;
        }

        auto      &media     = state->note.media[state->index];
        const auto reference = media.reference;
        if (!reference.isValid() || reference.size < 0) {
            state->callback(std::move(state->note),
                            mediaFailure(QStringLiteral("Invalid local media attachment metadata")));
            return;
        }

        auto      *mediaStore = LocalMediaStore::instance();
        const bool managed    = reference.hasContentFingerprint() && mediaStore->containsManagedBlob(reference.blobId);
        const auto external   = managed ? LocalMediaExternalSourceResult {} : mediaStore->externalSource(reference);
        // Editing a received note must preserve a remote descriptor even when
        // this device has not downloaded its payload. Text publication never
        // requires hydrating unchanged attachments.
        if (!managed && !external && reference.checksum.size() == 32) {
            const auto existing = parseIrisFileSharing(media.fileSharingXml);
            if (existing && existing->id() == reference.id.toString(QUuid::WithoutBraces) && existing->file().size()
                && *existing->file().size() == quint64(reference.size)
                && sha256Hash(existing->file().computedHashes()).data() == reference.checksum) {
                ++state->index;
                (*next)();
                return;
            }
        }
        if (!managed && (!reference.hasContentFingerprint() || !external)) {
            QString initializeError;
            if (!mediaStore->initialize(&initializeError)) {
                state->callback(
                    std::move(state->note),
                    mediaFailure(QStringLiteral("Could not initialize local media storage: %1").arg(initializeError),
                                 XmppErrorKind::Security));
                return;
            }
            const qsizetype                 mediaIndex = state->index;
            const QPointer<IrisXmppBackend> guard(backend);
            QThreadPool::globalInstance()->start(QRunnable::create([state, next, guard, mediaStore, reference,
                                                                    mediaIndex]() mutable {
                const auto fingerprinted = mediaStore->fingerprintExternalFile(reference);
                if (!guard)
                    return;
                QMetaObject::invokeMethod(
                    guard,
                    [state, next, guard, fingerprinted, mediaIndex]() mutable {
                        if (!guard)
                            return;
                        if (state->generation != guard->generation_ || !guard->client_) {
                            state->callback(std::move(state->note), guard->cancelledResult());
                            return;
                        }
                        if (!fingerprinted) {
                            state->callback(
                                std::move(state->note),
                                mediaFailure(
                                    QStringLiteral("Could not fingerprint local media: %1").arg(fingerprinted.error),
                                    XmppErrorKind::Security));
                            return;
                        }
                        if (state->index != mediaIndex || mediaIndex >= state->note.media.size()) {
                            state->callback(std::move(state->note),
                                            mediaFailure(QStringLiteral("Local media preparation was superseded"),
                                                         XmppErrorKind::Transient));
                            return;
                        }
                        state->note.media[mediaIndex].reference = fingerprinted.value;
                        (*next)();
                    },
                    Qt::QueuedConnection);
            }));
            return;
        }

        if (!reference.hasContentFingerprint()) {
            state->callback(
                std::move(state->note),
                mediaFailure(QStringLiteral("Local media content identity is unavailable"), XmppErrorKind::Security));
            return;
        }

        // Reuse an immutable representation across retries. The wire hash is
        // optional: Iris computes the transfer checksum while sending bytes.
        IrisChunkedMediaSource descriptor;
        if (const auto existing = parseIrisFileSharing(media.fileSharingXml)) {
            for (const auto &source : existing->sources().items()) {
                if (source.type() != XMPP::StatelessFileSharing::Source::Type::Other)
                    continue;
                const auto parsed
                    = IrisChunkedMediaSource::fromSource(source, quint64(reference.size), reference.checksum);
                if (parsed)
                    descriptor = parsed.value;
            }
        }
        if (!descriptor.parameters.isValid()) {
            const auto parameters = MediaChunkWire::generate(quint64(reference.size), reference.checksum);
            if (!parameters) {
                state->callback(std::move(state->note), mediaFailure(QStringLiteral("Invalid media geometry")));
                return;
            }
            descriptor.parameters = *parameters;
        }
        const auto wireSize = MediaChunkWire::wireSize(descriptor.parameters);
        if (!wireSize || !backend->jinglePublicationProvider_ || !backend->client_) {
            state->callback(std::move(state->note), mediaFailure(QStringLiteral("Jingle publication is unavailable")));
            return;
        }
        IrisJingleCapability capability;
        capability.from            = XMPP::Jid(backend->config_.jid).withResource(backend->config_.resource).full();
        capability.node            = backend->config_.jinglePubNodeName();
        capability.noteId          = state->note.id;
        capability.contentRevision = state->note.contentRevision;
        capability.reference       = reference;
        capability.representation  = IrisJingleMediaRepresentation::ChunkedAnyKeep;
        capability.chunked         = descriptor.parameters;
        capability.cipherHash      = descriptor.wireHash;
        capability.wireSize        = *wireSize;
        const auto prepared        = backend->jinglePublicationProvider_->prepare(std::move(capability));
        if (!prepared.publication.isValid()) {
            state->callback(std::move(state->note), mediaFailure(prepared.error, XmppErrorKind::Security));
            return;
        }
        auto finish = [state, next, reference, descriptor, publication = prepared.publication]() mutable {
            auto                                      nested = descriptor.sources;
            QList<XMPP::StatelessFileSharing::Source> sources;
            for (const auto &source : nested.items()) {
                if (source.type() != XMPP::StatelessFileSharing::Source::Type::JinglePub)
                    sources.append(source);
            }
            sources.append(XMPP::StatelessFileSharing::Source::fromJinglePub(publication));
            nested.setItems(sources);
            descriptor.sources = nested;
            XMPP::Jingle::FileTransfer::File file;
            file.setName(reference.originalName.isEmpty() ? reference.portableName : reference.originalName);
            file.setMediaType(reference.mediaType);
            file.setSize(quint64(reference.size));
            file.addHash(XMPP::Hash(XMPP::Hash::Sha256, reference.checksum));
            XMPP::StatelessFileSharing::Sources outer;
            outer.add(descriptor.toSource());
            XMPP::StatelessFileSharing::FileSharing sharing;
            sharing.setId(reference.id.toString(QUuid::WithoutBraces));
            sharing.setFile(file);
            sharing.setSources(outer);
            state->note.media[state->index].fileSharingXml = serializeFileSharing(sharing);
            ++state->index;
            (*next)();
        };
        auto *manager = backend->client_->jingleManager()->publicationManager();
        if (manager->publishedSessionState(prepared.publication.id())
            == XMPP::Jingle::PublicationManager::SessionState::Active) {
            finish();
            return;
        }
        auto *task = manager->publishSession(prepared.publication.id(), privatePublishOptions());
        runIrisTask(task, backend, backend->config_.timeoutMs, [state, finish](XMPP::PubSubPublishTask *task) mutable {
            if (state->generation != state->backend->generation_) {
                state->callback(std::move(state->note), state->backend->cancelledResult());
            } else if (!task || !task->success()) {
                state->callback(std::move(state->note),
                                state->backend->taskFailure(task, QStringLiteral("Could not publish media offer")));
            } else {
                finish();
            }
        });
    };
    (*next)();
}

#ifdef IRIS_FT_DEFERRED_RECEIPTS
IrisMediaSync *IrisXmppBackend::mediaSyncJob(const MediaReference &reference, const IrisChunkedMediaSource &descriptor)
{
    const auto publications = [this, descriptor, attachmentId = reference.id] {
        QList<XMPP::Jingle::JinglePub> result;
        for (const auto &source : descriptor.sources.items()) {
            if (source.type() == XMPP::StatelessFileSharing::Source::Type::JinglePub && source.jinglePub().isValid()
                && source.jinglePub().from().compare(bareJid(config_), false))
                result.append(source.jinglePub());
        }
        if (jinglePublicationProvider_)
            result.append(jinglePublicationProvider_->matchingPublications(descriptor, attachmentId));
        return result;
    };
    const auto cacheId = irisMediaChunkIdentity(descriptor.parameters);
    auto       job     = mediaSyncJobs_.value(cacheId);
    if (!job) {
        const auto offers = publications();
        if (offers.isEmpty())
            return nullptr;
        auto cache = LocalMediaStore::instance()->opaqueMediaCache(QStringLiteral("xmpp"), cacheId);
        if (!cache)
            return nullptr;
        job = new IrisMediaSync(client_, offers.first(), descriptor.parameters, std::move(cache), config_.timeoutMs,
                                this, reference);
        mediaSyncJobs_.insert(cacheId, job);
        if (jinglePublicationProvider_)
            connect(jinglePublicationProvider_, &IrisJinglePublicationProvider::publicationsChanged, job,
                    [job, publications] {
                        if (job)
                            job->setPublications(publications());
                    });
    }
    job->setPublications(publications());
    job->setConnected(connected_, client_);
    return job;
}
#endif

void IrisXmppBackend::checkMediaPublicationsAsync(XmppRemoteNote note)
{
    if (!connected_ || !prepared_ || !client_ || !jinglePublicationProvider_ || note.id.isEmpty()
        || note.contentRevision.isEmpty())
        return;
    using Provider = XMPP::Jingle::PublishedSessionProvider;
    if (jinglePublicationProvider_->state() != Provider::State::Synchronized) {
        if (jinglePublicationProvider_->state() == Provider::State::Synchronizing)
            pendingMediaPublicationNotes_.insert(note.id, std::move(note));
        return;
    }
    for (const auto &media : note.media) {
        const auto reference = media.reference;
        const auto sharing   = parseIrisFileSharing(media.fileSharingXml);
        if (!sharing || !reference.isValid() || reference.size < 0 || reference.checksum.size() != 32)
            continue;
        IrisChunkedMediaSource descriptor;
        for (const auto &source : sharing->sources().items()) {
            if (source.type() == XMPP::StatelessFileSharing::Source::Type::Other) {
                const auto parsed = IrisChunkedMediaSource::fromSource(source, reference.size, reference.checksum);
                if (parsed)
                    descriptor = parsed.value;
            }
        }
        IrisJingleCapability capability;
        capability.from            = bareJid(config_).withResource(config_.resource).full();
        capability.noteId          = note.id;
        capability.contentRevision = note.contentRevision;
        capability.reference       = reference;
        if (descriptor.isValid()) {
            capability.representation = IrisJingleMediaRepresentation::ChunkedAnyKeep;
            capability.chunked        = descriptor.parameters;
            capability.cipherHash     = descriptor.wireHash;
            capability.wireSize       = *MediaChunkWire::wireSize(descriptor.parameters);
        } else if (const auto encrypted = encryptedSource(*sharing)) {
            capability.cipher     = encrypted->cipher();
            capability.key        = encrypted->key();
            capability.iv         = encrypted->iv();
            capability.cipherHash = sha256Hash(encrypted->hashes()).data();
            const auto size       = XMPP::StatelessFileSharing::encryptedSize(capability.cipher, reference.size);
            if (!size)
                continue;
            capability.wireSize = *size;
        } else
            continue;
        if (LocalMediaStore::instance()->contains(reference)) {
            jinglePublicationProvider_->ensurePublishedAsync(std::move(capability));
            continue;
        }
#ifdef IRIS_FT_DEFERRED_RECEIPTS
        if (!descriptor.isValid())
            continue;
        const auto cacheId  = irisMediaChunkIdentity(descriptor.parameters);
        const auto watchKey = note.id + QLatin1Char(':') + cacheId;
        auto       job      = mediaSyncJobs_.value(cacheId);
        if (job && job->complete()) {
            jinglePublicationProvider_->ensurePublishedAsync(std::move(capability));
            continue;
        }
        if (mediaReplicaWatches_.contains(watchKey))
            continue;
        mediaReplicaWatches_.insert(watchKey);
        const auto publish = [this, generation = generation_, capability] {
            if (generation != generation_ || !jinglePublicationProvider_ || !connected_ || !prepared_)
                return;
            requestIndexAsync(capability.noteId, generation, [this, generation, capability](XmppNoteResult index) {
                if (generation == generation_ && jinglePublicationProvider_ && index.ok
                    && index.note.contentRevision == capability.contentRevision)
                    jinglePublicationProvider_->ensurePublishedAsync(capability);
            });
        };
        if (job) {
            connect(job, &IrisMediaSync::cacheComplete, this, [this, publish, watchKey] {
                mediaReplicaWatches_.remove(watchKey);
                publish();
            }, Qt::SingleShotConnection);
        } else {
            auto cache = LocalMediaStore::instance()->opaqueMediaCache(QStringLiteral("xmpp"), cacheId);
            if (!cache || cache->storedChunkNames().size() != qsizetype(descriptor.parameters.chunkCount())) {
                mediaReplicaWatches_.remove(watchKey);
                continue;
            }
            // Authenticate an existing complete cache asynchronously in small
            // batches. This probe has no client and never starts a download.
            auto *probe = new IrisMediaSync(nullptr, {}, descriptor.parameters, cache, config_.timeoutMs, this);
            connect(probe, &IrisMediaSync::cacheRestored, probe, [this, probe, publish, watchKey](bool complete) {
                mediaReplicaWatches_.remove(watchKey);
                if (complete)
                    publish();
                probe->deleteLater();
            });
        }
#endif
    }
}

void IrisXmppBackend::observeMedia(const MediaReference &reference)
{
#ifdef IRIS_FT_DEFERRED_RECEIPTS
    const auto sharing = parseIrisFileSharing(reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray());
    if (!sharing || reference.size < 0)
        return;
    IrisChunkedMediaSource descriptor;
    for (const auto &source : sharing->sources().items()) {
        if (source.type() != XMPP::StatelessFileSharing::Source::Type::Other)
            continue;
        const auto parsed = IrisChunkedMediaSource::fromSource(source, quint64(reference.size), reference.checksum);
        if (parsed)
            descriptor = parsed.value;
    }
    if (!descriptor.isValid())
        return;
    mediaSyncJob(reference, descriptor);
#else
    Q_UNUSED(reference)
#endif
}

void IrisXmppBackend::readMediaRangeAsync(MediaReference reference, qint64 offset, qint64 length,
                                          MediaRangeService::Completion callback, bool prioritize)
{
    const auto sharing = parseIrisFileSharing(reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray());
    if (!sharing || offset < 0 || length <= 0 || offset >= reference.size) {
        callback({}, QStringLiteral("Invalid remote media range"));
        return;
    }
    IrisChunkedMediaSource descriptor;
    for (const auto &source : sharing->sources().items()) {
        if (source.type() == XMPP::StatelessFileSharing::Source::Type::Other) {
            const auto parsed = IrisChunkedMediaSource::fromSource(source, quint64(reference.size), reference.checksum);
            if (parsed)
                descriptor = parsed.value;
        }
    }
    if (!descriptor.isValid()) {
        // Legacy XEP-0448 cannot expose unauthenticated prefixes. Keep the
        // compatibility path separate: download/verify once, then read locally.
        const auto legacyKey = QString::fromLatin1(reference.checksum.toHex());
        auto       readLocal = [offset, length, callback](const MediaReference &local) {
            auto    source = createLocalMediaSource(local);
            QString error;
            if (!source->open(&error)) {
                callback({}, error);
                return;
            }
            QByteArray bytes(qsizetype(qMin<qint64>(length, local.size - offset)), Qt::Uninitialized);
            const auto count = source->read(offset, bytes.data(), bytes.size(), &error);
            if (count < 0)
                callback({}, error);
            else {
                bytes.resize(qsizetype(count));
                callback(std::move(bytes), {});
            }
        };
        if (cachedLegacyMedia_.contains(legacyKey)) {
            readLocal(cachedLegacyMedia_.value(legacyKey));
            return;
        }
        if (!encryptedSource(*sharing)) {
            callback({}, QStringLiteral("Unsupported media descriptor"));
            return;
        }
        const auto generation = generation_;
        ensureReadyAsync(
            [this, generation, reference, sharing = *sharing, legacyKey, readLocal, callback](XmppStatusResult ready) {
                if (generation != generation_) {
                    callback({}, QStringLiteral("Media request cancelled"));
                    return;
                }
                if (!ready.ok) {
                    callback({}, ready.error);
                    return;
                }
                XmppRemoteMedia media { reference, serializeFileSharing(sharing) };
                downloadMediaAsync(
                    std::move(media), generation,
                    [this, generation, legacyKey, readLocal, callback](XmppRemoteMedia media, XmppStatusResult status) {
                        if (generation != generation_) {
                            callback({}, QStringLiteral("Media request cancelled"));
                            return;
                        }
                        if (!status.ok)
                            callback({}, status.error);
                        else {
                            cachedLegacyMedia_.insert(legacyKey, media.reference);
                            readLocal(media.reference);
                        }
                    });
            });
        return;
    }
    const auto    parameters      = descriptor.parameters;
    const quint64 index           = quint64(offset) / parameters.chunkSize;
    const auto    wireOffset      = MediaChunkWire::wireChunkOffset(parameters, index);
    const auto    firstWireLength = MediaChunkWire::wireChunkSize(parameters, index);
    const auto    wireSize        = MediaChunkWire::wireSize(parameters);
    if (!wireOffset || !firstWireLength || !wireSize) {
        callback({}, QStringLiteral("Invalid chunk geometry"));
        return;
    }
    // Amortize Jingle session setup for sequential readers while bounding read-ahead
    // to four records (normally 4 MiB), including random seeks near EOF.
    quint64 windowCount  = 1;
    quint64 windowLength = *firstWireLength;
#ifdef IRIS_FT_DEFERRED_RECEIPTS
    const auto transportSources = descriptor.sources.items();
    const bool publishedSync = std::any_of(transportSources.cbegin(), transportSources.cend(), [](const auto &source) {
        return source.type() == XMPP::StatelessFileSharing::Source::Type::JinglePub;
    });
#else
    const bool publishedSync = false;
#endif
    while (!publishedSync && windowCount < 4) {
        const auto nextLength = MediaChunkWire::wireChunkSize(parameters, index + windowCount);
        if (!nextLength || windowLength + *nextLength > 4 * (1048576 + 80))
            break;
        windowLength += *nextLength;
        ++windowCount;
    }
    const auto    wireLength = std::optional<quint64>(windowLength);
    const QString cacheId    = irisMediaChunkIdentity(parameters);
    auto          cache      = LocalMediaStore::instance()->opaqueMediaCache(QStringLiteral("xmpp"), cacheId);
    if (!cache) {
        callback({}, QStringLiteral("Cannot open encrypted XMPP media cache"));
        return;
    }
    const QString path = cacheId + QLatin1Char(':') + QString::number(index);
    auto          deliver
        = [parameters, index, offset, length, callback = std::move(callback)](QByteArray plain, QString error) {
              if (!error.isEmpty()) {
                  callback({}, std::move(error));
                  return;
              }
              const qint64 within = offset - qint64(index * parameters.chunkSize);
              if (within < 0 || within >= plain.size()) {
                  callback({}, QStringLiteral("Invalid plaintext range"));
                  return;
              }
              callback(plain.mid(qsizetype(within), qsizetype(qMin<qint64>(length, plain.size() - within))), {});
          };
#ifdef IRIS_FT_DEFERRED_RECEIPTS
    auto syncJob = [this, descriptor, reference]() -> IrisMediaSync * {
        return connected_ && client_ ? mediaSyncJob(reference, descriptor) : nullptr;
    };
    auto prioritizeSync = [syncJob, index, prioritize] {
        if (prioritize)
            if (const auto job = syncJob())
                job->prioritize(index);
    };
#else
    auto syncJob        = [] { return nullptr; };
    auto prioritizeSync = [] {};
#endif
    if (cachedMediaChunk_ == path) {
        prioritizeSync();
        deliver(cachedMediaPlain_, {});
        return;
    }
    const auto cached = cache->read(index, qint64(*firstWireLength), [parameters](quint64 i, const QByteArray &wire) {
        return bool(MediaChunkWire::decryptChunk(parameters, i, wire));
    });
    if (!cached.isEmpty()) {
        const auto opened = MediaChunkWire::decryptChunk(parameters, index, cached);
        if (opened) {
            cachedMediaChunk_ = path;
            cachedMediaPlain_ = opened.value;
            prioritizeSync();
            deliver(opened.value, {});
            return;
        }
    }
    const bool pending = pendingMediaChunks_.contains(path);
    if (!pending && pendingMediaChunks_.size() >= 8) {
        deliver({}, QStringLiteral("Too many pending media ranges"));
        return;
    }
    pendingMediaChunks_[path].append(std::move(deliver));
    if (pending) {
        prioritizeSync();
        return;
    }
    const auto generation = generation_;
    auto finish = [this, generation, path, cache, parameters, index, windowCount](QByteArray wire, QString error) {
        if (generation != generation_)
            return;
        QByteArray plain;
        if (error.isEmpty()) {
            qint64 cursor = 0;
            for (quint64 record = 0; record < windowCount; ++record) {
                const auto chunkLength = MediaChunkWire::wireChunkSize(parameters, index + record);
                if (!chunkLength || *chunkLength > quint64(wire.size() - cursor)) {
                    error = QStringLiteral("Truncated encrypted media window");
                    break;
                }
                const auto bytes = wire.mid(cursor, qint64(*chunkLength));
                cursor += qint64(*chunkLength);
                const auto opened = MediaChunkWire::decryptChunk(parameters, index + record, bytes);
                if (!opened) {
                    error = opened.error;
                    break;
                }
                if (record == 0)
                    plain = opened.value;
                if (!cache->write(
                        index + record, bytes, bytes.size(),
                        [parameters](quint64 i, const QByteArray &recordBytes) {
                            return bool(MediaChunkWire::decryptChunk(parameters, i, recordBytes));
                        },
                        &error)) {
                    if (error.isEmpty())
                        error = QStringLiteral("Cannot store authenticated XMPP media chunk");
                    break;
                }
            }
            if (error.isEmpty() && cursor != wire.size())
                error = QStringLiteral("Oversized encrypted media window");
            if (error.isEmpty()) {
                cachedMediaChunk_ = path;
                cachedMediaPlain_ = plain;
            }
        }
        const auto callbacks = pendingMediaChunks_.take(path);
        for (const auto &callback : callbacks)
            callback(plain, error);
    };
    ensureReadyAsync([this, generation, descriptor, syncJob, index, wireOffset, wireLength, wireSize, prioritize,
                      finish](XmppStatusResult ready) {
        if (generation != generation_)
            return;
        if (!ready.ok) {
            finish({}, ready.error);
            return;
        }
        auto startHttp = [this, generation, descriptor, wireOffset, wireLength, wireSize, finish] {
            if (generation != generation_ || !client_)
                return;
            QUrl url;
            for (const auto &source : descriptor.sources.items()) {
                if (source.type() == XMPP::StatelessFileSharing::Source::Type::UrlData) {
                    url = source.url();
                    break;
                }
            }
            if (url.isEmpty()) {
                finish({}, QStringLiteral("No media source is reachable"));
                return;
            }
            QNetworkRequest request(url);
            request.setRawHeader("Range",
                                 "bytes=" + QByteArray::number(*wireOffset) + '-'
                                     + QByteArray::number(*wireOffset + *wireLength - 1));
            request.setRawHeader("Accept-Encoding", "identity");
            request.setTransferTimeout(config_.timeoutMs);
            auto *reply = client_->networkAccessManager()->get(request);
            reply->setReadBufferSize(qint64(*wireLength) + 1);
            auto bytes = std::make_shared<QByteArray>();
            connect(reply, &QNetworkReply::readyRead, reply, [reply, bytes, wireLength] {
                *bytes += reply->readAll();
                if (quint64(bytes->size()) > *wireLength)
                    reply->abort();
            });
            connect(reply, &QNetworkReply::finished, this, [reply, bytes, wireOffset, wireLength, wireSize, finish] {
                reply->deleteLater();
                *bytes += reply->readAll();
                const QByteArray expected = "bytes " + QByteArray::number(*wireOffset) + '-'
                    + QByteArray::number(*wireOffset + *wireLength - 1) + '/' + QByteArray::number(*wireSize);
                if (reply->error() != QNetworkReply::NoError
                    || reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 206
                    || reply->rawHeader("Content-Range") != expected || quint64(bytes->size()) != *wireLength) {
                    finish({}, QStringLiteral("HTTP source did not return the requested encrypted range"));
                } else
                    finish(*bytes, {});
            });
        };
#ifdef IRIS_FT_DEFERRED_RECEIPTS
        auto job = syncJob();
        if (!job) {
            startHttp();
            return;
        }
        job->readWireChunk(
            index,
            [finish, startHttp](QByteArray bytes, QString error) {
                if (error.isEmpty())
                    finish(std::move(bytes), {});
                else {
                    qCWarning(lcIrisXmpp) << "Jingle media synchronization failed:" << error;
                    startHttp();
                }
            },
            prioritize);
#else
        XMPP::Jingle::JinglePub publication;
        for (const auto &source : descriptor.sources.items()) {
            if (source.type() == XMPP::StatelessFileSharing::Source::Type::JinglePub) {
                publication = source.jinglePub();
                break;
            }
        }
        if (!publication.isValid() || !publication.from().compare(bareJid(config_), false)) {
            startHttp();
            return;
        }
        fetchPublishedRangeAsync(publication.from(), publication.id(), *wireSize, *wireOffset, *wireLength,
                                 [finish, startHttp](QByteArray bytes, QString error) {
                                     if (error.isEmpty())
                                         finish(std::move(bytes), {});
                                     else {
                                         qCWarning(lcIrisXmpp) << "Jingle media range failed:" << error;
                                         startHttp();
                                     }
                                 });
#endif
    });
}

void IrisXmppBackend::fetchPublishedRangeAsync(XMPP::Jid publisher, QString publicationId, quint64 wireSize,
                                               quint64 offset, quint64 length, MediaRangeService::Completion callback)
{
    qCDebug(lcIrisJingleMedia) << "Queueing Jingle media range: publication=" << publicationId
                               << "publisher=" << publisher.full() << "offset=" << offset << "length=" << length
                               << "wire-size=" << wireSize << "queued=" << mediaRangeTransfers_.size()
                               << "active=" << activeMediaRangeTransfers_ << "generation=" << generation_;
    const auto generation = generation_;
    mediaRangeTransfers_.enqueue([this, generation, publisher, publicationId, wireSize, offset, length,
                                  callback = std::move(callback)]() mutable {
        startPublishedRangeAsync(publisher, publicationId, wireSize, offset, length,
                                 [this, guard = QPointer<IrisXmppBackend>(this), generation,
                                  callback = std::move(callback)](QByteArray bytes, QString error) mutable {
                                     if (!guard)
                                         return;
                                     if (generation == generation_)
                                         --activeMediaRangeTransfers_;
                                     callback(std::move(bytes), std::move(error));
                                     if (guard && generation == generation_)
                                         QTimer::singleShot(0, this, &IrisXmppBackend::startNextMediaRangeTransfer);
                                 });
    });
    startNextMediaRangeTransfer();
}

void IrisXmppBackend::startNextMediaRangeTransfer()
{
    if (!client_)
        return;
    // Each range negotiates an independent Jingle transfer. Admit several
    // ranges simultaneously, without recursively starting new sessions from
    // their completion callbacks. The cap bounds active network and memory use.
    while (activeMediaRangeTransfers_ < MaxConcurrentJingleRanges && !mediaRangeTransfers_.isEmpty()) {
        ++activeMediaRangeTransfers_;
        auto next = mediaRangeTransfers_.dequeue();
        next();
    }
}

void IrisXmppBackend::startPublishedRangeAsync(XMPP::Jid publisher, QString publicationId, quint64 wireSize,
                                               quint64 offset, quint64 length, MediaRangeService::Completion callback)
{
    qCDebug(lcIrisJingleMedia) << "Starting Jingle media range: publication=" << publicationId
                               << "publisher=" << publisher.full() << "offset=" << offset << "length=" << length;
    struct State {
        bool                                            finished = false;
        QPointer<XMPP::Jingle::Session>                 session;
        QPointer<XMPP::Jingle::PublishedSessionRequest> request;
        QPointer<QTimer>                                timer;
        QMetaObject::Connection                         incoming;
        std::shared_ptr<QByteArray>                     bytes = std::make_shared<QByteArray>();
    };
    auto       state      = std::make_shared<State>();
    const auto generation = generation_;
    auto       complete   = [state, publicationId, offset, length, callback = std::move(callback)](QString error) {
        if (state->finished)
            return;
        state->finished = true;
        const auto sid = state->session ? state->session->sid()
                                        : (state->request ? state->request->sid() : QString());
        if (error.isEmpty()) {
            qCInfo(lcIrisJingleMedia) << "Jingle media range received: publication=" << publicationId
                                     << "sid=" << sid << "offset=" << offset << "length=" << length
                                     << "received=" << state->bytes->size();
        } else {
            qCWarning(lcIrisJingleMedia) << "Jingle media range failed: publication=" << publicationId
                                        << "sid=" << sid << "offset=" << offset << "length=" << length
                                        << "received=" << state->bytes->size() << "error=" << error;
        }
        QObject::disconnect(state->incoming);
        if (state->timer)
            state->timer->deleteLater();
        if (state->request)
            state->request->deleteLater();
        if (state->session) {
            if (auto *scheduler = MediaChunkScheduler::instance())
                scheduler->releaseExternalTransfer(state->session);
        }
        if (state->session && state->session->state() < XMPP::Jingle::State::Finishing)
            state->session->terminate(error.isEmpty() ? XMPP::Jingle::Reason::Success
                                                      : XMPP::Jingle::Reason::FailedApplication);
        auto bytes = error.isEmpty() ? *state->bytes : QByteArray();
        callback(std::move(bytes), std::move(error));
    };
    auto *manager = client_->jingleManager();
    state->timer  = new QTimer(this);
    state->timer->setSingleShot(true);
    connect(state->timer, &QTimer::timeout, this, [complete, state, length] {
        complete(QStringLiteral("Media range transfer timed out (%1/%2 bytes)").arg(state->bytes->size()).arg(length));
    });
    state->timer->start(config_.timeoutMs);
    state->incoming = connect(
        manager, &XMPP::Jingle::Manager::incomingSession, this,
        [this, generation, state, complete, publisher, publicationId, wireSize, offset,
         length](XMPP::Jingle::Session *session) {
            if (state->finished || generation != generation_ || !state->request
                || session->sid() != state->request->sid() || !session->peer().compare(publisher))
                return;
            qCDebug(lcIrisJingleMedia) << "Incoming Jingle media range session: publication=" << publicationId
                                       << "sid=" << session->sid() << "offset=" << offset << "length=" << length;
            QList<XMPP::Jingle::FileTransfer::Application *> apps;
            for (auto *content : session->contentList()) {
                if (content && content->pad() && content->pad()->ns() == XMPP::Jingle::FileTransfer::NS)
                    apps.append(static_cast<XMPP::Jingle::FileTransfer::Application *>(content));
            }
            if (apps.size() != 1 || !apps[0]->file().size() || *apps[0]->file().size() != wireSize) {
                session->terminate(XMPP::Jingle::Reason::SecurityError);
                complete(QStringLiteral("Offered media range does not match its descriptor"));
                return;
            }
            state->session = session;
            auto *app      = apps[0];
            auto  accepted = app->file();
            accepted.setHashes({ XMPP::Hash(XMPP::Hash::Sha256) });
            accepted.setRange(XMPP::Jingle::FileTransfer::Range(offset, length));
            app->setAcceptFile(accepted);
            auto *buffer = new BoundedRangeBuffer(state->bytes, length, session);
            buffer->open(QIODevice::WriteOnly);
            connect(app, &XMPP::Jingle::FileTransfer::Application::deviceRequested, session,
                    [app, buffer, session, publicationId, offset, length,
                     complete](quint64 requestedOffset, std::optional<quint64> requestedLength) {
                        qCDebug(lcIrisJingleMedia)
                            << "Incoming media device requested: publication=" << publicationId
                            << "offset=" << requestedOffset << "length="
                            << (requestedLength ? QString::number(*requestedLength) : QStringLiteral("to-end"));
                        if (requestedOffset != offset || !requestedLength || *requestedLength != length) {
                            complete(QStringLiteral("Peer changed the requested range"));
                            return;
                        }
                        if (auto *scheduler = MediaChunkScheduler::instance())
                            scheduler->observeExternalTransfer(session);
                        app->setDevice(buffer, false);
                    });
            connect(app, &XMPP::Jingle::FileTransfer::Application::stateChanged, session,
                    [state, complete, publicationId, length, app](XMPP::Jingle::State status) {
                        qCDebug(lcIrisJingleMedia)
                            << "Incoming media transfer state: publication=" << publicationId << "state=" << int(status)
                            << "received=" << state->bytes->size() << "reason=" << int(app->lastReason().condition());
                        if (status == XMPP::Jingle::State::Finished) {
                            if (app->lastReason().condition() != XMPP::Jingle::Reason::Success) {
                                complete(
                                    QStringLiteral("Media range transfer failed (reason %1): %2")
                                        .arg(int(app->lastReason().condition())).arg(app->lastReason().text()));
                            } else {
                                complete(quint64(state->bytes->size()) == length
                                             ? QString()
                                             : QStringLiteral("Media range has an unexpected size (%1/%2)")
                                                   .arg(state->bytes->size())
                                                   .arg(length));
                            }
                        }
                    });
            connect(session, &XMPP::Jingle::Session::terminated, this,
                    [complete] { complete(QStringLiteral("Media range session terminated")); });
            session->accept();
        });
    state->request = manager->publicationManager()->requestPublishedSession(publisher, publicationId, this);
    connect(state->request, &XMPP::Jingle::PublishedSessionRequest::finished, this,
            [state, complete, publisher, publicationId, offset, length] {
                if (!state->request)
                    return;
                if (state->request->state() != XMPP::Jingle::PublishedSessionRequest::State::Succeeded) {
                    const auto error = state->request->error();
                    qCWarning(lcIrisJingleMedia)
                        << "Jingle publication start rejected: publication=" << publicationId
                        << "publisher=" << publisher.full() << "offset=" << offset << "length=" << length
                        << "xmpp-code=" << error.code() << "xmpp-type=" << int(error.type)
                        << "xmpp-condition=" << int(error.condition) << "description=" << error.description().second;
                    complete(QStringLiteral("Media publisher rejected start (XMPP %1: %2)")
                                 .arg(error.code())
                                 .arg(error.description().first));
                } else {
                    qCDebug(lcIrisJingleMedia) << "Jingle publication start accepted: publication=" << publicationId
                                               << "sid=" << state->request->sid();
                }
            });
    state->request->start();
}

void IrisXmppBackend::downloadMediaAsync(XmppRemoteMedia media, quint64 generation,
                                         std::function<void(XmppRemoteMedia, XmppStatusResult)> callback)
{
    const auto sharing = parseIrisFileSharing(media.fileSharingXml);
    if (!sharing || sharing->id() != media.reference.id.toString(QUuid::WithoutBraces)) {
        callback(std::move(media), mediaFailure(QStringLiteral("Invalid media file-sharing descriptor")));
        return;
    }

    const auto file      = sharing->file();
    const auto plainSize = file.size();
    const auto plainHash = sha256Hash(file.computedHashes());
    const auto encrypted = encryptedSource(*sharing);
    if (!plainSize || *plainSize > std::uint64_t(std::numeric_limits<qint64>::max()) || !plainHash.isValid()
        || plainHash.data().size() != 32 || !encrypted || !encrypted->isValid()) {
        callback(std::move(media), mediaFailure(QStringLiteral("Incomplete encrypted media metadata")));
        return;
    }
    const auto cipherHash    = sha256Hash(encrypted->hashes());
    const bool hasCipherHash = cipherHash.isValid() && cipherHash.data().size() == 32;
    const auto wireSize      = XMPP::StatelessFileSharing::encryptedSize(encrypted->cipher(), *plainSize);
    if (!wireSize || (cipherHash.isValid() && !cipherHash.data().isEmpty() && !hasCipherHash)) {
        callback(std::move(media), mediaFailure(QStringLiteral("Unsupported encrypted media descriptor")));
        return;
    }

    const auto originalName = file.name().isEmpty() ? QStringLiteral("attachment") : file.name();
    const auto mediaType = file.mediaType().isEmpty() ? QStringLiteral("application/octet-stream") : file.mediaType();
    const auto attachmentId     = media.reference.id;
    auto       finishCiphertext = [this, media, generation, encrypted = *encrypted, plainHash, plainSize, originalName,
                                   mediaType, attachmentId, cipherHash,
                                   hasCipherHash](QIODevice *ciphertext, auto &&done) mutable {
        if (generation != generation_) {
            done(std::move(media), cancelledResult());
            return;
        }
        if (!ciphertext || !ciphertext->isOpen() || ciphertext->isSequential() || !ciphertext->seek(0)) {
            done(std::move(media), mediaFailure(QStringLiteral("Encrypted media stream is not seekable")));
            return;
        }
        if (hasCipherHash) {
            const auto actualCipherHash = XMPP::Hash::from(XMPP::Hash::Sha256, ciphertext);
            if (!actualCipherHash.isValid() || actualCipherHash.data() != cipherHash.data() || !ciphertext->seek(0)) {
                done(std::move(media),
                     mediaFailure(QStringLiteral("Encrypted media integrity check failed"), XmppErrorKind::Security));
                return;
            }
        }

        QByteArray plaintext;
        QBuffer    plainBuffer(&plaintext);
        if (!plainBuffer.open(QIODevice::WriteOnly)
            || !XMPP::StatelessFileSharing::decryptToDevice(encrypted.cipher(), ciphertext, &plainBuffer,
                                                            encrypted.key(), encrypted.iv(), *plainSize)) {
            done(std::move(media), mediaFailure(QStringLiteral("Could not decrypt media"), XmppErrorKind::Security));
            return;
        }
        if (std::uint64_t(plaintext.size()) != *plainSize
            || QCryptographicHash::hash(plaintext, QCryptographicHash::Sha256) != plainHash.data()) {
            done(std::move(media),
                 mediaFailure(QStringLiteral("Plaintext media integrity check failed"), XmppErrorKind::Security));
            return;
        }
        const auto imported = LocalMediaStore::instance()->importData(plaintext, originalName, mediaType, attachmentId);
        if (!imported) {
            done(std::move(media),
                 mediaFailure(QStringLiteral("Could not store downloaded media: %1").arg(imported.error),
                              XmppErrorKind::Security));
            return;
        }
        // The downloaded blob replaces only local byte ownership. Poster data
        // was authenticated with the encrypted note and remains valid for the
        // original video attachment.
        const auto posterFrameMs           = media.reference.posterFrameMs;
        const auto thumbnailJpeg           = media.reference.videoThumbnailJpeg;
        const auto posterBlobId            = media.reference.posterBlobId;
        media.reference                    = imported.value;
        media.reference.posterFrameMs      = posterFrameMs;
        media.reference.videoThumbnailJpeg = thumbnailJpeg;
        media.reference.posterBlobId       = posterBlobId;
        done(std::move(media), XmppStatusResult { true });
    };

    struct DownloadState {
        IrisXmppBackend                                       *backend = nullptr;
        XmppRemoteMedia                                        media;
        quint64                                                generation             = 0;
        quint64                                                attempt                = 0;
        bool                                                   finished               = false;
        bool                                                   httpStarted            = false;
        bool                                                   waitingForPublications = false;
        QList<XMPP::Jingle::JinglePub>                         publications;
        QSet<QString>                                          publicationKeys;
        qsizetype                                              publicationIndex = 0;
        XMPP::Jingle::JinglePub                                currentPublication;
        QPointer<XMPP::Jingle::PublishedSessionRequest>        request;
        QPointer<XMPP::Jingle::Session>                        session;
        QPointer<QNetworkReply>                                reply;
        QPointer<QTemporaryFile>                               ciphertext;
        QMetaObject::Connection                                incomingConnection;
        QMetaObject::Connection                                providerConnection;
        std::function<void(XmppRemoteMedia, XmppStatusResult)> callback;
    };
    auto state        = std::make_shared<DownloadState>();
    state->backend    = this;
    state->media      = media;
    state->generation = generation;
    state->callback   = std::move(callback);

    const auto complete = [state](XmppRemoteMedia result, XmppStatusResult status) {
        if (state->finished)
            return;
        state->finished = true;
        QObject::disconnect(state->incomingConnection);
        QObject::disconnect(state->providerConnection);
        if (state->reply)
            state->reply->abort();
        if (state->request)
            state->request->deleteLater();
        if (state->session && state->session->state() < XMPP::Jingle::State::Finishing)
            state->session->terminate(
                status.ok ? XMPP::Jingle::Reason::Success : XMPP::Jingle::Reason::FailedApplication, status.error);
        if (state->ciphertext && state->ciphertext->parent() == state->backend)
            state->ciphertext->deleteLater();
        state->callback(std::move(result), std::move(status));
    };

    auto startHttp = std::make_shared<std::function<void()>>();
    *startHttp     = [state, complete, finishCiphertext, encrypted = *encrypted, wireSize]() mutable {
        auto *backend = state->backend;
        if (state->finished || state->httpStarted)
            return;
        state->httpStarted = true;
        if (state->generation != backend->generation_ || !backend->client_) {
            complete(std::move(state->media), backend->cancelledResult());
            return;
        }
        const auto url = durableUrl(encrypted);
        if (!url.isValid() || url.scheme().isEmpty()) {
            complete(std::move(state->media),
                     mediaFailure(QStringLiteral("No available media source is reachable"), XmppErrorKind::Transient));
            return;
        }

        auto *temp = new QTemporaryFile(backend);
        if (!temp->open()) {
            const auto error = temp->errorString();
            temp->deleteLater();
            complete(std::move(state->media),
                     mediaFailure(QStringLiteral("Could not create encrypted media temporary file: %1").arg(error),
                                  XmppErrorKind::Transient));
            return;
        }
        state->ciphertext = temp;
        QNetworkRequest request(url);
        auto           *reply = backend->client_->networkAccessManager()->get(request);
        state->reply          = reply;
        QObject::connect(reply, &QNetworkReply::readyRead, backend, [state, reply, temp, complete, wireSize]() mutable {
            if (state->finished)
                return;
            const auto chunk = reply->readAll();
            if ((!chunk.isEmpty() && temp->write(chunk) != chunk.size()) || std::uint64_t(temp->size()) > *wireSize) {
                reply->abort();
                complete(std::move(state->media),
                         mediaFailure(QStringLiteral("Could not store downloaded encrypted media safely"),
                                      XmppErrorKind::Transient));
            }
        });
        QObject::connect(
            reply, &QNetworkReply::finished, backend,
            [state, reply, temp, complete, finishCiphertext, wireSize]() mutable {
                reply->deleteLater();
                if (state->finished)
                    return;
                const auto tail = reply->readAll();
                if ((!tail.isEmpty() && temp->write(tail) != tail.size()) || reply->error() != QNetworkReply::NoError) {
                    const auto error = reply->errorString();
                    complete(std::move(state->media),
                             mediaFailure(QStringLiteral("Encrypted media download failed: %1").arg(error),
                                          XmppErrorKind::Transient));
                    return;
                }
                temp->flush();
                if (std::uint64_t(temp->size()) != *wireSize || !temp->seek(0)) {
                    complete(std::move(state->media),
                             mediaFailure(QStringLiteral("Encrypted media download has an unexpected size"),
                                          XmppErrorKind::Security));
                    return;
                }
                finishCiphertext(temp, complete);
            });
    };

    const auto addPublication = [state, this](const XMPP::Jingle::JinglePub &publication) {
        if (!publication.isValid() || !publication.from().compare(bareJid(config_), false))
            return;
        const auto key = publication.from().full() + QLatin1Char('\n') + publication.id();
        if (state->publicationKeys.contains(key))
            return;
        state->publicationKeys.insert(key);
        state->publications.append(publication);
    };
    const auto appendObserved = [state, addPublication, cipherHash, wireSize, hasCipherHash]() {
        if (!hasCipherHash)
            return;
        auto *provider = state->backend->jinglePublicationProvider_;
        if (!provider)
            return;
        for (const auto &publication : provider->matchingPublications(cipherHash.data(), *wireSize))
            addPublication(publication);
    };

    addPublication(jinglePublication(*encrypted));
    appendObserved();

    auto                                       tryNext     = std::make_shared<std::function<void()>>();
    const std::weak_ptr<std::function<void()>> weakTryNext = tryNext;
    *tryNext = [state, weakTryNext, appendObserved, wireSize, cipherHash, hasCipherHash, complete, finishCiphertext,
                startHttp]() mutable {
        const auto tryNext = weakTryNext.lock();
        if (!tryNext || state->finished || state->httpStarted)
            return;
        auto *backend = state->backend;
        if (state->generation != backend->generation_ || !backend->client_) {
            complete(std::move(state->media), backend->cancelledResult());
            return;
        }

        const auto attempt = ++state->attempt;
        QObject::disconnect(state->incomingConnection);
        state->incomingConnection = {};
        if (state->request) {
            state->request->deleteLater();
            state->request = nullptr;
        }
        if (state->session && state->session->state() < XMPP::Jingle::State::Finishing) {
            state->session->terminate(XMPP::Jingle::Reason::FailedApplication,
                                      QStringLiteral("Trying another published media source"));
        }
        state->session            = nullptr;
        state->ciphertext         = nullptr;
        state->currentPublication = {};

        appendObserved();
        if (state->publicationIndex >= state->publications.size()) {
            auto *provider = backend->jinglePublicationProvider_;
            if (provider
                && (provider->state() == XMPP::Jingle::PublishedSessionProvider::State::WaitingForConnection
                    || provider->state() == XMPP::Jingle::PublishedSessionProvider::State::Synchronizing)) {
                if (!state->waitingForPublications) {
                    state->waitingForPublications = true;
                    state->providerConnection     = QObject::connect(
                        provider, &XMPP::Jingle::PublishedSessionProvider::stateChanged, backend,
                        [state, tryNext, appendObserved](XMPP::Jingle::PublishedSessionProvider::State providerState) {
                            if (state->finished
                                || (providerState != XMPP::Jingle::PublishedSessionProvider::State::Synchronized
                                    && providerState != XMPP::Jingle::PublishedSessionProvider::State::Failed)) {
                                return;
                            }
                            QObject::disconnect(state->providerConnection);
                            state->providerConnection     = {};
                            state->waitingForPublications = false;
                            appendObserved();
                            (*tryNext)();
                        });
                }
                return;
            }
            (*startHttp)();
            return;
        }

        const auto publication    = state->publications.at(state->publicationIndex++);
        state->currentPublication = publication;
        auto *jingleManager       = backend->client_->jingleManager();
        auto *publicationManager  = jingleManager ? jingleManager->publicationManager() : nullptr;
        if (!jingleManager || !publicationManager) {
            (*tryNext)();
            return;
        }

        state->incomingConnection = QObject::connect(
            jingleManager, &XMPP::Jingle::Manager::incomingSession, backend,
            [state, tryNext, attempt, publication, wireSize, cipherHash, hasCipherHash, complete,
             finishCiphertext](XMPP::Jingle::Session *session) mutable {
                if (state->finished || state->httpStarted || state->attempt != attempt || !state->request
                    || state->request->state() != XMPP::Jingle::PublishedSessionRequest::State::Succeeded
                    || session->sid() != state->request->sid() || !session->peer().compare(publication.from())) {
                    return;
                }

                QList<XMPP::Jingle::FileTransfer::Application *> apps;
                for (auto *content : session->contentList()) {
                    if (content && content->pad() && content->pad()->ns() == XMPP::Jingle::FileTransfer::NS)
                        apps.append(static_cast<XMPP::Jingle::FileTransfer::Application *>(content));
                }
                if (apps.size() != 1) {
                    session->terminate(XMPP::Jingle::Reason::UnsupportedApplications,
                                       QStringLiteral("Expected exactly one file-transfer content"));
                    QTimer::singleShot(0, state->backend, [state, tryNext, attempt]() {
                        if (!state->finished && state->attempt == attempt)
                            (*tryNext)();
                    });
                    return;
                }
                auto      *app         = apps.constFirst();
                const auto offered     = app->file();
                const auto offeredHash = offered.hash(XMPP::Hash::Sha256);
                const bool hashMatches = hasCipherHash
                    ? offeredHash.isValid() && offeredHash.data() == cipherHash.data()
                    : offeredHash.isValid();
                if (!offered.size() || *offered.size() != *wireSize || !hashMatches) {
                    session->terminate(XMPP::Jingle::Reason::SecurityError,
                                       QStringLiteral("Published file does not match its descriptor"));
                    QTimer::singleShot(0, state->backend, [state, tryNext, attempt]() {
                        if (!state->finished && state->attempt == attempt)
                            (*tryNext)();
                    });
                    return;
                }

                auto *temp = new QTemporaryFile(session);
                if (!temp->open()) {
                    session->terminate(XMPP::Jingle::Reason::FailedApplication, temp->errorString());
                    temp->deleteLater();
                    QTimer::singleShot(0, state->backend, [state, tryNext, attempt]() {
                        if (!state->finished && state->attempt == attempt)
                            (*tryNext)();
                    });
                    return;
                }
                state->ciphertext = temp;
                state->session    = session;
                QObject::connect(session, &XMPP::Jingle::Session::terminated, session,
                                 [state, tryNext, attempt]() mutable {
                                     if (!state->finished && !state->httpStarted && state->attempt == attempt)
                                         (*tryNext)();
                                 });
                QObject::connect(
                    app, &XMPP::Jingle::FileTransfer::Application::deviceRequested, session,
                    [state, app, temp, session, tryNext, attempt](quint64 offset, std::optional<quint64> size) mutable {
                        Q_UNUSED(size)
                        if (state->finished || state->attempt != attempt)
                            return;
                        if (offset != 0 || !temp->resize(0) || !temp->seek(0)) {
                            session->terminate(XMPP::Jingle::Reason::FailedApplication,
                                               QStringLiteral("Media resume is not supported"));
                            (*tryNext)();
                            return;
                        }
                        app->setDevice(temp, false);
                    });
                QObject::connect(app, &XMPP::Jingle::FileTransfer::Application::stateChanged, session,
                                 [state, app, temp, tryNext, attempt, wireSize, complete,
                                  finishCiphertext](XMPP::Jingle::State appState) mutable {
                                     if (state->finished || state->httpStarted || state->attempt != attempt)
                                         return;
                                     if (appState == XMPP::Jingle::State::Finished) {
                                         temp->flush();
                                         if (std::uint64_t(temp->size()) != *wireSize || !temp->seek(0)) {
                                             (*tryNext)();
                                             return;
                                         }
                                         finishCiphertext(temp,
                                                          [state, tryNext, attempt, complete](
                                                              XmppRemoteMedia result, XmppStatusResult status) mutable {
                                                              if (state->finished || state->attempt != attempt)
                                                                  return;
                                                              if (status.ok)
                                                                  complete(std::move(result), std::move(status));
                                                              else
                                                                  (*tryNext)();
                                                          });
                                     } else if (appState == XMPP::Jingle::State::Finishing
                                                && app->lastReason().condition() != XMPP::Jingle::Reason::Success) {
                                         (*tryNext)();
                                     }
                                 });
                session->accept();
            });

        auto *request  = publicationManager->requestPublishedSession(publication.from(), publication.id(), backend);
        state->request = request;
        QObject::connect(request, &XMPP::Jingle::PublishedSessionRequest::finished, backend,
                         [state, request, tryNext, attempt]() mutable {
                             if (state->finished || state->httpStarted || state->attempt != attempt)
                                 return;
                             if (request->state() != XMPP::Jingle::PublishedSessionRequest::State::Succeeded) {
                                 (*tryNext)();
                                 return;
                             }
                             QTimer::singleShot(state->backend->config_.timeoutMs, state->backend,
                                                [state, tryNext, attempt]() mutable {
                                                    if (!state->finished && !state->httpStarted
                                                        && state->attempt == attempt && !state->session) {
                                                        (*tryNext)();
                                                    }
                                                });
                         });
        request->start();
    };
    (*tryNext)();
}

void IrisXmppBackend::requestNoteAsync(QString id, quint64 generation, NoteCallback callback, int attempt)
{
    const auto indexId = id;
    requestIndexAsync(
        indexId, generation,
        [this, id = std::move(id), generation, callback = std::move(callback), attempt](XmppNoteResult index) mutable {
            if (!index.ok) {
                callback(std::move(index));
                return;
            }
            fetchPayloadAsync(config_.contentNodeName(), id,
                              [this, id, generation, callback = std::move(callback), attempt, index = std::move(index)](
                                  std::optional<XmppEncryptedPayload> payload, XmppStatusResult status) mutable {
                                  XmppNoteResult output;
                                  if (generation != generation_) {
                                      static_cast<XmppStatusResult &>(output) = cancelledResult();
                                      callback(std::move(output));
                                      return;
                                  }
                                  if (!status.ok || !payload) {
                                      static_cast<XmppStatusResult &>(output) = std::move(status);
                                      callback(std::move(output));
                                      return;
                                  }
                                  auto content = XmppNoteCodec::decodeContent(*payload, config_.masterKey,
                                                                              config_.contentNodeName(), index.note);
                                  if (!content) {
                                      const auto inconsistent
                                          = QStringLiteral("private-note content does not match its index revision");
                                      if (content.error.message == inconsistent && attempt < 3) {
                                          requestNoteAsync(id, generation, std::move(callback), attempt + 1);
                                          return;
                                      }
                                      output.error = content.error.message;
                                      if (content.error.message == inconsistent)
                                          output.errorKind = XmppErrorKind::Transient;
                                      callback(std::move(output));
                                      return;
                                  }
                                  output.note = std::move(content.value);
                                  for (auto &media : output.note.media) {
                                      const auto sharing = parseIrisFileSharing(media.fileSharingXml);
                                      if (!sharing || !sharing->file().size()
                                          || *sharing->file().size() > quint64(std::numeric_limits<qint64>::max())) {
                                          output.error = QStringLiteral("Invalid media metadata");
                                          callback(std::move(output));
                                          return;
                                      }
                                      const auto file              = sharing->file();
                                      media.reference.size         = qint64(*file.size());
                                      media.reference.originalName = file.name();
                                      media.reference.portableName
                                          = Utils::portableFileName(file.name(), QStringLiteral("attachment"));
                                      media.reference.mediaType = file.mediaType();
                                      media.reference.checksum  = sha256Hash(file.computedHashes()).data();
                                  }
                                  if (jinglePublicationProvider_)
                                      jinglePublicationProvider_->restorePublishedBlobs(output.note);
                                  output.ok = true;
                                  callback(std::move(output));
                              });
        });
}

void IrisXmppBackend::getNoteAsync(QString id, NoteCallback callback)
{
    const auto generation = generation_;
    ensureReadyAsync(
        [this, generation, id = std::move(id), callback = std::move(callback)](XmppStatusResult ready) mutable {
            if (!ready.ok) {
                XmppNoteResult output;
                static_cast<XmppStatusResult &>(output) = std::move(ready);
                callback(std::move(output));
                return;
            }
            requestNoteAsync(std::move(id), generation, std::move(callback));
        });
}

void IrisXmppBackend::publishNoteAsync(XmppRemoteNote note, quint64 generation, NoteCallback callback)
{
    const auto noteId = note.id;
    publishingMediaNotes_.insert(noteId);
    auto completion = std::move(callback);
    callback = [this, generation, noteId, completion = std::move(completion)](XmppNoteResult result) mutable {
        if (generation == generation_) {
            publishingMediaNotes_.remove(noteId);
            if (result.ok || pendingMediaReconciliations_.remove(noteId))
                reconcilePublishedMediaAsync(noteId);
        }
        completion(std::move(result));
    };
    note.parentRevision  = note.revision;
    note.revision        = newUuid();
    note.contentRevision = note.revision;
    note.originId        = config_.originId;
    if (!note.preserveModified || !note.modified.isValid())
        note.modified = QDateTime::currentDateTimeUtc();
    note.format         = QStringLiteral("markdown");
    note.contentPresent = true;

    prepareMediaAsync(
        std::move(note), generation,
        [this, generation, callback = std::move(callback)](XmppRemoteNote note, XmppStatusResult mediaStatus) mutable {
            XmppNoteResult output;
            if (!mediaStatus.ok) {
                static_cast<XmppStatusResult &>(output) = std::move(mediaStatus);
                callback(std::move(output));
                return;
            }
            if (generation != generation_) {
                static_cast<XmppStatusResult &>(output) = cancelledResult();
                callback(std::move(output));
                return;
            }

            auto content = XmppNoteCodec::encodeContent(note, config_.masterKey, config_.contentNodeName());
            auto index   = XmppNoteCodec::encodeIndex(note, config_.masterKey, config_.indexNodeName());
            if (!content || !index) {
                output.error = !content ? content.error.message : index.error.message;
                callback(std::move(output));
                return;
            }

            publishPayloadAsync(config_.contentNodeName(), content.value,
                                [this, generation, note = std::move(note), index = std::move(index.value),
                                 callback = std::move(callback)](XmppStatusResult status) mutable {
                                    if (!status.ok) {
                                        XmppNoteResult output;
                                        static_cast<XmppStatusResult &>(output) = std::move(status);
                                        callback(std::move(output));
                                        return;
                                    }
                                    if (generation != generation_) {
                                        XmppNoteResult output;
                                        static_cast<XmppStatusResult &>(output) = cancelledResult();
                                        callback(std::move(output));
                                        return;
                                    }
                                    publishPayloadAsync(config_.indexNodeName(), std::move(index),
                                                        [note = std::move(note), callback = std::move(callback)](
                                                            XmppStatusResult status) mutable {
                                                            XmppNoteResult output;
                                                            if (!status.ok) {
                                                                static_cast<XmppStatusResult &>(output)
                                                                    = std::move(status);
                                                                callback(std::move(output));
                                                                return;
                                                            }
                                                            output.note = std::move(note);
                                                            output.ok   = true;
                                                            callback(std::move(output));
                                                        });
                                });
        });
}

void IrisXmppBackend::saveNoteAsync(XmppRemoteNote note, NoteCallback callback)
{
    const auto generation = generation_;
    ensureReadyAsync([this, generation, note = std::move(note),
                      callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            XmppNoteResult output;
            static_cast<XmppStatusResult &>(output) = std::move(ready);
            callback(std::move(output));
            return;
        }
        if (note.id.isEmpty()) {
            note.id = newUuid();
            publishNoteAsync(std::move(note), generation, std::move(callback));
            return;
        }

        const auto noteId = note.id;
        requestIndexAsync(noteId, generation,
                          [this, generation, note = std::move(note),
                           callback = std::move(callback)](XmppNoteResult serverIndex) mutable {
                              if (!serverIndex.ok) {
                                  callback(std::move(serverIndex));
                                  return;
                              }
                              if (serverIndex.note.revision != note.revision) {
                                  const auto localContentRevision
                                      = note.contentRevision.isEmpty() ? note.revision : note.contentRevision;
                                  const auto serverContentRevision = serverIndex.note.contentRevision.isEmpty()
                                      ? serverIndex.note.revision
                                      : serverIndex.note.contentRevision;
                                  const bool ownIndexOnlyUpdate    = serverIndex.note.originId == config_.originId
                                      && serverIndex.note.parentRevision == note.revision
                                      && serverContentRevision == localContentRevision;
                                  if (!ownIndexOnlyUpdate) {
                                      requestNoteAsync(note.id, generation,
                                                       [callback = std::move(callback)](XmppNoteResult server) mutable {
                                                           if (!server.ok) {
                                                               callback(std::move(server));
                                                               return;
                                                           }
                                                           XmppNoteResult conflict;
                                                           conflict.conflict         = true;
                                                           conflict.remoteOnConflict = std::move(server.note);
                                                           conflict.error            = QStringLiteral(
                                                               "The note was modified on another XMPP resource; the "
                                                               "local version was not published");
                                                           callback(std::move(conflict));
                                                       });
                                      return;
                                  }
                                  note.revision        = serverIndex.note.revision;
                                  note.contentRevision = serverContentRevision;
                              }
                              publishNoteAsync(std::move(note), generation, std::move(callback));
                          });
    });
}

void IrisXmppBackend::updateNoteIndexAsync(XmppRemoteNote note, NoteCallback callback)
{
    const auto generation = generation_;
    ensureReadyAsync([this, generation, note = std::move(note),
                      callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            XmppNoteResult output;
            static_cast<XmppStatusResult &>(output) = std::move(ready);
            callback(std::move(output));
            return;
        }
        if (note.id.isEmpty()) {
            XmppNoteResult output;
            output.error = QStringLiteral("A saved XMPP note ID is required for an index update");
            callback(std::move(output));
            return;
        }
        const auto noteId = note.id;
        requestIndexAsync(
            noteId, generation,
            [this, generation, note = std::move(note), callback = std::move(callback)](XmppNoteResult server) mutable {
                if (!server.ok) {
                    callback(std::move(server));
                    return;
                }
                if (server.note.revision != note.revision) {
                    XmppNoteResult conflict;
                    conflict.conflict         = true;
                    conflict.remoteOnConflict = std::move(server.note);
                    conflict.error            = QStringLiteral(
                        "The note was modified on another XMPP resource; the metadata update was not published");
                    callback(std::move(conflict));
                    return;
                }
                auto updated = makeIndexUpdate(std::move(server.note), note, newUuid(), config_.originId);
                auto payload = XmppNoteCodec::encodeIndex(updated, config_.masterKey, config_.indexNodeName());
                if (!payload) {
                    XmppNoteResult output;
                    output.error = payload.error.message;
                    callback(std::move(output));
                    return;
                }
                publishPayloadAsync(
                    config_.indexNodeName(), std::move(payload.value),
                    [updated = std::move(updated), callback = std::move(callback)](XmppStatusResult status) mutable {
                        XmppNoteResult output;
                        if (!status.ok) {
                            static_cast<XmppStatusResult &>(output) = std::move(status);
                        } else {
                            output.note = std::move(updated);
                            output.ok   = true;
                        }
                        callback(std::move(output));
                    });
            });
    });
}

void IrisXmppBackend::reconcilePublishedMediaAfterList(const XmppListResult &result)
{
    if (!result.ok || result.partial || result.foreignKeyNotes || !jinglePublicationProvider_)
        return;
    // Confirm each owner independently, rather than treating an omission
    // in an index or cache listing as deletion.
    QHash<QString, QString> revisions;
    for (const auto &note : result.notes)
        revisions.insert(note.id, note.contentRevision);
    for (const auto &id : jinglePublicationProvider_->publishedNoteIds()) {
        const auto offers = jinglePublicationProvider_->publicationRevisions(id);
        if (!revisions.contains(id) || std::any_of(offers.cbegin(), offers.cend(), [&](const QString &revision) {
                return revision != revisions.value(id);
            }))
            reconcilePublishedMediaAsync(id);
    }
}

void IrisXmppBackend::reconcilePublishedMediaAsync(const QString &noteId)
{
    if (!connected_ || !prepared_ || !client_ || !jinglePublicationProvider_)
        return;
    if (publishingMediaNotes_.contains(noteId) || reconcilingMediaNotes_.contains(noteId)) {
        pendingMediaReconciliations_.insert(noteId);
        return;
    }
    pendingMediaReconciliations_.remove(noteId);
    const auto snapshot = jinglePublicationProvider_->publicationRevisions(noteId);
    if (snapshot.isEmpty())
        return;
    reconcilingMediaNotes_.insert(noteId);
    const auto generation = generation_;
    auto reconcile = [this, generation, noteId, snapshot](XmppNoteResult result, bool absent) {
        if (generation != generation_ || !jinglePublicationProvider_)
            return;
        reconcilingMediaNotes_.remove(noteId);
        if (publishingMediaNotes_.contains(noteId)) {
            pendingMediaReconciliations_.insert(noteId);
            return;
        }
        if (pendingMediaReconciliations_.remove(noteId)) {
            reconcilePublishedMediaAsync(noteId);
            return;
        }
        if (!result.ok && !absent)
            return;
        if (absent) {
            result.note.id = noteId;
            result.note.contentPresent = true;
        }
        const auto ids = jinglePublicationProvider_->obsoletePublicationIds(result.note, snapshot);
        retractMediaPublicationsAsync(ids, [noteId](XmppStatusResult status) {
            if (!status.ok)
                qCWarning(lcIrisXmpp).noquote() << "Could not reconcile Jingle media offers for note" << noteId
                                               << ':' << status.error;
        });
    };
    requestNoteAsync(noteId, generation, [this, generation, noteId, reconcile](XmppNoteResult note) mutable {
        if (generation != generation_)
            return;
        if (note.ok || !note.notFound) {
            reconcile(std::move(note), false);
            return;
        }
        // The complete-note reader already requests the index. Only a
        // not-found result needs a separate index check: a missing body
        // alone is not proof of a deleted note.
        requestIndexAsync(noteId, generation, [reconcile](XmppNoteResult index) mutable {
            const bool absent = !index.ok && index.notFound;
            // An index-only response cannot establish attachment ownership.
            index.ok = false;
            reconcile(std::move(index), absent);
        });
    });
}

void IrisXmppBackend::retractPublishedMediaForNoteAsync(QString noteId, StatusCallback callback)
{
    retractMediaPublicationsAsync(jinglePublicationProvider_
                                     ? jinglePublicationProvider_->publicationIdsForNote(noteId) : QStringList(),
                                 std::move(callback));
}

void IrisXmppBackend::retractMediaPublicationsAsync(QStringList publicationIds, StatusCallback callback)
{
    if (!jinglePublicationProvider_ || publicationIds.isEmpty()) {
        callback({ true });
        return;
    }

    if (!jinglePublicationProvider_->beginRetraction(publicationIds)) {
        callback(mediaFailure(QStringLiteral("Jingle media retraction is already in progress"),
                              XmppErrorKind::Transient));
        return;
    }

    struct State {
        IrisXmppBackend *backend = nullptr;
        QStringList      publicationIds;
        qsizetype        index      = 0;
        quint64          generation = 0;
        StatusCallback   callback;
    };
    auto state            = std::make_shared<State>();
    state->backend        = this;
    state->publicationIds = std::move(publicationIds);
    state->generation     = generation_;
    state->callback = [this, generation = generation_, ids = state->publicationIds,
                       callback = std::move(callback)](XmppStatusResult result) mutable {
        if (generation == generation_ && jinglePublicationProvider_)
            jinglePublicationProvider_->endRetraction(ids);
        callback(std::move(result));
    };

    auto                                       next     = std::make_shared<std::function<void()>>();
    const std::weak_ptr<std::function<void()>> weakNext = next;
    *next                                               = [state, weakNext]() mutable {
        const auto next = weakNext.lock();
        if (!next)
            return;
        auto *backend = state->backend;
        if (state->generation != backend->generation_ || !backend->client_ || !backend->jinglePublicationProvider_) {
            state->callback(backend->cancelledResult());
            return;
        }
        if (state->index >= state->publicationIds.size()) {
            state->callback({ true });
            return;
        }

        const auto publicationId = state->publicationIds.at(state->index++);
        const auto itemId = backend->jinglePublicationProvider_->publicationItemId(publicationId);
        if (itemId.isEmpty()) {
            (*next)();
            return;
        }
        auto      *jingleManager = backend->client_->jingleManager();
        auto      *manager       = jingleManager ? jingleManager->publicationManager() : nullptr;
        auto      *task          = manager ? manager->retractSession(publicationId, true) : nullptr;
        const auto completed = [state, next, publicationId](XmppStatusResult status) {
            auto *backend = state->backend;
            if (state->generation != backend->generation_ || !backend->jinglePublicationProvider_) {
                state->callback(backend->cancelledResult());
                return;
            }
            if (!status.ok) {
                state->callback(std::move(status));
                return;
            }
            if (!backend->jinglePublicationProvider_->removePublication(publicationId)) {
                state->callback(mediaFailure(QStringLiteral("Could not update the Jingle capability store"),
                                             XmppErrorKind::Security));
                return;
            }
            (*next)();
        };
        if (!task) {
            // A restored local capability need not have an active registry
            // entry. Retract its durable PubSub item directly in that case.
            backend->retractItemAsync(backend->config_.jinglePubNodeName(), itemId, completed);
            return;
        }
        runIrisTask(task, backend, backend->config_.timeoutMs,
                    [backend, completed](XMPP::PubSubRetractTask *task) mutable {
                        if (task && (task->success() || isItemNotFound(task)))
                            completed({ true });
                        else
                            completed(backend->taskFailure(task, QStringLiteral("Could not retract the Jingle media offer")));
                    });
    };
    (*next)();
}

void IrisXmppBackend::deleteNoteAsync(QString id, StatusCallback callback)
{
    ensureReadyAsync([this, id = std::move(id), callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            callback(std::move(ready));
            return;
        }
        const auto noteId = id;
        retractItemAsync(config_.indexNodeName(), noteId,
                         [this, id = std::move(id), callback = std::move(callback)](XmppStatusResult status) mutable {
                             if (!status.ok) {
                                 callback(std::move(status));
                                 return;
                             }
                             retractItemAsync(config_.contentNodeName(), id,
                                              [this, id = std::move(id),
                                               callback = std::move(callback)](XmppStatusResult status) mutable {
                                                  if (!status.ok) {
                                                      callback(std::move(status));
                                                      return;
                                                  }
                                                  retractPublishedMediaForNoteAsync(std::move(id), std::move(callback));
                                              });
                         });
    });
}

XmppDeviceInfo IrisXmppBackend::ownOmemoDevice() const
{
    if (!omemo_ || !omemo_->isReady())
        return {};
    return { omemo_->ownDeviceLabel(), omemo_->ownDeviceId(), omemo_->ownIdentityKey(), XmppTrustLevel::Authenticated };
}

void IrisXmppBackend::refreshOwnOmemoFingerprintsAsync(std::function<void(QSet<quint32>, XmppStatusResult)> callback)
{
    runEncryptionJob(
        omemo_->refreshDevices(bareJid(config_), XMPP::OmemoProtocol::Omemo2, false), this,
        [this, callback = std::move(callback)](XMPP::EncryptionJob *listJob) mutable {
            if (!listJob || !listJob->success()) {
                callback({}, encryptionFailure(listJob, QStringLiteral("Could not refresh own OMEMO devices")));
                return;
            }

            QList<quint32> deviceIds;
            const auto     ownId = omemo_->ownDeviceId();
            for (const auto &device : omemo_->devices(bareJid(config_))) {
                if (device.protocol == XMPP::OmemoProtocol::Omemo2 && device.active && device.id != ownId)
                    deviceIds.append(device.id);
            }

            auto                                       failed   = std::make_shared<QSet<quint32>>();
            auto                                       offset   = std::make_shared<int>(0);
            auto                                       next     = std::make_shared<std::function<void()>>();
            const std::weak_ptr<std::function<void()>> weakNext = next;
            *next = [this, deviceIds = std::move(deviceIds), failed, offset, weakNext,
                     callback = std::move(callback)]() mutable {
                if (*offset >= deviceIds.size()) {
                    callback(std::move(*failed), { true });
                    return;
                }
                const auto deviceId = deviceIds.at((*offset)++);
                const auto next     = weakNext.lock();
                if (!next) {
                    callback(std::move(*failed), cancelledResult());
                    return;
                }
                runEncryptionJob(omemo_->refreshBundle(bareJid(config_), deviceId, XMPP::OmemoProtocol::Omemo2, false),
                                 this, [deviceId, failed, next](XMPP::EncryptionJob *bundleJob) mutable {
                                     if (!bundleJob || !bundleJob->success())
                                         failed->insert(deviceId);
                                     (*next)();
                                 });
            };
            (*next)();
        });
}

void IrisXmppBackend::ownOmemoDevicesAsync(DevicesCallback callback)
{
    ensureOmemoReadyAsync([this, callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            callback({}, ready.error);
            return;
        }
        refreshOwnOmemoFingerprintsAsync([this, callback = std::move(callback)](QSet<quint32>    failedBundles,
                                                                                XmppStatusResult status) mutable {
            if (!status.ok) {
                callback({}, status.error);
                return;
            }
            const auto            ownId  = omemo_->ownDeviceId();
            const auto            ownKey = omemo_->ownIdentityKey();
            QList<XmppDeviceInfo> output;
            for (const auto &device : omemo_->devices(bareJid(config_))) {
                if (device.protocol != XMPP::OmemoProtocol::Omemo2 || !device.active || device.id == ownId)
                    continue;
                const auto key = failedBundles.contains(device.id) ? QByteArray {} : device.identityKey;
                if (!key.isEmpty() && key == ownKey)
                    continue;
                const auto label = device.label.isEmpty() ? QStringLiteral("Unnamed device") : device.label;
                output.append({ label, device.id, key,
                                key.isEmpty() ? XmppTrustLevel::Undecided : toBackendTrust(device.trust) });
            }
            const auto warning = failedBundles.isEmpty()
                ? QString {}
                : QStringLiteral("Could not obtain the OMEMO fingerprint for %1 device(s)").arg(failedBundles.size());
            callback(std::move(output), warning);
        });
    });
}

void IrisXmppBackend::ownOmemoBundleValidAsync(StatusCallback callback)
{
    ensureOmemoReadyAsync([this, callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            callback(std::move(ready));
            return;
        }
        const auto ownId = omemo_->ownDeviceId();
        if (!ownId || omemo_->ownIdentityKey().isEmpty()) {
            callback({ false,
                       false,
                       false,
                       QStringLiteral("The local OMEMO device is not initialized"),
                       {},
                       XmppErrorKind::Security });
            return;
        }
        runEncryptionJob(
            omemo_->refreshDevices(bareJid(config_), XMPP::OmemoProtocol::Omemo2, false), this,
            [this, ownId, callback = std::move(callback)](XMPP::EncryptionJob *listJob) mutable {
                if (!listJob || !listJob->success()) {
                    callback(encryptionFailure(listJob,
                                               QStringLiteral("Could not refresh the published OMEMO device list")));
                    return;
                }
                const auto listed    = omemo_->devices(bareJid(config_));
                const bool announced = std::any_of(listed.cbegin(), listed.cend(), [ownId](const auto &device) {
                    return device.id == ownId && device.protocol == XMPP::OmemoProtocol::Omemo2 && device.active;
                });
                if (!announced) {
                    callback({ false,
                               false,
                               false,
                               QStringLiteral("The local OMEMO device is missing from the published device list"),
                               {},
                               XmppErrorKind::Security });
                    return;
                }
                runEncryptionJob(
                    omemo_->refreshBundle(bareJid(config_), ownId, XMPP::OmemoProtocol::Omemo2, false), this,
                    [this, ownId, callback = std::move(callback)](XMPP::EncryptionJob *bundleJob) mutable {
                        if (!bundleJob || !bundleJob->success()) {
                            callback(encryptionFailure(
                                bundleJob, QStringLiteral("The published OMEMO bundle is missing or invalid")));
                            return;
                        }
                        const auto devices = omemo_->devices(bareJid(config_));
                        const auto it
                            = std::find_if(devices.cbegin(), devices.cend(), [this, ownId](const auto &device) {
                                  return device.id == ownId && device.protocol == XMPP::OmemoProtocol::Omemo2
                                      && device.active && device.identityKey == omemo_->ownIdentityKey();
                              });
                        callback(it == devices.cend()
                                     ? XmppStatusResult { false,
                                                          false,
                                                          false,
                                                          QStringLiteral(
                                                              "The published OMEMO bundle does not match this device"),
                                                          {},
                                                          XmppErrorKind::Security }
                                     : XmppStatusResult { true });
                    });
            });
    });
}

void IrisXmppBackend::repairOwnOmemoDeviceAsync(StatusCallback callback)
{
    ensureOmemoReadyAsync([this, callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            callback(std::move(ready));
            return;
        }
        runEncryptionJob(
            omemo_->sanitizeOwnPep(), this, [callback = std::move(callback)](XMPP::EncryptionJob *job) mutable {
                callback(job && job->success()
                             ? XmppStatusResult { true }
                             : encryptionFailure(job, QStringLiteral("Could not repair the OMEMO publication")));
            });
    });
}

void IrisXmppBackend::removeOwnOmemoDeviceAsync(quint32 deviceId, StatusCallback callback)
{
    ensureOmemoReadyAsync([this, deviceId, callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            callback(std::move(ready));
            return;
        }
        if (deviceId == omemo_->ownDeviceId()) {
            callback({ false,
                       false,
                       false,
                       QStringLiteral("The active OMEMO device cannot retire itself"),
                       {},
                       XmppErrorKind::Configuration });
            return;
        }
        runEncryptionJob(omemo_->retireOwnDevice(deviceId, XMPP::OmemoProtocol::Omemo2), this,
                         [callback = std::move(callback)](XMPP::EncryptionJob *job) mutable {
                             callback(
                                 job && job->success()
                                     ? XmppStatusResult { true }
                                     : encryptionFailure(job, QStringLiteral("Could not remove the OMEMO device")));
                         });
    });
}

void IrisXmppBackend::trustOwnOmemoDeviceAsync(QByteArray keyId, StatusCallback callback)
{
    if (keyId.isEmpty()) {
        callback({ false, false, false, QStringLiteral("No OMEMO device was selected"), {}, XmppErrorKind::Security });
        return;
    }
    trustOwnOmemoDevicesAsync({ std::move(keyId) }, std::move(callback));
}

void IrisXmppBackend::trustOwnOmemoDevicesAsync(QList<QByteArray> keyIds, StatusCallback callback)
{
    ensureOmemoReadyAsync([this, keyIds = std::move(keyIds),
                           callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            callback(std::move(ready));
            return;
        }
        refreshOwnOmemoFingerprintsAsync([this, keyIds = std::move(keyIds), callback = std::move(callback)](
                                             QSet<quint32> failedBundles, XmppStatusResult status) mutable {
            if (!status.ok) {
                callback(std::move(status));
                return;
            }
            QSet<QByteArray> ownKeys;
            const auto       ownId  = omemo_->ownDeviceId();
            const auto       ownKey = omemo_->ownIdentityKey();
            for (const auto &device : omemo_->devices(bareJid(config_))) {
                if (device.protocol == XMPP::OmemoProtocol::Omemo2 && device.active && device.id != ownId
                    && !failedBundles.contains(device.id) && !device.identityKey.isEmpty()
                    && device.identityKey != ownKey) {
                    ownKeys.insert(device.identityKey);
                }
            }
            for (const auto &keyId : keyIds) {
                if (!ownKeys.contains(keyId)) {
                    const auto error = failedBundles.isEmpty()
                        ? QStringLiteral("The OMEMO key does not belong to an own device")
                        : QStringLiteral("Could not verify every own OMEMO device because %1 bundle(s) are unavailable")
                              .arg(failedBundles.size());
                    callback({ false, false, false, error, {}, XmppErrorKind::Security });
                    return;
                }
            }
            for (const auto &keyId : keyIds) {
                if (!omemo_->setTrustLevel(bareJid(config_), keyId, XMPP::EncryptionTrustLevel::ManuallyTrusted)) {
                    callback({ false,
                               false,
                               false,
                               QStringLiteral("Could not persist OMEMO trust"),
                               {},
                               XmppErrorKind::Security });
                    return;
                }
            }
            callback({ true });
        });
    });
}

void IrisXmppBackend::onlinePrivateNotesResourcesAsync(std::function<void(QStringList, QString)> callback)
{
    if (!client_) {
        callback({}, QStringLiteral("XMPP resource discovery is unavailable"));
        return;
    }

    QStringList candidates;
    const auto  ownResource = client_->resource();
    for (const auto &resource : client_->resourceList()) {
        if (!resource.name().isEmpty() && resource.name() != ownResource)
            candidates.append(resource.name());
    }
    candidates.removeDuplicates();
    std::sort(candidates.begin(), candidates.end());
    qInfo().noquote() << "Iris key-sync resource discovery: own=" << ownResource << "tracked-online-resources="
                      << (candidates.isEmpty() ? QStringLiteral("(none)") : candidates.join(QStringLiteral(", ")));

    auto                                       output   = std::make_shared<QStringList>();
    auto                                       failures = std::make_shared<QStringList>();
    auto                                       offset   = std::make_shared<int>(0);
    auto                                       next     = std::make_shared<std::function<void()>>();
    const std::weak_ptr<std::function<void()>> weakNext = next;
    *next = [this, candidates = std::move(candidates), output, failures, offset, weakNext,
             callback = std::move(callback)]() mutable {
        if (*offset >= candidates.size()) {
            callback(std::move(*output), failures->join(QLatin1Char('\n')));
            return;
        }
        const auto name = candidates.at((*offset)++);
        const auto full = bareJid(config_).withResource(name);
        auto      *task = new XMPP::DiscoInfoTask(client_->rootTask());
        task->get(full);
        const auto next = weakNext.lock();
        if (!next) {
            callback(std::move(*output), QStringLiteral("XMPP resource discovery was cancelled"));
            return;
        }
        runIrisTask(
            task, this, config_.timeoutMs, [full, name, output, failures, next](XMPP::DiscoInfoTask *task) mutable {
                if (!task || !task->success()) {
                    qInfo().noquote() << "Iris key-sync resource discovery failed:" << full.full()
                                      << firstTaskError(task);
                    failures->append(QStringLiteral("%1: %2").arg(full.full(), firstTaskError(task)));
                } else if (task->item().features().test(IrisKeySyncTask::feature)) {
                    qInfo().noquote() << "Iris key-sync resource supports key transfer:" << full.full();
                    output->append(name);
                } else {
                    qInfo().noquote() << "Iris key-sync resource does not advertise key transfer:" << full.full();
                }
                (*next)();
            });
    };
    (*next)();
}

void IrisXmppBackend::requestStorageKeyFromResourceAsync(QString fullJid, AuditCallback callback)
{
    const auto target = XMPP::Jid(fullJid);
    if (!target.isValid() || target.resource().isEmpty()) {
        XmppKeyAuditResult output;
        output.error = QStringLiteral("Invalid full JID for key recovery");
        callback(std::move(output));
        return;
    }

    const auto trustId   = newUuid();
    auto      *trustTask = new IrisKeySyncRequestTask(client_->rootTask());
    trustTask->request(target, IrisKeySyncRequestTask::RequestType::TrustBootstrap, trustId, omemo_->ownIdentityKey());
    runIrisTask(
        trustTask, this, config_.timeoutMs,
        [this, target, callback = std::move(callback)](IrisKeySyncRequestTask *trustTask) mutable {
            if (!trustTask || !trustTask->success() || !trustTask->trustApproved()) {
                XmppKeyAuditResult output;
                output.error     = QStringLiteral("%1: OMEMO trust bootstrap failed: %2")
                                       .arg(target.full(), firstTaskError(trustTask));
                output.errorKind = XmppErrorKind::Security;
                callback(std::move(output));
                return;
            }

            const auto requestId = newUuid();
            auto      *request   = new IrisKeySyncRequestTask(client_->rootTask());
            request->request(target, IrisKeySyncRequestTask::RequestType::StorageKey, requestId);
            runIrisTask(
                request, this, config_.timeoutMs,
                [this, target, callback = std::move(callback)](IrisKeySyncRequestTask *request) mutable {
                    XmppKeyAuditResult output;
                    if (!request || !request->success()) {
                        output.error     = QStringLiteral("%1: %2").arg(target.full(), firstTaskError(request));
                        output.errorKind = XmppErrorKind::Security;
                        callback(std::move(output));
                        return;
                    }
                    if (!omemo_
                        || !trustedForRecovery(omemo_->trustLevel(bareJid(config_), request->responseSenderKey()))) {
                        output.error = QStringLiteral("%1: the storage-key response has an untrusted OMEMO identity")
                                           .arg(target.full());
                        output.errorKind = XmppErrorKind::Security;
                        callback(std::move(output));
                        return;
                    }
                    auto key
                        = SecureEnvelope::decodeRecoveryKey(request->recoveryKey(), KeyDerivationProfile::PrivateNotes);
                    if (!key) {
                        output.error     = QStringLiteral("%1: invalid storage key response").arg(target.full());
                        output.errorKind = XmppErrorKind::Security;
                        callback(std::move(output));
                        return;
                    }
                    output.candidates.append({ target.full(), key.value,
                                               SecureEnvelope::keyId(key.value, KeyDerivationProfile::PrivateNotes), 0,
                                               false });
                    output.ok = true;
                    callback(std::move(output));
                });
        });
}

void IrisXmppBackend::onlineResourcesAsync(ResourcesCallback callback)
{
    onlinePrivateNotesResourcesAsync(std::move(callback));
}

void IrisXmppBackend::auditStorageKeysAsync(AuditCallback callback, XmppProgressCallback progress,
                                            std::optional<QStringList> onlyResources)
{
    if (progress)
        progress({ tr("Preparing OMEMO key discovery…") });
    ensureOmemoReadyAsync([this, callback = std::move(callback), progress,
                           onlyResources = std::move(onlyResources)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            XmppKeyAuditResult output;
            static_cast<XmppStatusResult &>(output) = std::move(ready);
            callback(std::move(output));
            return;
        }

        auto output = std::make_shared<XmppKeyAuditResult>();
        if (config_.masterKey.size() == SecureEnvelope::MasterKeySize) {
            output->candidates.append({ client_->resource(), config_.masterKey,
                                        SecureEnvelope::keyId(config_.masterKey, KeyDerivationProfile::PrivateNotes), 0,
                                        true });
        }
        if (omemoStorage_)
            omemoStorage_->resetSessions();

        if (progress)
            progress({ tr("Discovering online AnyKeep devices…") });
        onlinePrivateNotesResourcesAsync([this, output, callback = std::move(callback), progress,
                                          onlyResources = std::move(onlyResources)](QStringList resources,
                                                                                    QString discoveryError) mutable {
            output->onlineResources = resources;
            if (onlyResources) {
                QStringList selected;
                for (const auto &name : std::as_const(resources)) {
                    if (onlyResources->contains(name))
                        selected.append(name);
                }
                resources = std::move(selected);
            }
            auto errors = std::make_shared<QStringList>();
            if (!discoveryError.isEmpty())
                errors->append(discoveryError);
            auto                                       index            = std::make_shared<int>(0);
            auto                                       nextResource     = std::make_shared<std::function<void()>>();
            const std::weak_ptr<std::function<void()>> weakNextResource = nextResource;
            *nextResource = [this, resources = std::move(resources), output, errors, index, weakNextResource,
                             callback = std::move(callback), progress]() mutable {
                if (*index >= resources.size()) {
                    if (progress)
                        progress({ tr("Retrieving the note index for key verification…") });
                    listNodeItemIdsAsync(
                        config_.indexNodeName(),
                        [this, output, errors, callback = std::move(callback),
                         progress](QStringList ids, XmppStatusResult status) mutable {
                            if (!status.ok) {
                                static_cast<XmppStatusResult &>(*output) = std::move(status);
                                callback(std::move(*output));
                                return;
                            }
                            output->totalIndexItems = ids.size();
                            if (progress)
                                progress({ tr("Verifying keys for %1 notes…").arg(ids.size()), 0, int(ids.size()) });
                            auto offset    = std::make_shared<int>(0);
                            auto countNext = std::make_shared<std::function<void()>>();
                            const std::weak_ptr<std::function<void()>> weakCountNext = countNext;
                            *countNext = [this, ids = std::move(ids), output, errors, offset, weakCountNext,
                                          callback = std::move(callback), progress]() mutable {
                                if (*offset >= ids.size()) {
                                    output->ok = true;
                                    if (!errors->isEmpty())
                                        output->error = QStringLiteral("Some private-note resources failed:\n%1")
                                                            .arg(errors->join(QLatin1Char('\n')));
                                    callback(std::move(*output));
                                    return;
                                }
                                const auto batch = ids.mid(*offset, BatchSize);
                                *offset += batch.size();
                                auto      *items     = pubSub_->items(bareJid(config_), config_.indexNodeName(), batch);
                                const auto countNext = weakCountNext.lock();
                                if (!countNext) {
                                    static_cast<XmppStatusResult &>(*output) = cancelledResult();
                                    callback(std::move(*output));
                                    return;
                                }
                                runIrisTask(items, this, config_.timeoutMs,
                                            [this, output, errors, countNext, callback, progress,
                                             offset](XMPP::PubSubItemsTask *task) mutable {
                                                if (!task || !task->success()) {
                                                    static_cast<XmppStatusResult &>(*output) = taskFailure(
                                                        task, QStringLiteral("Could not audit the private-note index"));
                                                    callback(std::move(*output));
                                                    return;
                                                }
                                                for (const auto &item : task->items()) {
                                                    const auto parsed = parsePubSubItem(item);
                                                    if (!parsed.valid)
                                                        continue;
                                                    const auto keyId     = parsed.payload.keyId;
                                                    auto       candidate = std::find_if(
                                                        output->candidates.begin(), output->candidates.end(),
                                                        [&keyId](const auto &entry) { return entry.keyId == keyId; });
                                                    if (candidate == output->candidates.end())
                                                        output->candidates.append({ {}, {}, keyId, 1, false });
                                                    else
                                                        ++candidate->indexItemCount;
                                                }
                                                if (progress)
                                                    progress({ tr("Verified note keys: %1 of %2")
                                                                   .arg(*offset)
                                                                   .arg(output->totalIndexItems),
                                                               *offset, output->totalIndexItems });
                                                (*countNext)();
                                            });
                            };
                            (*countNext)();
                        });
                    return;
                }

                const auto resource = resources.at((*index)++);
                if (progress)
                    progress(
                        { tr("Requesting a storage key from device %1 of %2…").arg(*index).arg(resources.size()) });
                const auto full         = bareJid(config_).withResource(resource).full();
                const auto nextResource = weakNextResource.lock();
                if (!nextResource) {
                    static_cast<XmppStatusResult &>(*output) = cancelledResult();
                    callback(std::move(*output));
                    return;
                }
                requestStorageKeyFromResourceAsync(
                    full,
                    [this, output, errors, nextResource, full, progress, resourceNumber = *index,
                     resourceCount = resources.size()](XmppKeyAuditResult remote) mutable {
                        if (remote.ok && !remote.candidates.isEmpty()) {
                            const auto candidate = remote.candidates.constFirst();
                            auto       existing  = std::find_if(
                                output->candidates.begin(), output->candidates.end(),
                                [&candidate](const auto &entry) { return entry.keyId == candidate.keyId; });
                            if (existing == output->candidates.end()) {
                                output->candidates.append(candidate);
                            } else if (!existing->resource.split(QStringLiteral(", ")).contains(full)) {
                                if (!existing->resource.isEmpty())
                                    existing->resource += QStringLiteral(", ");
                                existing->resource += full;
                            }
                        } else if (!remote.error.isEmpty()) {
                            errors->append(remote.error);
                        }
                        if (progress)
                            progress({ (remote.ok && !remote.candidates.isEmpty()
                                            ? tr("Received a key from device %1 of %2")
                                            : tr("Device %1 of %2 did not provide a key"))
                                           .arg(resourceNumber)
                                           .arg(resourceCount) });
                        (*nextResource)();
                    });
            };
            (*nextResource)();
        });
    });
}

void IrisXmppBackend::scanNodeForObsoleteItemsAsync(QString nodeName, XmppEncryptedPayload::Kind kind,
                                                    CleanupCallback callback)
{
    const auto queriedNode = nodeName;
    listNodeItemIdsAsync(
        queriedNode,
        [this, nodeName = std::move(nodeName), kind, callback = std::move(callback)](QStringList      ids,
                                                                                     XmppStatusResult status) mutable {
            auto output = std::make_shared<XmppCleanupResult>();
            if (!status.ok) {
                static_cast<XmppStatusResult &>(*output) = std::move(status);
                callback(std::move(*output));
                return;
            }
            auto                                       offset   = std::make_shared<int>(0);
            auto                                       next     = std::make_shared<std::function<void()>>();
            const std::weak_ptr<std::function<void()>> weakNext = next;
            *next = [this, nodeName, kind, ids = std::move(ids), output, offset, weakNext,
                     callback = std::move(callback)]() mutable {
                if (*offset >= ids.size()) {
                    output->ok = true;
                    callback(std::move(*output));
                    return;
                }
                const auto batch = ids.mid(*offset, BatchSize);
                *offset += batch.size();
                auto      *items = pubSub_->items(bareJid(config_), nodeName, batch);
                const auto next  = weakNext.lock();
                if (!next) {
                    static_cast<XmppStatusResult &>(*output) = cancelledResult();
                    callback(std::move(*output));
                    return;
                }
                runIrisTask(items, this, config_.timeoutMs,
                            [this, nodeName, kind, output, next, callback](XMPP::PubSubItemsTask *task) mutable {
                                if (!task || !task->success()) {
                                    static_cast<XmppStatusResult &>(*output)
                                        = taskFailure(task, QStringLiteral("Could not scan private-note PubSub items"));
                                    callback(std::move(*output));
                                    return;
                                }
                                for (const auto &item : task->items()) {
                                    const auto parsed   = parsePubSubItem(item);
                                    bool       obsolete = false;
                                    if (!parsed.valid) {
                                        obsolete = parsed.failure == XmppPayloadParseFailure::ObsoleteFormat
                                            || parsed.failure == XmppPayloadParseFailure::Malformed;
                                        if (!obsolete)
                                            ++output->protectedUnreadableItems;
                                    } else {
                                        const auto error = XmppNoteCodec::validatePayload(parsed.payload, kind,
                                                                                          config_.masterKey, nodeName);
                                        if (!error)
                                            ++output->validItems;
                                        else if (error.code == CryptoError::Corrupt)
                                            obsolete = true;
                                        else
                                            ++output->protectedUnreadableItems;
                                    }
                                    if (obsolete) {
                                        if (kind == XmppEncryptedPayload::Index)
                                            output->obsoleteIndexItemIds.append(item.id());
                                        else
                                            output->obsoleteContentItemIds.append(item.id());
                                    }
                                }
                                (*next)();
                            });
            };
            (*next)();
        });
}

void IrisXmppBackend::scanObsoleteItemsAsync(CleanupCallback callback)
{
    ensureReadyAsync([this, callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            XmppCleanupResult output;
            static_cast<XmppStatusResult &>(output) = std::move(ready);
            callback(std::move(output));
            return;
        }
        scanNodeForObsoleteItemsAsync(
            config_.indexNodeName(), XmppEncryptedPayload::Index,
            [this, callback = std::move(callback)](XmppCleanupResult index) mutable {
                if (!index.ok) {
                    callback(std::move(index));
                    return;
                }
                scanNodeForObsoleteItemsAsync(
                    config_.contentNodeName(), XmppEncryptedPayload::Content,
                    [index = std::move(index), callback = std::move(callback)](XmppCleanupResult content) mutable {
                        if (!content.ok) {
                            callback(std::move(content));
                            return;
                        }
                        XmppCleanupResult output;
                        output.ok                     = true;
                        output.obsoleteIndexItemIds   = std::move(index.obsoleteIndexItemIds);
                        output.obsoleteContentItemIds = std::move(content.obsoleteContentItemIds);
                        output.protectedUnreadableItems
                            = index.protectedUnreadableItems + content.protectedUnreadableItems;
                        output.validItems = index.validItems + content.validItems;
                        callback(std::move(output));
                    });
            });
    });
}

void IrisXmppBackend::deleteObsoleteItemsAsync(QStringList indexItemIds, QStringList contentItemIds,
                                               CleanupCallback callback)
{
    ensureReadyAsync([this, indexItemIds = std::move(indexItemIds), contentItemIds = std::move(contentItemIds),
                      callback = std::move(callback)](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            XmppCleanupResult output;
            static_cast<XmppStatusResult &>(output) = std::move(ready);
            callback(std::move(output));
            return;
        }
        struct Candidate {
            QString                    node;
            QString                    id;
            XmppEncryptedPayload::Kind kind;
        };
        auto candidates = std::make_shared<QList<Candidate>>();
        for (const auto &id : indexItemIds)
            candidates->append({ config_.indexNodeName(), id, XmppEncryptedPayload::Index });
        for (const auto &id : contentItemIds)
            candidates->append({ config_.contentNodeName(), id, XmppEncryptedPayload::Content });

        auto                                       output   = std::make_shared<XmppCleanupResult>();
        auto                                       offset   = std::make_shared<int>(0);
        auto                                       next     = std::make_shared<std::function<void()>>();
        const std::weak_ptr<std::function<void()>> weakNext = next;
        *next = [this, candidates, output, offset, weakNext, callback = std::move(callback)]() mutable {
            if (*offset >= candidates->size()) {
                output->ok = true;
                if (output->removedItems)
                    emit remoteNodeInvalidated();
                callback(std::move(*output));
                return;
            }
            const auto candidate = candidates->at((*offset)++);
            auto      *items     = pubSub_->items(bareJid(config_), candidate.node, { candidate.id });
            const auto next      = weakNext.lock();
            if (!next) {
                static_cast<XmppStatusResult &>(*output) = cancelledResult();
                callback(std::move(*output));
                return;
            }
            runIrisTask(items, this, config_.timeoutMs,
                        [this, candidate, output, next, callback](XMPP::PubSubItemsTask *task) mutable {
                            if (!task || !task->success()) {
                                if (isItemNotFound(task)) {
                                    (*next)();
                                    return;
                                }
                                static_cast<XmppStatusResult &>(*output) = taskFailure(
                                    task, QStringLiteral("Could not re-check the private-note PubSub item"));
                                callback(std::move(*output));
                                return;
                            }
                            if (task->items().isEmpty()) {
                                (*next)();
                                return;
                            }

                            const auto parsed    = parsePubSubItem(task->items().constFirst());
                            bool       removable = !parsed.valid && parsed.isObsoleteOrMalformed();
                            if (parsed.valid) {
                                const auto error = XmppNoteCodec::validatePayload(parsed.payload, candidate.kind,
                                                                                  config_.masterKey, candidate.node);
                                removable        = error.code == CryptoError::Corrupt;
                            }
                            if (!removable) {
                                ++output->protectedUnreadableItems;
                                (*next)();
                                return;
                            }
                            retractItemAsync(candidate.node, candidate.id,
                                             [output, next, callback](XmppStatusResult status) mutable {
                                                 if (!status.ok) {
                                                     static_cast<XmppStatusResult &>(*output) = std::move(status);
                                                     callback(std::move(*output));
                                                     return;
                                                 }
                                                 ++output->removedItems;
                                                 (*next)();
                                             });
                        });
        };
        (*next)();
    });
}

void IrisXmppBackend::rekeyStorageAsync(QList<QByteArray> keys, QByteArray canonicalKey, RekeyCallback callback,
                                        XmppProgressCallback progress)
{
    if (progress)
        progress({ tr("Connecting and preparing note synchronization…") });
    ensureReadyAsync([this, keys = std::move(keys), canonicalKey = std::move(canonicalKey),
                      callback = std::move(callback), progress](XmppStatusResult ready) mutable {
        if (!ready.ok) {
            XmppRekeyResult output;
            static_cast<XmppStatusResult &>(output) = std::move(ready);
            callback(std::move(output));
            return;
        }
        if (canonicalKey.size() != SecureEnvelope::MasterKeySize) {
            XmppRekeyResult output;
            output.error = QStringLiteral("The selected canonical XMPP storage key is invalid");
            callback(std::move(output));
            return;
        }
        auto keyring = std::make_shared<QHash<QByteArray, QByteArray>>();
        for (const auto &key : keys) {
            if (key.size() == SecureEnvelope::MasterKeySize)
                keyring->insert(SecureEnvelope::keyId(key, KeyDerivationProfile::PrivateNotes), key);
        }
        keyring->insert(SecureEnvelope::keyId(canonicalKey, KeyDerivationProfile::PrivateNotes), canonicalKey);

        if (progress)
            progress({ tr("Retrieving the note index…") });
        listNodeItemIdsAsync(
            config_.indexNodeName(),
            [this, canonicalKey = std::move(canonicalKey), keyring, callback = std::move(callback),
             progress](QStringList ids, XmppStatusResult status) mutable {
                auto output = std::make_shared<XmppRekeyResult>();
                if (!status.ok) {
                    static_cast<XmppStatusResult &>(*output) = std::move(status);
                    callback(std::move(*output));
                    return;
                }
                output->total = ids.size();
                if (progress)
                    progress({ tr("Found %1 notes to synchronize").arg(ids.size()), 0, int(ids.size()) });
                auto                                       offset   = std::make_shared<int>(0);
                auto                                       next     = std::make_shared<std::function<void()>>();
                const std::weak_ptr<std::function<void()>> weakNext = next;
                *next = [this, ids = std::move(ids), canonicalKey, keyring, output, offset, weakNext,
                         callback = std::move(callback), progress]() mutable {
                    if (*offset >= ids.size()) {
                        output->ok = output->inaccessibleNoteIds.isEmpty();
                        if (!output->ok)
                            output->error = QStringLiteral("Some notes use storage keys that are not available");
                        callback(std::move(*output));
                        return;
                    }
                    const auto id         = ids.at((*offset)++);
                    const int  noteNumber = *offset;
                    if (progress)
                        progress({ tr("Reading note %1 of %2…").arg(noteNumber).arg(output->total), noteNumber - 1,
                                   output->total });
                    const auto next = weakNext.lock();
                    if (!next) {
                        static_cast<XmppStatusResult &>(*output) = cancelledResult();
                        callback(std::move(*output));
                        return;
                    }
                    fetchPayloadAsync(
                        config_.indexNodeName(), id,
                        [this, id, canonicalKey, keyring, output, next, callback, progress, noteNumber](
                            std::optional<XmppEncryptedPayload> indexPayload, XmppStatusResult indexStatus) mutable {
                            if (!indexStatus.ok || !indexPayload) {
                                if (indexStatus.notFound) {
                                    output->inaccessibleNoteIds.append(id);
                                    (*next)();
                                    return;
                                }
                                static_cast<XmppStatusResult &>(*output) = std::move(indexStatus);
                                callback(std::move(*output));
                                return;
                            }
                            if (progress)
                                progress({ tr("Downloading note %1 of %2…").arg(noteNumber).arg(output->total),
                                           noteNumber - 1, output->total });
                            fetchPayloadAsync(
                                config_.contentNodeName(), id,
                                [this, id, canonicalKey, keyring, output, next, callback, progress, noteNumber,
                                 indexPayload
                                 = std::move(indexPayload)](std::optional<XmppEncryptedPayload> contentPayload,
                                                            XmppStatusResult                    contentStatus) mutable {
                                    if (!contentStatus.ok || !contentPayload) {
                                        if (contentStatus.notFound) {
                                            output->inaccessibleNoteIds.append(id);
                                            (*next)();
                                            return;
                                        }
                                        static_cast<XmppStatusResult &>(*output) = std::move(contentStatus);
                                        callback(std::move(*output));
                                        return;
                                    }
                                    const auto indexKey   = keyring->value(indexPayload->keyId);
                                    const auto contentKey = keyring->value(contentPayload->keyId);
                                    if (indexKey.isEmpty() || contentKey.isEmpty()) {
                                        output->inaccessibleNoteIds.append(id);
                                        (*next)();
                                        return;
                                    }
                                    auto index
                                        = XmppNoteCodec::decodeIndex(*indexPayload, indexKey, config_.indexNodeName());
                                    if (!index) {
                                        output->inaccessibleNoteIds.append(id);
                                        (*next)();
                                        return;
                                    }
                                    auto note = XmppNoteCodec::decodeContent(*contentPayload, contentKey,
                                                                             config_.contentNodeName(), index.value);
                                    if (!note) {
                                        output->inaccessibleNoteIds.append(id);
                                        (*next)();
                                        return;
                                    }
                                    auto migration = XmppNoteCodec::encodeKeyMigration(
                                        note.value, indexPayload->keyId, contentPayload->keyId, canonicalKey,
                                        config_.indexNodeName(), config_.contentNodeName());
                                    if (!migration) {
                                        output->error = migration.error.message;
                                        callback(std::move(*output));
                                        return;
                                    }
                                    if (!migration.value.content && !migration.value.index) {
                                        ++output->unchanged;
                                        if (progress)
                                            progress({ tr("Verified note %1 of %2 (selected key already in use)")
                                                           .arg(noteNumber)
                                                           .arg(output->total),
                                                       noteNumber, output->total });
                                        (*next)();
                                        return;
                                    }
                                    if (progress)
                                        progress({ tr("Publishing re-encrypted note %1 of %2…")
                                                       .arg(noteNumber)
                                                       .arg(output->total),
                                                   noteNumber - 1, output->total });
                                    auto finishNote = [output, next, callback, progress,
                                                       noteNumber](XmppStatusResult status) mutable {
                                        if (!status.ok) {
                                            static_cast<XmppStatusResult &>(*output) = std::move(status);
                                            callback(std::move(*output));
                                            return;
                                        }
                                        ++output->migrated;
                                        if (progress)
                                            progress(
                                                { tr("Re-encrypted note %1 of %2").arg(noteNumber).arg(output->total),
                                                  noteNumber, output->total });
                                        (*next)();
                                    };
                                    auto publishIndex
                                        = [this, index = std::move(migration.value.index),
                                           finishNote = std::move(finishNote)](XmppStatusResult status) mutable {
                                              if (!status.ok || !index) {
                                                  finishNote(std::move(status));
                                                  return;
                                              }
                                              publishPayloadAsync(config_.indexNodeName(), std::move(*index),
                                                                  std::move(finishNote));
                                          };
                                    if (migration.value.content) {
                                        publishPayloadAsync(config_.contentNodeName(),
                                                            std::move(*migration.value.content),
                                                            std::move(publishIndex));
                                    } else {
                                        XmppStatusResult unchanged;
                                        unchanged.ok = true;
                                        publishIndex(std::move(unchanged));
                                    }
                                });
                        });
                };
                (*next)();
            });
    });
}

void IrisXmppBackend::handleKeySyncTrustRequest(const QString &requestId, const QString &from,
                                                const QByteArray &senderKey)
{
    if (!keySyncTask_ || XMPP::Jid(from).bare() != bareJid(config_).bare()) {
        if (keySyncTask_)
            keySyncTask_->reject(requestId);
        return;
    }

    refreshOwnOmemoFingerprintsAsync([this, requestId, senderKey](QSet<quint32>    failedBundles,
                                                                  XmppStatusResult status) {
        if (!status.ok) {
            keySyncTask_->reject(requestId);
            emit backendError(status.error);
            return;
        }
        const auto ownId   = omemo_->ownDeviceId();
        const auto devices = omemo_->devices(bareJid(config_));
        const bool known
            = std::any_of(devices.cbegin(), devices.cend(), [ownId, &senderKey, &failedBundles](const auto &device) {
                  return device.protocol == XMPP::OmemoProtocol::Omemo2 && device.active && device.id != ownId
                      && !failedBundles.contains(device.id) && device.identityKey == senderKey;
              });
        if (!known) {
            keySyncTask_->reject(requestId);
            emit backendError(
                failedBundles.isEmpty()
                    ? QStringLiteral("Ignored a trust request from an unknown OMEMO device")
                    : QStringLiteral("Could not verify a trust request because %1 OMEMO bundle(s) are unavailable")
                          .arg(failedBundles.size()));
            return;
        }
        finishKeySyncTrustRequest(requestId, senderKey);
    });
}

void IrisXmppBackend::finishKeySyncTrustRequest(const QString &requestId, const QByteArray &senderKey)
{
    const auto trust = omemo_->trustLevel(bareJid(config_), senderKey);
    if (trustedForRecovery(trust)) {
        keySyncTask_->replyTrustApproved(requestId);
        return;
    }
    pendingInboundKeyRequests_.insert(requestId, { senderKey, true });
    emit keySyncTrustRequested(requestId, senderKey);
}

void IrisXmppBackend::handleKeySyncRequest(const QString &requestId, const QString &from, const QByteArray &senderKey)
{
    if (!keySyncTask_ || XMPP::Jid(from).bare() != bareJid(config_).bare()) {
        if (keySyncTask_)
            keySyncTask_->reject(requestId);
        return;
    }
    const auto trust = omemo_->trustLevel(bareJid(config_), senderKey);
    if (trustedForRecovery(trust)) {
        if (config_.masterKey.size() == SecureEnvelope::MasterKeySize) {
            keySyncTask_->replyWithKey(
                requestId, SecureEnvelope::encodeRecoveryKey(config_.masterKey, KeyDerivationProfile::PrivateNotes));
        } else {
            keySyncTask_->reject(requestId);
        }
        return;
    }

    refreshOwnOmemoFingerprintsAsync(
        [this, requestId, senderKey](QSet<quint32> failedBundles, XmppStatusResult status) {
            if (!status.ok) {
                keySyncTask_->reject(requestId);
                emit backendError(status.error);
                return;
            }
            const auto devices = omemo_->devices(bareJid(config_));
            const bool known
                = std::any_of(devices.cbegin(), devices.cend(), [&senderKey, &failedBundles](const auto &device) {
                      return device.protocol == XMPP::OmemoProtocol::Omemo2 && device.active
                          && !failedBundles.contains(device.id) && device.identityKey == senderKey;
                  });
            if (!known) {
                keySyncTask_->reject(requestId);
                emit backendError(
                    failedBundles.isEmpty()
                        ? QStringLiteral("Ignored a storage-key request from an unknown OMEMO device")
                        : QStringLiteral(
                              "Could not verify a storage-key request because %1 OMEMO bundle(s) are unavailable")
                              .arg(failedBundles.size()));
                return;
            }
            pendingInboundKeyRequests_.insert(requestId, { senderKey, false });
            emit keySyncTrustRequested(requestId, senderKey);
        });
}

void IrisXmppBackend::approveKeySyncRequest(QString requestId)
{
    const auto pending = pendingInboundKeyRequests_.take(requestId);
    if (pending.senderKey.isEmpty() || !keySyncTask_ || !omemo_)
        return;
    if (!omemo_->setTrustLevel(bareJid(config_), pending.senderKey, XMPP::EncryptionTrustLevel::ManuallyTrusted)) {
        emit backendError(QStringLiteral("Could not persist OMEMO trust for the key-sync request"));
        keySyncTask_->reject(requestId);
        return;
    }
    if (pending.trustBootstrap) {
        keySyncTask_->replyTrustApproved(requestId);
        return;
    }
    if (config_.masterKey.size() == SecureEnvelope::MasterKeySize) {
        keySyncTask_->replyWithKey(
            requestId, SecureEnvelope::encodeRecoveryKey(config_.masterKey, KeyDerivationProfile::PrivateNotes));
    } else {
        keySyncTask_->reject(requestId);
    }
}

void IrisXmppBackend::rejectKeySyncRequest(QString requestId)
{
    pendingInboundKeyRequests_.remove(requestId);
    if (keySyncTask_)
        keySyncTask_->reject(requestId);
}

} // namespace AnyKeep
