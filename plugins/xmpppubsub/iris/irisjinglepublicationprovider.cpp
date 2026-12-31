#include "irisjinglepublicationprovider.h"

#include "fileremotecachestore.h"
#include "irischunkedmediasource.h"
#include "irisxmppbackend.h"
#include "localmediastore.h"
#include "mediachunkwirestream.h"
#include "mediagarbagecollector.h"
#include "mediapartialchunkcache.h"
#include "mediasource.h"
#include "secureenvelope.h"
#include "securekeystore.h"
#include "storage/private.h"
#include "xmppstorage.h"

#include <iris/jingle-ft.h>
#include <iris/jingle-session.h>
#include <iris/xmpp_caps.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_pubsub.h>
#include <iris/xmpp_pubsubitem.h>

#include <QDataStream>
#include <QDir>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

Q_LOGGING_CATEGORY(lcIrisJingleMedia, "anykeep.xmpp.iris.media", QtInfoMsg)

namespace AnyKeep {
namespace {

    constexpr quint32 Magic         = 0x414b4a50; // AKJP
    constexpr quint16 LegacyVersion = 1;
    constexpr quint16 Version       = 2;
    constexpr quint32 MaximumSize   = 100000;

    // Temporary instrumentation for Android Jingle/SCTP throughput investigations.
    // Tracks sender-side QIODevice consumption, not acknowledged network delivery.
    struct MediaSendDiagnostics {
        QElapsedTimer requested;
        QElapsedTimer transfer;
        quint64       offset       = 0;
        quint64       sent         = 0;
        quint64       expected     = 0;
        qint64        lastReportMs = 0;
    };

    AeadContext storeContext(const XmppConfig &config)
    {
        // Keep the outer envelope context stable so version 1 stores can be
        // decrypted and migrated to the explicit representation format.
        return { KeyDomain::LocalRemoteCache, QStringLiteral("anykeep-jingle-publications"),
                 config.instanceId + QLatin1Char('|') + config.jid, 1, QStringLiteral("jingle-publications") };
    }

    bool sameChunkedParameters(const MediaChunkWireParameters &left, const MediaChunkWireParameters &right)
    {
        return left.rootKey == right.rootKey && left.noncePrefix == right.noncePrefix
            && left.plainChecksum == right.plainChecksum && left.plainSize == right.plainSize
            && left.chunkSize == right.chunkSize;
    }

    bool sameCiphertext(const IrisJingleCapability &left, const IrisJingleCapability &right)
    {
        if (left.from != right.from || left.node != right.node || left.noteId != right.noteId
            || left.reference.id != right.reference.id || left.reference.blobId != right.reference.blobId
            || left.reference.size != right.reference.size || left.reference.checksum != right.reference.checksum
            || left.representation != right.representation || left.cipherHash != right.cipherHash
            || left.wireSize != right.wireSize) {
            return false;
        }
        switch (left.representation) {
        case IrisJingleMediaRepresentation::LegacyXep0448:
            return left.cipher == right.cipher && left.key == right.key && left.iv == right.iv;
        case IrisJingleMediaRepresentation::ChunkedAnyKeep:
            return sameChunkedParameters(left.chunked, right.chunked);
        }
        return false;
    }

    bool publicationFile(const XMPP::Jingle::JinglePub &publication, XMPP::Jingle::FileTransfer::File *file)
    {
        if (!file)
            return false;
        for (const auto &description : publication.descriptions()) {
            if (description.namespaceURI() != XMPP::Jingle::FileTransfer::NS)
                continue;
            const auto                       fileElement = description.firstChildElement(QStringLiteral("file"));
            XMPP::Jingle::FileTransfer::File parsed(fileElement);
            if (parsed.isValid()) {
                *file = parsed;
                return true;
            }
        }
        return false;
    }

    XMPP::Hash sha256Hash(const QList<XMPP::Hash> &hashes)
    {
        for (const auto &hash : hashes) {
            if (hash.type() == XMPP::Hash::Sha256)
                return hash;
        }
        return {};
    }

    QByteArray publicationFingerprint(const XMPP::Jingle::JinglePub &publication)
    {
        QDomDocument document;
        const auto   element = publication.toXml(&document);
        if (element.isNull())
            return {};
        document.appendChild(element);
        return document.toByteArray(-1);
    }

    void writeXmlIdentity(QDataStream &stream, const QDomElement &element)
    {
        const auto localName = element.localName().isEmpty() ? element.tagName() : element.localName();
        stream << quint8(1) << element.namespaceURI() << localName;
        QMap<QPair<QString, QString>, QString> attributes;
        const auto                             nodes = element.attributes();
        for (int i = 0; i < nodes.count(); ++i) {
            const auto attribute = nodes.item(i).toAttr();
            if (attribute.namespaceURI() == QLatin1String("http://www.w3.org/2000/xmlns/")
                || attribute.name() == QLatin1String("xmlns") || attribute.name().startsWith(QLatin1String("xmlns:")))
                continue;
            const auto name = attribute.localName().isEmpty() ? attribute.name() : attribute.localName();
            attributes.insert({ attribute.namespaceURI(), name }, attribute.value());
        }
        stream << attributes;

        // File-transfer containers have element-only content. Preserve leaf
        // text verbatim (including spaces in names) and all mixed content.
        bool mixedContent = false;
        for (auto child = element.firstChild(); !child.isNull(); child = child.nextSibling()) {
            if ((child.isText() || child.isCDATASection()) && !child.nodeValue().trimmed().isEmpty())
                mixedContent = true;
        }
        const bool ignoreIndentation = !element.firstChildElement().isNull() && !mixedContent;
        QString    text;
        auto       flushText = [&] {
            if (!text.isEmpty() && !(ignoreIndentation && text.trimmed().isEmpty()))
                stream << quint8(2) << text;
            text.clear();
        };
        for (auto child = element.firstChild(); !child.isNull(); child = child.nextSibling()) {
            if (child.isText() || child.isCDATASection()) {
                text += child.nodeValue();
            } else if (child.isElement()) {
                flushText();
                writeXmlIdentity(stream, child.toElement());
            } else if (!child.isComment() && !child.isProcessingInstruction()) {
                flushText();
                stream << quint8(3) << int(child.nodeType()) << child.nodeValue();
            }
        }
        flushText();
        stream << quint8(0);
    }

    QByteArray publicationIdentity(const XMPP::Jingle::JinglePub &publication)
    {
        QDomDocument document;
        const auto   element = publication.toXml(&document);
        if (element.isNull())
            return {};
        QByteArray  bytes;
        QDataStream stream(&bytes, QIODevice::WriteOnly);
        writeXmlIdentity(stream, element);
        return bytes;
    }

