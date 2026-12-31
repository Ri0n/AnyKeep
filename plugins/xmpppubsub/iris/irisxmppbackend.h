#ifndef ANYKEEP_IRISXMPPBACKEND_H
#define ANYKEEP_IRISXMPPBACKEND_H

#include "mediarangeservice.h"
#include "xmppbackend.h"
#include <QQueue>

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QUuid>

#include <memory>

class QTimer;

namespace XMPP {
class AdvancedConnector;
class Client;
class ClientStream;
class Jid;
class OmemoEncryption;
class PubSubManager;
class QCATLSHandler;
class Task;
namespace Jingle {
    class Session;
}
}

namespace AnyKeep {

class IrisKeySyncTask;
struct IrisJingleCapability;
class IrisJinglePublicationProvider;
class IrisMediaSync;
struct IrisChunkedMediaSource;
class IrisOmemoStorage;
class IrisTrustStorage;

/** Iris implementation of the backend-neutral private-notes XMPP service. */
class IrisXmppBackend final : public XmppBackend {
    Q_OBJECT

public:
    explicit IrisXmppBackend(QObject *parent = nullptr);
    ~IrisXmppBackend() override;

    bool supportsMedia() const override { return true; }
    void checkMediaPublicationsAsync(XmppRemoteNote note) override;

    void start() override;
    void setConfig(const XmppConfig &config) override;
    void shutdown() override;
    void checkConnectionAfterResume() override;

    void connectAsync(StatusCallback callback) override;
    void probeAsync(StatusCallback callback) override;
    void listNotesAsync(ListCallback callback) override;
    void getNoteAsync(QString id, NoteCallback callback) override;
    void saveNoteAsync(XmppRemoteNote note, NoteCallback callback) override;
    void updateNoteIndexAsync(XmppRemoteNote note, NoteCallback callback) override;
    void deleteNoteAsync(QString id, StatusCallback callback) override;

    XmppDeviceInfo ownOmemoDevice() const override;
    void           ownOmemoDevicesAsync(DevicesCallback callback) override;
    void           ownOmemoBundleValidAsync(StatusCallback callback) override;
    void           repairOwnOmemoDeviceAsync(StatusCallback callback) override;
    void           removeOwnOmemoDeviceAsync(quint32 deviceId, StatusCallback callback) override;
    void           trustOwnOmemoDeviceAsync(QByteArray keyId, StatusCallback callback) override;
    void           trustOwnOmemoDevicesAsync(QList<QByteArray> keyIds, StatusCallback callback) override;

    void onlineResourcesAsync(ResourcesCallback callback) override;
    void auditStorageKeysAsync(AuditCallback callback, XmppProgressCallback progress = {},
                               std::optional<QStringList> onlyResources = std::nullopt) override;
    void rekeyStorageAsync(QList<QByteArray> keys, QByteArray canonicalKey, RekeyCallback callback,
                           XmppProgressCallback progress = {}) override;
    void scanObsoleteItemsAsync(CleanupCallback callback) override;
    void deleteObsoleteItemsAsync(QStringList indexItemIds, QStringList contentItemIds,
                                  CleanupCallback callback) override;
    void approveKeySyncRequest(QString requestId) override;
    void rejectKeySyncRequest(QString requestId) override;

private:
    friend class IrisJinglePublicationProvider;
    friend class IrisProgressiveMediaLiveTest;
    friend class IrisProsodyTest;
    struct ConnectionAttempt;
    struct ReadyAttempt;

    void           observeMedia(const MediaReference &reference);
    IrisMediaSync *mediaSyncJob(const MediaReference &reference, const IrisChunkedMediaSource &descriptor);
    void           readMediaRangeAsync(MediaReference reference, qint64 offset, qint64 length,
                                       MediaRangeService::Completion callback, bool prioritize = true);
    void fetchPublishedRangeAsync(XMPP::Jid publisher, QString publicationId, quint64 wireSize, quint64 offset,
                                  quint64 length, MediaRangeService::Completion callback);
    QQueue<std::function<void()>> mediaRangeTransfers_;
    int                           activeMediaRangeTransfers_ = 0;
    static constexpr int          MaxConcurrentJingleRanges  = 3;
    void                          startNextMediaRangeTransfer();
    void startPublishedRangeAsync(XMPP::Jid publisher, QString publicationId, quint64 wireSize, quint64 offset,
                                  quint64 length, MediaRangeService::Completion callback);
    QHash<QString, QList<MediaRangeService::Completion>> pendingMediaChunks_;
    QHash<QString, QPointer<IrisMediaSync>>              mediaSyncJobs_;
    QSet<QString>                                        mediaReplicaWatches_;
    QHash<QString, XmppRemoteNote>                       pendingMediaPublicationNotes_;
    QHash<QString, MediaReference>                       cachedLegacyMedia_;
    QString                                              cachedMediaChunk_;
    QByteArray                                           cachedMediaPlain_;
    void                                                 resetClient();
    void                                                 destroyClientObjects();
    void                                                 markDisconnected();
    void                                                 createClient();
    void                                                 handleWakeProbeXml(const QString &xml);
    void                                                 finishWakeProbe();
    void                                                 failWakeProbe();
    void                                                 connectToServerAsync(StatusCallback callback);
    void                                                 ensureOmemoReadyAsync(StatusCallback callback);
    void                                                 ensureReadyAsync(StatusCallback callback);
    void                                                 verifyPrivateStorageSupportAsync(StatusCallback callback);
    void ensureNodeAsync(QString nodeName, StatusCallback callback, QString payloadType = {});
    void verifyNodeAsync(QString nodeName, StatusCallback callback);

