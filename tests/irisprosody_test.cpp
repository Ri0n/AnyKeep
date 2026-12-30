#include "iris/irisxmppbackend.h"
#include "secureenvelope.h"

#include <QtCrypto>
#include <QtTest>
#include <iris/xmpp.h>
#include <iris/xmpp_client.h>
#include <iris/xmpp_resourcelist.h>

#include <memory>
#include <optional>

namespace AnyKeep {

class IrisProsodyTest : public QObject {
    Q_OBJECT

    // Keep pending results alive even if the test times out during shutdown.
    template<typename Result, typename Start> static Result run(Start start)
    {
        auto result = std::make_shared<std::optional<Result>>();
        start([result](Result value) { *result = std::move(value); });
        if (!QTest::qWaitFor([&] { return result->has_value(); }, 60000)) {
            Result timeout;
            timeout.error = QStringLiteral("Timed out waiting for the Iris backend");
            return timeout;
        }
        return std::move(**result);
    }

    static bool seesNegativePriority(const IrisXmppBackend &peer, const QString &resource)
    {
        for (const auto &entry : peer.client_->resourceList()) {
            if (entry.name() == resource)
                return entry.priority() == -1;
        }
        return false;
    }

private slots:
    void recoverKeyAndSyncNotes()
    {
        if (!qEnvironmentVariableIsSet("ANYKEEP_PROSODY_CA"))
            QSKIP("Run via tests/run-iris-prosody.sh with a disposable account");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto trust = QCA::CertificateCollection::fromFlatTextFile(qEnvironmentVariable("ANYKEEP_PROSODY_CA"));
        QVERIFY(!trust.certificates().isEmpty());
        const auto jid = QStringLiteral("notes@local.test");
        auto profile = [&](const QString &resource) {
            XmppConfig config;
            config.jid            = jid;
            config.host           = QStringLiteral("127.0.0.1");
            config.port           = 15222;
            config.password       = qEnvironmentVariable("ANYKEEP_PROSODY_PASSWORD");
            config.instanceId     = resource;
            config.resource       = resource;
            config.originId       = resource;
            config.omemoStatePath = dir.path() + '/' + resource;
            config.omemoStateKey  = SecureEnvelope::generateMasterKey();
            config.masterKey      = SecureEnvelope::generateMasterKey();
            return config;
        };
        auto startPeer = [&](IrisXmppBackend &peer, const XmppConfig &config) {
            peer.setConfig(config);
            peer.start();
            peer.createClient();
            peer.tlsHandler_->tls()->setTrustedCertificates(trust);
            return run<XmppStatusResult>([&](auto callback) { peer.probeAsync(callback); });
        };

        const auto publisher = profile(QStringLiteral("publisher"));
        auto       reader    = profile(QStringLiteral("reader"));
        IrisXmppBackend first, second;
        const auto firstReady = startPeer(first, publisher);
        QVERIFY2(firstReady.ok, qPrintable(firstReady.error));
        const auto secondReady = startPeer(second, reader);
        QVERIFY2(secondReady.ok, qPrintable(secondReady.error));
        QTRY_VERIFY(seesNegativePriority(second, publisher.resource));
        QTRY_VERIFY(seesNegativePriority(first, reader.resource));

        const auto publisherId = first.ownOmemoDevice().keyId;
        const auto readerId    = second.ownOmemoDevice().keyId;
        QVERIFY(!publisherId.isEmpty() && !readerId.isEmpty() && publisherId != readerId);
        connect(&first, &XmppBackend::keySyncTrustRequested, &first,
                [&first, readerId](const QString &id, const QByteArray &identity) {
                    if (identity == readerId)
                        first.approveKeySyncRequest(id);
                    else
                        first.rejectKeySyncRequest(id);
                });
        const auto trusted = run<XmppStatusResult>([&](auto callback) {
            second.trustOwnOmemoDeviceAsync(publisherId, callback);
        });
        QVERIFY2(trusted.ok, qPrintable(trusted.error));
        const auto audit = run<XmppKeyAuditResult>([&](auto callback) { second.auditStorageKeysAsync(callback); });
        QVERIFY2(audit.ok && audit.error.isEmpty(), qPrintable(audit.error));
        QVERIFY(audit.onlineResources.contains(publisher.resource));
        QByteArray recovered;
        for (const auto &candidate : audit.candidates) {
            if (!candidate.local && candidate.resource == jid + '/' + publisher.resource)
                recovered = candidate.key;
        }
        QVERIFY(!recovered.isEmpty() && recovered == publisher.masterKey && recovered != reader.masterKey);
        second.shutdown();

        // Install only the key received over OMEMO. Require a live PEP event
        // before fetching each revision, with no reconnect or list refresh.
        reader.masterKey = recovered;
        QStringList events, retractions;
        IrisXmppBackend receiver;
        const auto ready = startPeer(receiver, reader);
        QVERIFY2(ready.ok, qPrintable(ready.error));
        connect(&receiver, &XmppBackend::remoteNotePublished, &receiver,
                [&](const XmppRemoteNote &note) { events.append(note.id); });
        connect(&receiver, &XmppBackend::remoteNoteRetracted, &receiver,
                [&](const QString &id) { retractions.append(id); });
        XmppRemoteNote note;
        for (int i = 0; i < 2; ++i) {
            note.title    = QStringLiteral("Fixture");
            note.content  = QUuid::createUuid().toString();
            note.modified = QDateTime::currentDateTimeUtc().addSecs(i);
            events.clear();
            const auto saved = run<XmppNoteResult>([&](auto callback) { first.saveNoteAsync(note, callback); });
            QVERIFY2(saved.ok, qPrintable(saved.error));
            if (i > 0)
                QCOMPARE(saved.note.id, note.id);
            QTRY_VERIFY_WITH_TIMEOUT(events.contains(saved.note.id), 15000);
            const auto loaded = run<XmppNoteResult>([&](auto callback) {
                receiver.getNoteAsync(saved.note.id, callback);
            });
            QVERIFY2(loaded.ok, qPrintable(loaded.error));
            QVERIFY(loaded.note.content == note.content);
            note = saved.note;
        }
        const auto removed = run<XmppStatusResult>([&](auto callback) { first.deleteNoteAsync(note.id, callback); });
        QVERIFY2(removed.ok, qPrintable(removed.error));
        QTRY_VERIFY_WITH_TIMEOUT(retractions.contains(note.id), 15000);
        receiver.shutdown();
        first.shutdown();
    }
};

} // namespace AnyKeep

using AnyKeep::IrisProsodyTest;
QTEST_MAIN(IrisProsodyTest)
#include "irisprosody_test.moc"