    bool samePublicationContent(const XMPP::Jingle::JinglePub &local, const XMPP::Jingle::JinglePub &observed)
    {
        return local.isValid() && observed.isValid() && publicationIdentity(local) == publicationIdentity(observed);
    }

} // namespace

QString IrisJingleCapability::invalidReason() const
{
    const XMPP::Jid publisher(from);
    if (publicationId.isEmpty())
        return QStringLiteral("publication id is empty");
    if (itemId.isEmpty())
        return QStringLiteral("item id is empty");
    if (!publisher.isValid())
        return QStringLiteral("publisher JID is invalid");
    if (publisher.resource().isEmpty())
        return QStringLiteral("publisher JID has no resource");
    if (node.isEmpty())
        return QStringLiteral("publication node is empty");
    if (noteId.isEmpty())
        return QStringLiteral("note id is empty");
    if (contentRevision.isEmpty())
        return QStringLiteral("content revision is empty");
    if (!reference.isValid())
        return QStringLiteral("media reference is invalid");
    if (reference.size < 0)
        return QStringLiteral("media size is negative");
    if (reference.checksum.size() != 32)
        return QStringLiteral("media checksum is not SHA-256");
    if (!cipherHash.isEmpty() && cipherHash.size() != 32)
        return QStringLiteral("ciphertext checksum is not SHA-256");
    if (wireSize > quint64(std::numeric_limits<qint64>::max()))
        return QStringLiteral("encrypted media size exceeds QIODevice limits");

    switch (representation) {
    case IrisJingleMediaRepresentation::LegacyXep0448: {
        if (cipher != XMPP::StatelessFileSharing::Cipher::Aes256Gcm)
            return QStringLiteral("media cipher is not AES-256-GCM");
        if (key.size() != 32)
            return QStringLiteral("media encryption key is not 32 bytes");
        if (iv.size() != 12)
            return QStringLiteral("media encryption IV is not 12 bytes");
        const auto expectedSize = XMPP::StatelessFileSharing::encryptedSize(cipher, std::uint64_t(reference.size));
        if (!expectedSize)
            return QStringLiteral("encrypted media size cannot be represented");
        if (*expectedSize != wireSize)
            return QStringLiteral("encrypted media size does not match the capability");
        return {};
    }
    case IrisJingleMediaRepresentation::ChunkedAnyKeep: {
        if (cipher != XMPP::StatelessFileSharing::Cipher::Unknown || !key.isEmpty() || !iv.isEmpty())
            return QStringLiteral("chunked media capability contains legacy cipher material");
        if (!chunked.isValid())
            return QStringLiteral("chunked media parameters are invalid");
        if (chunked.plainSize != quint64(reference.size) || chunked.plainChecksum != reference.checksum)
            return QStringLiteral("chunked media parameters do not match the plaintext reference");
        const auto expectedSize = MediaChunkWire::wireSize(chunked);
        if (!expectedSize || *expectedSize != wireSize)
            return QStringLiteral("chunked media wire size does not match the capability");
        return {};
    }
    }
    return QStringLiteral("unknown media representation");
}

IrisJinglePublicationProvider::IrisJinglePublicationProvider(IrisXmppBackend *backend, XmppConfig config, QString path,
                                                             QByteArray encryptionKey, QObject *parent) :
    PublishedSessionProvider(parent), backend_(backend), config_(std::move(config)), path_(std::move(path)),
    encryptionKey_(std::move(encryptionKey))
{
    load();
    connect(this, &XMPP::Jingle::PublishedSessionProvider::stateChanged, this,
            [](XMPP::Jingle::PublishedSessionProvider::State state) {
                qCDebug(lcIrisJingleMedia) << "Jingle publication provider state:" << state;
            });
}

void IrisJinglePublicationProvider::traceIncomingStart(const QString &xml) const
{
    if (!lcIrisJingleMedia().isDebugEnabled() || !xml.contains(QLatin1String("urn:xmpp:jinglepub:1")))
        return;
    QDomDocument document;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (!document.setContent(xml, QDomDocument::ParseOption::UseNamespaceProcessing))
#else
    if (!document.setContent(xml, true))
#endif
        return;
    const auto iq = document.documentElement();
    if (iq.tagName() != QLatin1String("iq") || iq.attribute(QStringLiteral("type")) != QLatin1String("get"))
        return;
    for (auto child = iq.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        if (child.localName() != QLatin1String("start")
            || child.namespaceURI() != QLatin1String("urn:xmpp:jinglepub:1"))
            continue;
        const auto id = child.attribute(QStringLiteral("id"));
        qCDebug(lcIrisJingleMedia).noquote()
            << "Jingle publication start received: iq=" << iq.attribute(QStringLiteral("id")) << "publication=" << id
            << "requester=" << iq.attribute(QStringLiteral("from"))
            << "durable-capability=" << capabilities_.contains(id) << "provider-state=" << state() << "registry-state="
            << (manager() ? manager()->publishedSessionState(id)
                          : XMPP::Jingle::PublicationManager::SessionState::Missing);
        const auto capability = capabilities_.constFind(id);
        if (capability == capabilities_.cend())
            continue;
        const auto serverItem = observed_.constFind(
            observedKey({ XMPP::Jid(config_.jid).withResource({}), capability->node, true }, capability->itemId));
        qCDebug(lcIrisJingleMedia) << "Jingle publication authority check: publication=" << id
                                   << "server-item-observed=" << (serverItem != observed_.cend());
        if (serverItem == observed_.cend() || !manager() || !manager()->client())
            continue;
        const auto local     = publication(*capability);
        const auto clientJid = manager()->client()->jid();
        const auto cached    = manager()->publishedSession(id);
        qCDebug(lcIrisJingleMedia) << "Jingle publication authority comparison: publication=" << id
                                   << "local-publisher=" << local.from().full()
                                   << "server-publisher=" << serverItem->from().full()
                                   << "bound-jid=" << clientJid.full()
                                   << "local-resource-matches=" << local.from().compare(clientJid)
                                   << "server-resource-matches=" << serverItem->from().compare(clientJid)
                                   << "server-publication-id=" << serverItem->id() << "descriptor-matches="
                                   << (cached.isValid() && serverItem->isValid()
                                       && publicationFingerprint(cached) == publicationFingerprint(*serverItem));
        XMPP::Jingle::FileTransfer::File localFile, serverFile;
        const bool                       localFileValid  = publicationFile(local, &localFile);
        const bool                       serverFileValid = publicationFile(*serverItem, &serverFile);
        qCDebug(lcIrisJingleMedia)
            << "Jingle publication content comparison: publication=" << id << "comparison-version=" << 2
            << "content-matches=" << samePublicationContent(local, *serverItem) << "generated-descriptor-matches="
            << (local.isValid() && publicationFingerprint(local) == publicationFingerprint(*serverItem))
            << "uri-matches=" << (local.uri() == serverItem->uri())
            << "local-description-count=" << local.descriptions().size()
            << "server-description-count=" << serverItem->descriptions().size() << "local-file-valid=" << localFileValid
            << "server-file-valid=" << serverFileValid
            << "file-name-matches=" << (localFileValid && serverFileValid && localFile.name() == serverFile.name())
            << "media-type-matches=" << (localFile.mediaType() == serverFile.mediaType())
            << "local-wire-size=" << (localFile.size() ? QString::number(*localFile.size()) : QStringLiteral("unknown"))
            << "server-wire-size="
            << (serverFile.size() ? QString::number(*serverFile.size()) : QStringLiteral("unknown"))
            << "local-hash-count=" << localFile.hashes().size() << "server-hash-count=" << serverFile.hashes().size()
            << "sha256-matches=" << (sha256Hash(localFile.hashes()).data() == sha256Hash(serverFile.hashes()).data());
    }
}

QList<XMPP::Jingle::PublishedSessionEndpoint> IrisJinglePublicationProvider::publishedSessionEndpoints() const
{
    return { { XMPP::Jid(config_.jid).withResource({}), config_.jinglePubNodeName(), true } };
}

XMPP::Jingle::JinglePub IrisJinglePublicationProvider::publication(const IrisJingleCapability &capability) const
{
    if (!capability.isValid())
        return {};

    XMPP::Jingle::FileTransfer::File file;
    file.setName(capability.reference.portableName + QStringLiteral(".encrypted"));
    file.setMediaType(QStringLiteral("application/octet-stream"));
    file.setSize(capability.wireSize);
    // Empty data intentionally serializes as XEP-0300 <hash-used/>. Iris FT
    // then hashes the actual transfer incrementally and reports <checksum/>
    // after the payload instead of forcing a whole-file pre-pass.
    file.addHash(XMPP::Hash(XMPP::Hash::Sha256, capability.cipherHash));

    QDomDocument document;
    auto         description = document.createElementNS(XMPP::Jingle::FileTransfer::NS, QStringLiteral("description"));
    const auto   fileElement = file.toXml(&document);
    if (fileElement.isNull())
        return {};
    description.appendChild(fileElement);
    document.appendChild(description);

    // Iris File::toXml leaves some children without a DOM namespace even
    // though they inherit the file-transfer namespace on the wire. PubSub
    // parses them with that namespace and Qt then emits additional xmlns
    // declarations. Iris compares serialized publication bytes for authority,
    // so cache the same namespace-aware DOM that a server round trip produces.
    QDomDocument normalized;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (!normalized.setContent(document.toByteArray(-1), QDomDocument::ParseOption::UseNamespaceProcessing))
#else
    if (!normalized.setContent(document.toByteArray(-1), true))
#endif
        return {};

    XMPP::Jingle::JinglePub result;
    result.setFrom(XMPP::Jid(capability.from));
    result.setId(capability.publicationId);
    result.setUri(QUrl(QStringLiteral("urn:uuid:%1").arg(capability.reference.id.toString(QUuid::WithoutBraces))));
    result.addDescription(normalized.documentElement());
    return result.isValid() ? result : XMPP::Jingle::JinglePub();
}

bool IrisJinglePublicationProvider::cacheCapability(const IrisJingleCapability &capability)
{
    if (!manager())
        return false;
    const XMPP::Jingle::PublishedSessionEndpoint endpoint { XMPP::Jid(config_.jid).withResource({}), capability.node,
                                                            true };
    auto                                         descriptor = publication(capability);
    const auto observed = observed_.constFind(observedKey(endpoint, capability.itemId));
    if (observed != observed_.cend() && samePublicationContent(descriptor, *observed)) {
        // Retain the authoritative DOM's formatting so Iris's byte comparison
        // succeeds. Every namespace, attribute and content value was checked;
        // Iris still controls resource binding and the Active transition.
        descriptor = *observed;
        qCDebug(lcIrisJingleMedia) << "Using equivalent server Jingle descriptor: publication="
                                   << capability.publicationId;
    }
    const auto current = manager()->publishedSession(capability.publicationId);
    if (manager()->publishedSessionState(capability.publicationId)
            == XMPP::Jingle::PublicationManager::SessionState::Active
        && samePublicationContent(current, descriptor))
        return true;
    qCDebug(lcIrisJingleMedia) << "Caching Jingle publication:" << capability.publicationId
                               << "representation=" << int(capability.representation)
                               << "wire-size=" << capability.wireSize;
    const QPointer<IrisJinglePublicationProvider> guard(this);
    const auto                                    cached = cachePublishedSession(
        endpoint, capability.itemId, descriptor, [guard, id = capability.publicationId](const XMPP::Jid &requester) {
            if (!guard || !guard->backend_)
                return static_cast<XMPP::Jingle::Session *>(nullptr);
            const auto it = guard->capabilities_.constFind(id);
            if (it == guard->capabilities_.cend())
                return static_cast<XMPP::Jingle::Session *>(nullptr);
            const auto capability = *it;
            qCDebug(lcIrisJingleMedia) << "Creating published media session: publication=" << id
                                       << "requester=" << requester.full()
                                       << "representation=" << int(capability.representation);
            if (capability.representation != IrisJingleMediaRepresentation::ChunkedAnyKeep)
                return guard->backend_->createPublishedMediaSession(capability, requester);

            if (!requester.compare(XMPP::Jid(guard->config_.jid).withResource({}), false)) {
                qCWarning(lcIrisJingleMedia)
                    << "Published media requester is not the owning account: publication=" << id;
                return static_cast<XMPP::Jingle::Session *>(nullptr);
            }
            auto *publicationManager = guard->manager();
            auto *jingleManager      = publicationManager ? publicationManager->jingleManager() : nullptr;
            auto *session            = jingleManager ? jingleManager->newSession(requester) : nullptr;
            if (!session) {
                qCWarning(lcIrisJingleMedia) << "Could not create published media session: publication=" << id
                                             << "jingle-manager=" << bool(jingleManager);
                return static_cast<XMPP::Jingle::Session *>(nullptr);
            }
            auto *app = static_cast<XMPP::Jingle::FileTransfer::Application *>(
                session->newContent(XMPP::Jingle::FileTransfer::NS, session->role()));
            if (!app) {
                qCWarning(lcIrisJingleMedia) << "Could not create file-transfer content: publication=" << id;
                session->deleteLater();
                return static_cast<XMPP::Jingle::Session *>(nullptr);
            }

            // A JinglePub start can arrive before presence/disco populates
            // the requester's caps. Iris filters all automatic transport
            // candidates against that cache, leaving nothing to initiate.
            if (publicationManager->client()->capsManager()->disco(requester).features().list().isEmpty()) {
                const auto candidates = jingleManager->availableTransports(
                    XMPP::Jingle::TransportFeature::Reliable | XMPP::Jingle::TransportFeature::Ordered
                    | XMPP::Jingle::TransportFeature::DataOriented);
                for (auto ns = candidates.crbegin(); ns != candidates.crend(); ++ns) {
                    auto transport = session->newOutgoingTransport(*ns);
                    if (transport && app->setTransport(transport))
                        break;
                    if (transport)
                        transport->releaseIfUnused();
                }
                if (!app->transport()) {
                    session->deleteLater();
                    return static_cast<XMPP::Jingle::Session *>(nullptr);
                }
                qCDebug(lcIrisJingleMedia)
                    << "Selected initial transport before peer discovery:" << app->transport()->pad()->ns();
            }

            XMPP::Jingle::FileTransfer::File file;
            file.setName(capability.reference.portableName + QStringLiteral(".encrypted"));
            file.setMediaType(QStringLiteral("application/octet-stream"));
            file.setSize(capability.wireSize);
            file.addHash(XMPP::Hash(XMPP::Hash::Sha256, capability.cipherHash));
            app->setFile(file);
            auto configureContent = [capability, session](XMPP::Jingle::FileTransfer::Application *content) {
                const auto diagnostics   = std::make_shared<MediaSendDiagnostics>();
                const auto publicationId = capability.publicationId;
                const auto sid           = [session = QPointer<XMPP::Jingle::Session>(session)] {
                    return session ? session->sid() : QString();
                };
                QObject::connect(content, &XMPP::Jingle::FileTransfer::Application::progress, content,
                                 [diagnostics, publicationId, sid](quint64 position) {
                                     if (!diagnostics->transfer.isValid())
                                         return;
                                     const quint64 progressed
                                         = position > diagnostics->offset ? position - diagnostics->offset : 0;
                                     diagnostics->sent    = std::max(diagnostics->sent, progressed);
                                     const qint64 elapsed = diagnostics->transfer.elapsed();
                                     if (elapsed - diagnostics->lastReportMs < 2000)
                                         return;
                                     diagnostics->lastReportMs = elapsed;
                                     qCInfo(lcIrisJingleMedia)
                                         << "MEDIA_DIAG send progress:" << "publication=" << publicationId
                                         << "sid=" << sid() << "wire-bytes=" << diagnostics->sent
                                         << "elapsed-ms=" << elapsed;
                                 });
                QObject::connect(
                    content, &XMPP::Jingle::FileTransfer::Application::stateChanged, content,
                    [diagnostics, publicationId, sid, content,
                     fileName = capability.reference.portableName](XMPP::Jingle::State state) {
                        if (state != XMPP::Jingle::State::Finished)
                            return;
                        const auto reason    = content->lastReason();
                        const auto condition = reason.condition();
                        const bool complete
                            = diagnostics->transfer.isValid() && diagnostics->sent >= diagnostics->expected;
                        const qint64 elapsed = diagnostics->requested.isValid() ? diagnostics->requested.elapsed() : -1;
                        if (complete && condition == XMPP::Jingle::Reason::Success) {
                            qCInfo(lcIrisJingleMedia)
                                << "Media send completed:" << "file=" << fileName << "publication=" << publicationId
                                << "sid=" << sid() << "wire-bytes=" << diagnostics->sent
                                << "expected-bytes=" << diagnostics->expected << "elapsed-ms=" << elapsed;
                        } else {
                            qCWarning(lcIrisJingleMedia)
                                << "Media send did not complete:" << "file=" << fileName
                                << "publication=" << publicationId << "sid=" << sid()
                                << "wire-bytes=" << diagnostics->sent << "expected-bytes=" << diagnostics->expected
                                << "source-ready=" << diagnostics->transfer.isValid()
                                << "reason-code=" << int(condition) << "reason=" << reason.text()
                                << "elapsed-ms=" << elapsed;
                        }
                    });
#ifdef IRIS_FT_DEFERRED_RECEIPTS
                content->setKeepTransportUntilReceipt();
#endif
                QObject::connect(
                    content, &XMPP::Jingle::FileTransfer::Application::deviceRequested, content,
                    [content, capability, sid, diagnostics](quint64 offset, std::optional<quint64> size) {
                        diagnostics->requested.start();
                        diagnostics->transfer.invalidate();
                        diagnostics->offset = offset;
                        diagnostics->sent   = 0;
                        diagnostics->expected
                            = size.value_or(capability.wireSize - std::min(offset, capability.wireSize));
                        diagnostics->lastReportMs = 0;
                        qCInfo(lcIrisJingleMedia)
                            << "MEDIA_DIAG send requested:"
                            << "publication=" << capability.publicationId << "sid=" << sid() << "offset=" << offset
                            << "length=" << (size ? QString::number(*size) : QStringLiteral("to-end"));
                        qCDebug(lcIrisJingleMedia)
                            << "Published media device requested: publication=" << capability.publicationId
                            << "sid=" << sid() << "offset=" << offset
                            << "length=" << (size ? QString::number(*size) : QStringLiteral("to-end"))
                            << "wire-size=" << capability.wireSize;
                        const bool invalidRange
                            = offset > capability.wireSize || (size && *size > capability.wireSize - offset);
                        if (invalidRange) {
                            qCWarning(lcIrisJingleMedia)
                                << "Published media range is out of bounds: publication=" << capability.publicationId;
                            content->setDevice(nullptr);
                            return;
                        }
                        // Keychain I/O is asynchronous. A synchronous lookup here
                        // used to start a nested event loop from a usrsctp callback,
                        // letting incoming DTLS packets reenter usrsctp under its lock.
                        LocalMediaStore::instance()->initializeAsync(
                            content,
                            [content = QPointer<XMPP::Jingle::FileTransfer::Application>(content), capability, offset,
                             diagnostics, sid](QString keyError) {
                                if (!content || content->state() >= XMPP::Jingle::State::Finishing)
                                    return;
                                if (!keyError.isEmpty()) {
                                    qCWarning(lcIrisJingleMedia)
                                        << "Could not initialize media key: publication=" << capability.publicationId
                                        << keyError;
                                    content->setDevice(nullptr);
                                    return;
                                }
                                QIODevice *wire  = nullptr;
                                auto      *store = LocalMediaStore::instance();
                                if (store->contains(capability.reference))
                                    wire = new MediaChunkWireStream(capability.reference, capability.chunked, content);
                                else
                                    wire = new IrisCachedMediaStream(
                                        capability.chunked,
                                        store->opaqueMediaCache(QStringLiteral("xmpp"),
                                                                irisMediaChunkIdentity(capability.chunked)),
                                        content);
                                if (!wire->open(QIODevice::ReadOnly) || !wire->seek(qint64(offset))) {
                                    qCWarning(lcIrisJingleMedia)
                                        << "Could not open/seek published media stream: publication="
                                        << capability.publicationId << "offset=" << offset
                                        << "stream-error=" << wire->errorString();
                                    wire->deleteLater();
                                    content->setDevice(nullptr);
                                    return;
                                }
                                // Each range retains its own seekable source. Iris
                                // enforces its negotiated bytesLeft range.
                                diagnostics->transfer.start();
                                qCInfo(lcIrisJingleMedia)
                                    << "MEDIA_DIAG send source ready:"
                                    << "publication=" << capability.publicationId << "sid=" << sid()
                                    << "preparation-ms="
                                    << (diagnostics->requested.isValid() ? diagnostics->requested.elapsed() : -1);
                                content->setDevice(wire);
                            });
                    });
            };
            configureContent(app);
            QObject::connect(
                session, &XMPP::Jingle::Session::newContentReceived, session, [session, capability, configureContent] {
                    for (auto *base : session->contentList()) {
                        if (!base || base->state() != XMPP::Jingle::State::Created || !base->isRemote())
                            continue;
                        if (base->pad()->ns() != XMPP::Jingle::FileTransfer::NS || base->senders() != session->role()) {
                            base->remove(XMPP::Jingle::Reason::SecurityError,
                                         QStringLiteral("Unsupported publication request"));
                            continue;
                        }
                        auto         *content = static_cast<XMPP::Jingle::FileTransfer::Application *>(base);
                        const auto    file    = content->file();
                        const auto    range   = file.range();
                        const auto    first = MediaChunkWire::chunkIndexForWireOffset(capability.chunked, range.offset);
                        const quint64 end   = range.offset + range.length;
                        const bool    alignedEnd = end == capability.wireSize
                            || end % (quint64(capability.chunked.chunkSize) + MediaChunkWire::Overhead) == 0;
                        if (!file.size() || *file.size() != capability.wireSize || !range.isValid() || !range.length
                            || range.offset >= capability.wireSize || range.length > capability.wireSize - range.offset
                            || !first || !alignedEnd
                            || range.offset % (quint64(capability.chunked.chunkSize) + MediaChunkWire::Overhead) != 0) {
                            content->remove(XMPP::Jingle::Reason::SecurityError,
                                            QStringLiteral("Invalid publication gap"));
                            continue;
                        }
                        auto accepted = file;
                        accepted.setHashes({ XMPP::Hash(XMPP::Hash::Sha256) });
                        content->setAcceptFile(accepted);
                        configureContent(content);
                        content->prepare();
                    }
                });
            session->addContent(app);
            QObject::connect(app, &XMPP::Jingle::FileTransfer::Application::stateChanged, app,
                             [id, sid = session->sid(), app](XMPP::Jingle::State status) {
                                 qCDebug(lcIrisJingleMedia)
                                     << "Published media transfer state: publication=" << id << "sid=" << sid
                                     << "state=" << int(status) << "reason=" << int(app->lastReason().condition());
                             });
            qCDebug(lcIrisJingleMedia) << "Published media session created: publication=" << id
                                       << "sid=" << session->sid();
            return session;
        });
    return cached.isValid();
}

void IrisJinglePublicationProvider::restoreCachedPublishedSessions()
{
    // The provider is attached before Client::start(). Advertise the complete
    // Jingle surface while caps are still being assembled: base Jingle, FT5,
    // registered transports, XEP-0358 and this provider's PEP +notify feature.
    if (auto *publicationManager = manager()) {
        if (auto *client = publicationManager->client()) {
            auto features = client->features();
            if (auto *jingleManager = publicationManager->jingleManager()) {
                for (const auto &feature : jingleManager->discoFeatures())
                    features.addFeature(feature);
            }
            client->setFeatures(features);
        }
    }

    if (!error_.isEmpty()) {
        qWarning().noquote() << "Could not restore durable Jingle media capabilities:" << error_;
        return;
    }
    const auto records = capabilities_.values();
    qInfo() << "Restoring durable Jingle media capabilities:" << records.size();
    for (const auto &capability : records) {
        if (capability.node == config_.jinglePubNodeName() && !cacheCapability(capability))
            qWarning().noquote() << "Could not cache durable Jingle media capability:" << capability.publicationId;
    }
}

void IrisJinglePublicationProvider::synchronizePublishedSessions()
{
    // Remote offers are discovery data, not durable local authority. Rebuild
    // the view from this connection's snapshot and buffered live events.
    ++checkGeneration_;
    publicationChecks_.clear();
    observed_.clear();
    emit publicationsChanged();
    XMPP::Jingle::PublishedSessionProvider::synchronizePublishedSessions();
}

IrisJinglePublicationProvider::PrepareResult IrisJinglePublicationProvider::prepare(IrisJingleCapability capability)
{
    if (!writable_)
        return { {}, error_.isEmpty() ? QStringLiteral("The Jingle capability store is read-only") : error_ };

    capability.node = config_.jinglePubNodeName();
    auto existing
        = std::find_if(capabilities_.cbegin(), capabilities_.cend(), [this, &capability](const auto &candidate) {
              return !retracting_.contains(candidate.publicationId) && sameCiphertext(candidate, capability);
          });
    if (existing != capabilities_.cend()) {
        capability.publicationId = existing->publicationId;
        capability.itemId        = existing->itemId;
    } else {
        capability.publicationId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        capability.itemId        = capability.publicationId;
    }
    if (const auto reason = capability.invalidReason(); !reason.isEmpty()) {
        qWarning().noquote() << "Invalid durable Jingle media capability:" << reason << "publisher=" << capability.from
                             << "note-id-present=" << !capability.noteId.isEmpty()
                             << "content-revision-present=" << !capability.contentRevision.isEmpty()
                             << "media-id=" << capability.reference.id.toString(QUuid::WithoutBraces)
                             << "representation=" << int(capability.representation)
                             << "plain-size=" << capability.reference.size
                             << "checksum-size=" << capability.reference.checksum.size()
                             << "key-size=" << capability.key.size() << "iv-size=" << capability.iv.size()
                             << "chunk-key-size=" << capability.chunked.rootKey.size()
                             << "nonce-prefix-size=" << capability.chunked.noncePrefix.size()
                             << "cipher-hash-size=" << capability.cipherHash.size()
                             << "wire-size=" << capability.wireSize;
        return { {}, QStringLiteral("Invalid durable Jingle media capability: %1").arg(reason) };
    }

    const auto old    = capabilities_.value(capability.publicationId);
    const bool hadOld = capabilities_.contains(capability.publicationId);
    LocalMediaStore::retain(capability.reference, QStringLiteral("jingle"), capability.publicationId);
    capabilities_.insert(capability.publicationId, capability);
    if (!persist()) {
        if (hadOld)
            capabilities_.insert(old.publicationId, old);
        else
            capabilities_.remove(capability.publicationId);
        return { {}, error_ };
    }
    if (!cacheCapability(capability)) {
        if (hadOld)
            capabilities_.insert(old.publicationId, old);
        else
            capabilities_.remove(capability.publicationId);
        persist();
        return { {}, QStringLiteral("Could not register the durable Jingle media capability") };
    }
    return { publication(capability), {} };
}

void IrisJinglePublicationProvider::ensurePublishedAsync(IrisJingleCapability capability)
{
    auto *publicationManager = manager();
    auto *client             = publicationManager ? publicationManager->client() : nullptr;
    if (!client || !client->isActive() || state() != State::Synchronized
        || !XMPP::Jid(capability.from).compare(client->jid()))
        return;
    const auto prepared = prepare(std::move(capability));
    if (!prepared.publication.isValid()) {
        qCWarning(lcIrisJingleMedia) << "Could not register a verified local media offer:" << prepared.error;
        return;
    }
    const auto id = prepared.publication.id();
    if (publicationChecks_.contains(id))
        return;
    publicationChecks_.insert(id);
    const auto                                   generation = checkGeneration_;
    const auto                                   epoch      = publicationEpochs_.value(id);
    const XMPP::Jingle::PublishedSessionEndpoint endpoint { XMPP::Jid(config_.jid).withResource({}),
                                                            config_.jinglePubNodeName(), true };
    auto *task = client->pubSubManager()->items(endpoint.service, endpoint.node, { id });
    task->setTimeout(qMax(1, (config_.timeoutMs + 999) / 1000));
    QObject::connect(
        task, &XMPP::Task::finished, this,
        [this, task, id, generation, epoch, endpoint, expected = prepared.publication] {
            if (generation != checkGeneration_)
                return;
            if (epoch != publicationEpochs_.value(id)) {
                publicationChecks_.remove(id);
                return;
            }
            auto *manager = this->manager();
            if (!manager || !manager->client()->isActive() || state() != State::Synchronized) {
                publicationChecks_.remove(id);
                return;
            }
            const bool absent
                = !task->success() && task->error().condition == XMPP::Stanza::Error::ErrorCond::ItemNotFound;
            if (!task->success() && !absent) {
                publicationChecks_.remove(id);
                return; // Best effort: a timeout is not authority to publish.
            }
            for (const auto &item : task->items()) {
                if (item.id() != id)
                    continue;
                const XMPP::Jingle::JinglePub observed(item.payload());
                if (!samePublicationContent(expected, observed)) {
                    withdrawPublishedSession(id);
                    publicationChecks_.remove(id);
                    qCWarning(lcIrisJingleMedia) << "Local media offer differs from its server authority:" << id;
                    return;
                }
                observed_.insert(observedKey(endpoint, id), observed);
                if (cacheCapability(capabilities_.value(id)))
                    confirmPublishedSession(id);
                publicationChecks_.remove(id);
                emit publicationsChanged();
                return;
            }
            // Only confirmed absence permits repair. The existing private
            // node/options and durable capability remain authoritative.
            const auto publish = [this, id, generation, epoch] {
                if (generation != checkGeneration_ || epoch != publicationEpochs_.value(id) || !this->manager()
                    || !this->manager()->client()->isActive() || !capabilities_.contains(id)) {
                    publicationChecks_.remove(id);
                    return;
                }
                const XMPP::PubSubOptions options {
                    { QStringLiteral("pubsub#access_model"), { QStringLiteral("whitelist") } },
                    { QStringLiteral("pubsub#persist_items"), { QStringLiteral("1") } }
                };
                auto *publishTask = this->manager()->publishSession(id, options);
                if (!publishTask) {
                    publicationChecks_.remove(id);
                    return;
                }
                publishTask->setTimeout(qMax(1, (config_.timeoutMs + 999) / 1000));
                QObject::connect(publishTask, &XMPP::Task::finished, this, [this, id, generation] {
                    if (generation == checkGeneration_)
                        publicationChecks_.remove(id);
                });
                publishTask->go(true);
            };
            if (absent && backend_) {
                backend_->ensureNodeAsync(
                    endpoint.node,
                    [this, publish, id, generation](XmppStatusResult result) {
                        if (generation != checkGeneration_)
                            return;
                        if (result.ok)
                            publish();
                        else
                            publicationChecks_.remove(id);
                    },
                    XMPP::Jingle::JINGLEPUB_NS);
            } else
                publish();
        });
    task->go(true);
}

QList<XMPP::Jingle::JinglePub> IrisJinglePublicationProvider::matchingPublications(const QByteArray &cipherHash,
                                                                                   quint64           wireSize) const
{
    QList<XMPP::Jingle::JinglePub> result;
    if (cipherHash.size() != 32)
        return result;
    QSet<QString> seen;
    for (const auto &publication : observed_) {
        if (!publication.isValid() || !publication.from().compare(XMPP::Jid(config_.jid), false))
            continue;
        XMPP::Jingle::FileTransfer::File file;
        if (!publicationFile(publication, &file) || !file.size() || *file.size() != wireSize)
            continue;
        const auto hash = sha256Hash(file.computedHashes());
        const auto key  = publication.from().full() + QLatin1Char('\n') + publication.id();
        if (!hash.isValid() || hash.data() != cipherHash || seen.contains(key))
            continue;
        seen.insert(key);
        result.append(publication);
    }
    return result;
}

QList<XMPP::Jingle::JinglePub> IrisJinglePublicationProvider::matchingPublications(const IrisChunkedMediaSource &source,
                                                                                   const QUuid &attachmentId) const
{
    const auto size = MediaChunkWire::wireSize(source.parameters);
    if (!size)
        return {};
    if (!source.wireHash.isEmpty())
        return matchingPublications(source.wireHash, *size);
    // A hash-used offer has no complete ciphertext fingerprint yet. The
    // attachment URI and geometry identify candidates, never trusted bytes:
    // each received record must authenticate with this descriptor's AEAD key.
    if (attachmentId.isNull())
        return {};
    const QUrl                     uri(QStringLiteral("urn:uuid:%1").arg(attachmentId.toString(QUuid::WithoutBraces)));
    QList<XMPP::Jingle::JinglePub> result;
    for (const auto &publication : observed_) {
        XMPP::Jingle::FileTransfer::File file;
        if (!publication.isValid() || !publication.from().compare(XMPP::Jid(config_.jid), false)
            || publication.uri() != uri || !publicationFile(publication, &file) || !file.size()
            || *file.size() != *size)
            continue;
        const auto hashes = file.hashes();
        if (std::any_of(hashes.cbegin(), hashes.cend(),
                        [](const XMPP::Hash &hash) { return hash.type() == XMPP::Hash::Sha256; }))
            result.append(publication);
    }
    return result;
}

QStringList IrisJinglePublicationProvider::publicationIdsForNote(const QString &noteId) const
{
    QStringList result;
    for (auto it = capabilities_.cbegin(); it != capabilities_.cend(); ++it) {
        if (it->node == config_.jinglePubNodeName() && it->noteId == noteId)
            result.append(it.key());
    }
    return result;
}

QSet<QString> IrisJinglePublicationProvider::publishedNoteIds() const
{
    QSet<QString> ids;
    for (const auto &capability : capabilities_) {
        if (capability.node == config_.jinglePubNodeName())
            ids.insert(capability.noteId);
    }
    return ids;
}

QHash<QString, QString> IrisJinglePublicationProvider::publicationRevisions(const QString &noteId) const
{
    QHash<QString, QString> result;
    for (const auto &id : publicationIdsForNote(noteId))
        result.insert(id, capabilities_.value(id).contentRevision);
    return result;
}

QStringList IrisJinglePublicationProvider::obsoletePublicationIds(const XmppRemoteNote          &note,
                                                                  const QHash<QString, QString> &snapshot) const
{
    QStringList result;
    if (!note.contentPresent)
        return result;
    for (const auto &id : publicationIdsForNote(note.id)) {
        const auto &capability = capabilities_.value(id);
        if (!snapshot.contains(id) || snapshot.value(id) != capability.contentRevision || retracting_.contains(id)
            || publicationChecks_.contains(id))
            continue;
        // An attachment with the same identity and content can still be served
        // after a metadata or unrelated body edit.
        const bool retained = std::any_of(note.media.cbegin(), note.media.cend(), [&](const XmppRemoteMedia &media) {
            return media.reference.id == capability.reference.id
                && (media.reference.checksum.isEmpty() || media.reference.checksum == capability.reference.checksum);
        });
        if (!retained)
            result.append(id);
    }
    return result;
}

bool IrisJinglePublicationProvider::beginRetraction(const QStringList &ids)
{
    for (const auto &id : ids) {
        if (retracting_.contains(id))
            return false;
    }
    for (const auto &id : ids) {
        retracting_.insert(id);
        ++publicationEpochs_[id];
    }
    return true;
}

void IrisJinglePublicationProvider::endRetraction(const QStringList &ids)
{
    for (const auto &id : ids)
        retracting_.remove(id);
}

QString IrisJinglePublicationProvider::publicationItemId(const QString &publicationId) const
{
    const auto it = capabilities_.constFind(publicationId);
    return it != capabilities_.cend() ? it->itemId : QString();
}

bool IrisJinglePublicationProvider::removePublication(const QString &publicationId)
{
    qCDebug(lcIrisJingleMedia) << "Removing durable Jingle publication:" << publicationId
                               << "present=" << capabilities_.contains(publicationId);
    const auto it = capabilities_.find(publicationId);
    if (it == capabilities_.end())
        return true;
    const auto old = *it;
    capabilities_.erase(it);
    ++publicationEpochs_[publicationId];
    publicationChecks_.remove(publicationId);
    forgetPublishedSession(publicationId);
    if (persist()) {
        auto *collector = MediaGarbageCollector::instance();
        QMetaObject::invokeMethod(collector, &MediaGarbageCollector::schedule, Qt::QueuedConnection);
        return true;
    }
    capabilities_.insert(publicationId, old);
    cacheCapability(old);
    return false;
}

QString IrisJinglePublicationProvider::observedKey(const XMPP::Jingle::PublishedSessionEndpoint &endpoint,
                                                   const QString                                &itemId) const
{
    return endpoint.service.full() + QLatin1Char('\n') + endpoint.node + QLatin1Char('\n') + itemId;
}

void IrisJinglePublicationProvider::publishedSessionObserved(const XMPP::Jingle::PublishedSessionEndpoint &endpoint,
                                                             const QString                                &itemId,
                                                             const XMPP::Jingle::JinglePub                &publication)
{
    ++publicationEpochs_[itemId];
    observed_.insert(observedKey(endpoint, itemId), publication);
    emit publicationsChanged();
    qCDebug(lcIrisJingleMedia) << "Jingle publication item observed: item=" << itemId
                               << "publication=" << publication.id() << "publisher=" << publication.from().full()
                               << "durable-capability=" << capabilities_.contains(publication.id());
    if (capabilities_.contains(publication.id()) && manager()) {
        const auto                                   capability = capabilities_.value(publication.id());
        const XMPP::Jingle::PublishedSessionEndpoint expected { XMPP::Jid(config_.jid).withResource({}),
                                                                capability.node, true };
        const auto                                   cached = manager()->publishedSession(publication.id());
        if (capability.node == config_.jinglePubNodeName()
            && observedKey(expected, capability.itemId) == observedKey(endpoint, itemId)
            && samePublicationContent(this->publication(capability), publication)
            && publicationFingerprint(cached) != publicationFingerprint(publication)) {
            cacheCapability(capability);
        }
        qInfo().noquote() << "Observed own durable Jingle media authority:"
                          << "publication=" << publication.id() << "item=" << itemId
                          << "publisher=" << publication.from().full()
                          << "state=" << int(manager()->publishedSessionState(publication.id()));
    }
}

void IrisJinglePublicationProvider::publishedSessionRetracted(const XMPP::Jingle::PublishedSessionEndpoint &endpoint,
                                                              const QString                                &itemId)
{
    qCDebug(lcIrisJingleMedia) << "Jingle publication retracted: item=" << itemId;
    ++publicationEpochs_[itemId];
    publicationChecks_.remove(itemId);
    observed_.remove(observedKey(endpoint, itemId));
    emit publicationsChanged();
}

void IrisJinglePublicationProvider::publishedSessionNodeInvalidated(
    const XMPP::Jingle::PublishedSessionEndpoint &endpoint, bool deleted)
{
    Q_UNUSED(endpoint)
    qCDebug(lcIrisJingleMedia) << "Jingle publication node invalidated: deleted=" << deleted;
    ++checkGeneration_;
    publicationChecks_.clear();
    observed_.clear();
    emit publicationsChanged();
}

namespace {
    QString readCapabilities(const QString &path, const XmppConfig &config, const QByteArray &key,
                             QHash<QString, IrisJingleCapability> &loaded)
    {
        if (path.isEmpty() || key.size() != SecureEnvelope::MasterKeySize)
            return QStringLiteral("The Jingle capability-store key is unavailable");
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return file.errorString();
        const auto sealed = file.readAll();
        if (file.error() != QFileDevice::NoError)
            return file.errorString();
        const auto opened = SecureEnvelope::open(sealed, key, storeContext(config));
        if (!opened)
            return opened.error.message;

        QDataStream in(opened.value);
        in.setVersion(QDataStream::Qt_5_10);
        quint32 magic   = 0;
        quint16 version = 0;
        quint32 count   = 0;
        in >> magic >> version >> count;
        if (magic != Magic || (version != LegacyVersion && version != Version) || count > MaximumSize) {
            return QStringLiteral("Unsupported Jingle capability-store format");
        }
        for (quint32 index = 0; index < count; ++index) {
            IrisJingleCapability capability;
            quint8               cipher = 0;
            in >> capability.publicationId >> capability.itemId >> capability.from >> capability.node
                >> capability.noteId >> capability.contentRevision >> capability.reference.id
                >> capability.reference.blobId >> capability.reference.originalName >> capability.reference.portableName
                >> capability.reference.mediaType >> capability.reference.size >> capability.reference.checksum
                >> capability.reference.remoteData;
            if (version == LegacyVersion) {
                in >> cipher >> capability.key >> capability.iv >> capability.cipherHash >> capability.wireSize;
                capability.representation = IrisJingleMediaRepresentation::LegacyXep0448;
            } else {
                quint8 representation = 0;
                in >> representation >> cipher >> capability.key >> capability.iv >> capability.chunked.rootKey
                    >> capability.chunked.noncePrefix >> capability.chunked.plainChecksum
                    >> capability.chunked.plainSize >> capability.chunked.chunkSize >> capability.cipherHash
                    >> capability.wireSize;
                capability.representation = IrisJingleMediaRepresentation(representation);
            }
            capability.cipher = XMPP::StatelessFileSharing::Cipher(cipher);
            if (!capability.isValid() || loaded.contains(capability.publicationId)) {
                return QStringLiteral("Corrupt Jingle capability-store record");
            }
            loaded.insert(capability.publicationId, std::move(capability));
        }
        if (in.status() != QDataStream::Ok || !in.atEnd()) {
            return QStringLiteral("Corrupt Jingle capability-store payload");
        }
        return {};
    }