    void                   requestIndexAsync(QString id, quint64 generation, NoteCallback callback);
    void                   requestNoteAsync(QString id, quint64 generation, NoteCallback callback, int attempt = 1);
    void                   prepareMediaAsync(XmppRemoteNote note, quint64 generation,
                                             std::function<void(XmppRemoteNote, XmppStatusResult)> callback);
    void                   downloadMediaAsync(XmppRemoteMedia media, quint64 generation,
                                              std::function<void(XmppRemoteMedia, XmppStatusResult)> callback);
    void                   retractPublishedMediaForNoteAsync(QString noteId, StatusCallback callback);
    void                   retractMediaPublicationsAsync(QStringList publicationIds, StatusCallback callback);
    void                   reconcilePublishedMediaAsync(const QString &noteId);
    void                   reconcilePublishedMediaAfterList(const XmppListResult &result);
    QSet<QString>          reconcilingMediaNotes_;
    QSet<QString>          pendingMediaReconciliations_;
    QSet<QString>          publishingMediaNotes_;
    XMPP::Jingle::Session *createPublishedMediaSession(const IrisJingleCapability &capability,
                                                       const XMPP::Jid            &requester);
    void                   publishNoteAsync(XmppRemoteNote note, quint64 generation, NoteCallback callback);

    void listNodeItemIdsAsync(QString nodeName, std::function<void(QStringList, XmppStatusResult)> callback);
    void fetchPayloadAsync(QString nodeName, QString id,
                           std::function<void(std::optional<XmppEncryptedPayload>, XmppStatusResult)> callback);
    void publishPayloadAsync(QString nodeName, XmppEncryptedPayload payload, StatusCallback callback);
    void retractItemAsync(QString nodeName, QString id, StatusCallback callback);

    void scanNodeForObsoleteItemsAsync(QString nodeName, XmppEncryptedPayload::Kind kind, CleanupCallback callback);

    void refreshOwnOmemoFingerprintsAsync(std::function<void(QSet<quint32>, XmppStatusResult)> callback);
    void onlinePrivateNotesResourcesAsync(std::function<void(QStringList, QString)> callback);
    void requestStorageKeyFromResourceAsync(QString fullJid, AuditCallback callback);
    void handleKeySyncRequest(const QString &requestId, const QString &from, const QByteArray &senderKey);
    void handleKeySyncTrustRequest(const QString &requestId, const QString &from, const QByteArray &senderKey);
    void finishKeySyncTrustRequest(const QString &requestId, const QByteArray &senderKey);

    void             completeStatusForTask(XMPP::Task *task, StatusCallback callback, QString context = {});
    XmppStatusResult taskFailure(const XMPP::Task *task, QString context = {}) const;
    XmppStatusResult cancelledResult() const;

    static QString newUuid();
    static bool    sameConfig(const XmppConfig &left, const XmppConfig &right);

    XmppConfig config_;

    XMPP::AdvancedConnector       *connector_ { nullptr };
    XMPP::QCATLSHandler           *tlsHandler_ { nullptr };
    XMPP::ClientStream            *stream_ { nullptr };
    XMPP::Client                  *client_ { nullptr };
    XMPP::PubSubManager           *pubSub_ { nullptr };
    IrisKeySyncTask               *keySyncTask_ { nullptr };
    IrisJinglePublicationProvider *jinglePublicationProvider_ { nullptr };
    IrisOmemoStorage              *omemoStorage_ { nullptr };
    IrisTrustStorage              *trustStorage_ { nullptr };
    XMPP::OmemoEncryption         *omemo_ { nullptr };

    bool    acceptingWork_ { true };
    bool    connected_ { false };
    bool    omemoReady_ { false };
    bool    prepared_ { false };
    bool    freshClientRequired_ { false };
    quint64 generation_ { 0 };

    enum class WakeProbe { None, StreamManagement, ServerPing };
    WakeProbe wakeProbe_ { WakeProbe::None };
    QTimer   *wakeProbeTimer_ { nullptr };
    QString   wakePingId_;
    bool      streamManagementActive_ { false };

    std::shared_ptr<ConnectionAttempt> connectionAttempt_;
    std::shared_ptr<ReadyAttempt>      omemoAttempt_;
    std::shared_ptr<ReadyAttempt>      readyAttempt_;

    struct PendingInboundKeyRequest {
        QByteArray senderKey;
        bool       trustBootstrap { false };
    };
    QHash<QString, PendingInboundKeyRequest> pendingInboundKeyRequests_;
};

} // namespace AnyKeep

#endif // ANYKEEP_IRISXMPPBACKEND_H