    bool markRemoteMedia(const MediaReference &reference, LocalMediaReachability &marked)
    {
        const auto xml = reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray();
        if (xml.isEmpty())
            return reference.remoteData.contains(QStringLiteral("xmpp.instance"));
        const auto sharing = parseIrisFileSharing(xml);
        if (!sharing || reference.size < 0)
            return false;
        for (const auto &source : sharing->sources().items()) {
            if (source.type() != XMPP::StatelessFileSharing::Source::Type::Other)
                continue;
            const auto descriptor
                = IrisChunkedMediaSource::fromSource(source, quint64(reference.size), reference.checksum);
            if (!descriptor)
                return false;
            marked.addPartial(QStringLiteral("xmpp"), irisMediaChunkIdentity(descriptor.value.parameters), true,
                              &reference);
        }
        return true;
    }
    std::unique_ptr<MediaSource> cachedChunkSource(const MediaChunkWireParameters &parameters)
    {
        if (!parameters.isValid() || parameters.plainSize > quint64(std::numeric_limits<qint64>::max()))
            return {};
        auto cache
            = LocalMediaStore::instance()->opaqueMediaCache(QStringLiteral("xmpp"), irisMediaChunkIdentity(parameters));
        return createCompleteCachedMediaSource(cache, qint64(parameters.plainSize), parameters.chunkSize,
                                               [cache, parameters](quint64 index, QString *error) {
                                                   const auto expected
                                                       = MediaChunkWire::wireChunkSize(parameters, index);
                                                   if (!expected)
                                                       return QByteArray();
                                                   MediaChunkWireResult decoded;
                                                   const auto           wire = cache->readOnly(
                                                       index, qint64(*expected),
                                                       [&](quint64, const QByteArray &bytes) {
                                                           decoded
                                                               = MediaChunkWire::decryptChunk(parameters, index, bytes);
                                                           return bool(decoded);
                                                       },
                                                       error);
                                                   return wire.isEmpty() ? QByteArray() : decoded.value;
                                               });
    }

    std::unique_ptr<MediaSource> cachedMediaSource(const MediaReference &reference)
    {
        const auto sharing = parseIrisFileSharing(reference.remoteData.value(QStringLiteral("xmpp.sfs")).toByteArray());
        if (!sharing || reference.size <= 0)
            return {};
        for (const auto &source : sharing->sources().items()) {
            if (source.type() != XMPP::StatelessFileSharing::Source::Type::Other)
                continue;
            const auto descriptor
                = IrisChunkedMediaSource::fromSource(source, quint64(reference.size), reference.checksum);
            if (descriptor) {
                if (auto reader = cachedChunkSource(descriptor.value.parameters))
                    return reader;
            }
        }
        return {};
    }
} // namespace

void IrisJinglePublicationProvider::restoreCachedBlobs(const XmppConfig &config, QList<RemoteCacheRecord> &records)
{
    // Older snapshots may already have lost the local ID. Read the authenticated
    // publication journal once, only if a cached attachment needs it, even offline.
    if (config.omemoStatePath.isEmpty() || config.omemoStateKey.isEmpty())
        return;
    QHash<QString, QHash<QUuid, MediaReference *>> missing;
    for (auto &record : records) {
        for (auto &reference : record.media) {
            if (reference.blobId.isEmpty() && reference.checksum.size() == 32)
                missing[record.id].insert(reference.id, &reference);
        }
    }
    if (missing.isEmpty())
        return;
    const auto path = config.omemoStatePath + QStringLiteral(".iris.jinglepub");
    QHash<QString, IrisJingleCapability> capabilities;
    if (!readCapabilities(path, config, config.omemoStateKey, capabilities).isEmpty())
        return;
    const auto node = config.jinglePubNodeName();
    for (const auto &capability : std::as_const(capabilities)) {
        if (capability.node != node)
            continue;
        const auto note = missing.constFind(capability.noteId);
        if (note != missing.cend()) {
            if (auto *reference = note->value(capability.reference.id))
                XmppStoragePrivate::restoreLocalBlob(*reference, capability.reference);
        }
    }
}

void IrisJinglePublicationProvider::restorePublishedBlobs(XmppRemoteNote &note) const
{
    if (note.media.isEmpty())
        return;
    const auto ids = publicationIdsForNote(note.id);
    for (const auto &id : ids) {
        const auto &local = capabilities_.constFind(id)->reference;
        for (auto &attachment : note.media)
            XmppStoragePrivate::restoreLocalBlob(attachment.reference, local);
    }
}

void IrisJinglePublicationProvider::registerMediaRoots()
{
    registerMediaRoot({});
    // A disconnected account may still own a local publication manifest.
    QSettings settings;
    settings.beginGroup(QStringLiteral("storage-instance"));
    const auto groups = settings.childGroups();
    for (const auto &id : groups) {
        if (settings.contains(id + QStringLiteral("/storage.xmpppubsub.instanceId")))
            registerMediaRoot({ XmppStorage::storageId, id, {}, {} });
    }
}

void IrisJinglePublicationProvider::registerMediaRoot(const StorageInstance &instance)
{
    MediaGarbageCollector::instance()->registerProvider(
        instance.systemName(QStringLiteral("xmpp")),
        [instance](QObject *context, const QString &profile, std::function<void(MediaGarbageCollector::Provider)> ready) {
            MediaGarbageCollector::Provider provider;
            provider.markRemote  = markRemoteMedia;

            QSettings settings;
            instance.selectSettings(settings);
            XmppConfig      config;
            config.jid        = XmppStoragePrivate::configuredJid(settings);
            config.instanceId = settings.value(QStringLiteral("storage.xmpppubsub.instanceId")).toString();
            if (config.jid.isEmpty() || config.instanceId.isEmpty()) {
                ready(std::move(provider));
                return;
            }
            config.nodeName          = XmppStoragePrivate::configuredNodeName(settings);
            provider.storageId       = instance.systemName(XmppStorage::storageId);
            provider.activeCachePath = FileRemoteCacheStore::profileCachePath(profile, QStringLiteral("xmpppubsub"),
                                                                              XmppStoragePrivate::cacheScope(config));
            provider.manifestPath
                = XmppStoragePrivate::omemoStatePath(profile, XmppStoragePrivate::accountScope(instance, config.jid)) + QStringLiteral(".iris.jinglepub");
            if (!QFileInfo::exists(provider.manifestPath)) {
                ready(std::move(provider));
                return;
            }
            const auto keyName = XmppStoragePrivate::omemoStateKeyName(XmppStoragePrivate::accountScope(instance, config.jid));
            SecureKeyStore::readAsync(
                context, keyName,
                [provider = std::move(provider), config = std::move(config),
                 ready = std::move(ready)](CryptoResult<QByteArray> key) mutable {
                    // Some replicas are owned only by the publication journal.
                    // Keep its authenticated chunk parameters in the private inspection snapshot.
                    auto parameters       = std::make_shared<QMultiHash<QByteArray, MediaChunkWireParameters>>();
                    provider.markManifest = [path = provider.manifestPath, storageId = provider.storageId, config, key = std::move(key.value),
                                             parameters](LocalMediaReachability &marked) {
                        return markStoredMedia(
                            path, config, key, marked, [parameters](const IrisJingleCapability &capability) {
                                if (capability.representation == IrisJingleMediaRepresentation::ChunkedAnyKeep)
                                    parameters->insert(capability.reference.id.toRfc4122()
                                                           + capability.reference.checksum,
                                                       capability.chunked);
                            }, storageId);
                    };
                    provider.cachedMedia = [parameters](const MediaReference &reference) {
                        const auto candidates = parameters->values(reference.id.toRfc4122() + reference.checksum);
                        for (const auto &candidate : candidates) {
                            if (candidate.plainSize == quint64(reference.size)) {
                                if (auto reader = cachedChunkSource(candidate))
                                    return reader;
                            }
                        }
                        return std::unique_ptr<MediaSource>();
                    };
                    ready(std::move(provider));
                });
        }, cachedMediaSource);
}

QString IrisJinglePublicationProvider::markStoredMedia(const QString &path, const XmppConfig &config,
                                                       const QByteArray &key, LocalMediaReachability &marked,
                                                       const std::function<void(const IrisJingleCapability &)> &inspect,
                                                       const QString &storageId)
{
    QHash<QString, IrisJingleCapability> records;
    if (const auto error = readCapabilities(path, config, key, records); !error.isEmpty())
        return error;
    for (const auto &capability : std::as_const(records)) {
        if (marked.inspecting()) {
            if (inspect)
                inspect(capability);
            const bool active = capability.node == config.jinglePubNodeName();
            marked.setOwner(QStringLiteral("jingle"), capability.noteId, capability.publicationId,
                            active ? storageId : QString(), active ? capability.noteId : QString());
        }
        if (!marked.add(capability.reference))
            return QStringLiteral("Invalid local identity in a Jingle capability");
        if (capability.representation == IrisJingleMediaRepresentation::ChunkedAnyKeep)
            marked.addPartial(QStringLiteral("xmpp"), irisMediaChunkIdentity(capability.chunked), true,
                              &capability.reference);
    }
    return {};
}

bool IrisJinglePublicationProvider::load()
{
    if (path_.isEmpty() || encryptionKey_.size() != SecureEnvelope::MasterKeySize) {
        error_    = QStringLiteral("Invalid Jingle capability-store configuration");
        writable_ = false;
        return false;
    }
    if (!QFileInfo::exists(path_))
        return true;
    QHash<QString, IrisJingleCapability> loaded;
    error_    = readCapabilities(path_, config_, encryptionKey_, loaded);
    writable_ = error_.isEmpty();
    if (!writable_)
        return false;
    // A node change does not retire its durable publications. Keep all records
    // in the journal while registering only the currently configured node.
    for (auto &capability : loaded)
        LocalMediaStore::retain(capability.reference, QStringLiteral("jingle"), capability.publicationId);
    capabilities_ = std::move(loaded);
    return true;
}

bool IrisJinglePublicationProvider::persist()
{
    if (!writable_)
        return false;
    const auto  change = LocalMediaStore::beginManifestChange();
    QByteArray  plain;
    QDataStream out(&plain, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_5_10);
    out << Magic << Version << quint32(capabilities_.size());
    for (const auto &capability : capabilities_) {
        out << capability.publicationId << capability.itemId << capability.from << capability.node << capability.noteId
            << capability.contentRevision << capability.reference.id << capability.reference.blobId
            << capability.reference.originalName << capability.reference.portableName << capability.reference.mediaType
            << capability.reference.size << capability.reference.checksum << capability.reference.remoteData
            << quint8(capability.representation) << quint8(capability.cipher) << capability.key << capability.iv
            << capability.chunked.rootKey << capability.chunked.noncePrefix << capability.chunked.plainChecksum
            << capability.chunked.plainSize << capability.chunked.chunkSize << capability.cipherHash
            << capability.wireSize;
    }
    const auto sealed = SecureEnvelope::seal(plain, encryptionKey_, storeContext(config_));
    if (!sealed) {
        error_ = sealed.error.message;
        return false;
    }
    QDir().mkpath(QFileInfo(path_).absolutePath());
    QSaveFile file(path_);
    if (!file.open(QIODevice::WriteOnly) || file.write(sealed.value) != sealed.value.size() || !file.commit()) {
        error_ = file.errorString();
        return false;
    }
    QFile::setPermissions(path_, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    error_.clear();
    return true;
}

} // namespace AnyKeep
