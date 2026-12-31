#include "iris/irisxmppbackend.h"
#include "draftmanager.h"
#include "notemanager.h"
#include "secureenvelope.h"
#include "securekeystore.h"
#include "storage/private.h"
#include "storageprioritymodel.h"
#include "xmppsettingscontroller.h"
#include "xmppstorage.h"

#include <QScopeGuard>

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
    void independentStorageInstances()
    {
        using namespace XmppStoragePrivate;
        if (!qEnvironmentVariableIsSet("ANYKEEP_PROSODY_ISOLATED_KEYRING"))
            QSKIP("Requires the disposable D-Bus keyring in tests/run-iris-prosody.sh");
        const auto trust = QCA::CertificateCollection::fromFlatTextFile(qEnvironmentVariable("ANYKEEP_PROSODY_CA"));
        QVERIFY(!trust.certificates().isEmpty());
        QCoreApplication::setOrganizationName(QStringLiteral("AnyKeepProsodyTest"));
        QVERIFY(QSettings().isWritable());
        QString draftError;
        QVERIFY2(DraftManager::instance()->initialize(&draftError), qPrintable(draftError));
        const auto type = XmppStorage::storageId;
        const auto jidA = QStringLiteral("first@local.test");
        const auto jidB = QStringLiteral("second@local.test");
        const auto keyA = SecureEnvelope::generateMasterKey();
        const auto keyB = SecureEnvelope::generateMasterKey();
        QVERIFY(!keyA.isEmpty() && !keyB.isEmpty() && keyA != keyB);
        const auto fill = [](SettingsController *form, const QString &jid, const QString &password) {
            return form && !password.isEmpty() && form->setValue(0, jid) && form->setValue(1, password)
                && form->setValue(2, QStringLiteral("127.0.0.1")) && form->setValue(3, 15222);
        };
        {
            XmppStorage provider;
            const auto setup = provider.createInstanceSetup(&provider);
            QVERIFY(fill(setup.controller, jidA, qEnvironmentVariable("ANYKEEP_FIRST_PASSWORD")));
            QVERIFY(setup.controller->apply());
            setup.save({});
        }
        const auto written = SecureKeyStore::write(storageKeyName(jidA), keyA);
        QVERIFY2(!written, qPrintable(written.message));

        auto *manager = NoteManager::instance();
        QSet<QString> ready;
        QObject watch;
        connect(manager, &NoteManager::storageReady, &watch, [&](NoteStorage::Ptr storage) {
            ready.insert(storage->systemName());
        });
        const auto cleanup = qScopeGuard([&] { manager->unregisterStorageType(type); });
        // Use the normal instance factory and initialization flow. Only the
        // TLS trust anchor is specific to this loopback server.
        QVERIFY(manager->registerStorageType(type, [&](const StorageInstance &instance) {
            auto *backend = new IrisXmppBackend;
            auto storage = std::make_unique<XmppStorage>(nullptr, backend, nullptr, instance);
            backend->setConfig(storage->config_);
            backend->start();
            backend->createClient();
            backend->tlsHandler_->tls()->setTrustedCertificates(trust);
            return storage;
        }));
        StoragePriorityModel options;
        auto *form = qobject_cast<XmppSettingsController *>(options.beginSetup(type));
        QVERIFY(fill(form, jidB, qEnvironmentVariable("ANYKEEP_SECOND_PASSWORD")));
        QCOMPARE(options.addInstance(type, QStringLiteral("Second"), {}, false), QString());
        const auto idB = options.priorityList().last();
        QVERIFY(idB != type && !manager->storage(idB));
        QVERIFY(!SecureKeyStore::write(storageKeyName(idB + QLatin1Char(':') + jidB), keyB));
        QCOMPARE(options.applyInstances(), QString());
        auto a = manager->storage(type);
        auto b = manager->storage(idB);
        QVERIFY(a && b && a != b);
        auto *left = static_cast<XmppStorage *>(a.data());
        auto *right = static_cast<XmppStorage *>(b.data());
        QVERIFY(left->config_.jid == jidA && right->config_.jid == jidB);
        QVERIFY(left->config_.masterKey == keyA && right->config_.masterKey == keyB);
        QVERIFY(left->config_.omemoStateKey != right->config_.omemoStateKey);
        QVERIFY(left->config_.omemoStatePath != right->config_.omemoStatePath);
        QVERIFY(cacheScope(left->config_) != cacheScope(right->config_));
        QTRY_VERIFY_WITH_TIMEOUT(ready.contains(type) && ready.contains(idB), 60000);

        const auto save = [](NoteStorage *storage) {
            auto note = storage->createNote();
            note.setTitle(QStringLiteral("Same title"));
            note.setText(QUuid::createUuid().toString(), Note::Markdown);
            return storage->saveNoteAsync(note);
        };
        auto *saveA = save(a);
        auto *saveB = save(b);
        QTRY_VERIFY_WITH_TIMEOUT(saveA->isFinished() && saveB->isFinished(), 60000);
        QVERIFY2(saveA->state() == StorageJob::Succeeded, qPrintable(saveA->error().message));
        QVERIFY2(saveB->state() == StorageJob::Succeeded, qPrintable(saveB->error().message));
        const auto noteA = saveA->result().id();
        const auto noteB = saveB->result().id();
        QVERIFY(!noteA.isEmpty() && !noteB.isEmpty() && noteA != noteB);
        QVERIFY(saveA->result().text() != saveB->result().text());

        // Independent remote reads cannot be satisfied by either storage's cache.
        QTemporaryDir readers;
        QVERIFY(readers.isValid());
        auto connectReader = [&](IrisXmppBackend &reader, XmppConfig config) {
            config.resource = config.originId = config.instanceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
            config.omemoStatePath = readers.filePath(config.originId);
            config.omemoStateKey = SecureEnvelope::generateMasterKey();
            reader.setConfig(config);
            reader.start();
            reader.createClient();
            reader.tlsHandler_->tls()->setTrustedCertificates(trust);
            return run<XmppStatusResult>([&](auto cb) { reader.probeAsync(cb); });
        };
        IrisXmppBackend readerA, readerB;
        const auto onlineA = connectReader(readerA, left->config_);
        QVERIFY2(onlineA.ok, qPrintable(onlineA.error));
        const auto onlineB = connectReader(readerB, right->config_);
        QVERIFY2(onlineB.ok, qPrintable(onlineB.error));
        const auto checkRemote = [&](IrisXmppBackend &reader, const Note &expected) {
            const auto list = run<XmppListResult>([&](auto cb) { reader.listNotesAsync(cb); });
            QVERIFY2(list.ok, qPrintable(list.error));
            QCOMPARE(list.notes.size(), 1);
            QCOMPARE(list.notes.first().id, expected.id());
            const auto loaded = run<XmppNoteResult>([&](auto cb) { reader.getNoteAsync(expected.id(), cb); });
            QVERIFY2(loaded.ok, qPrintable(loaded.error));
            QVERIFY(loaded.note.content == expected.text());
        };
        checkRemote(readerA, saveA->result());
        checkRemote(readerB, saveB->result());
        QVERIFY(a->note(noteB).isNull() && b->note(noteA).isNull());

        ready.remove(idB);
        QCOMPARE(options.detachInstance(idB, true), QString());
        QVERIFY(!b && manager->storage(type) == a);
        auto changed = saveA->result();
        changed.setText(QUuid::createUuid().toString(), Note::Markdown);
        auto *update = a->saveNoteAsync(changed);
        QTRY_VERIFY_WITH_TIMEOUT(update->isFinished(), 60000);
        QVERIFY2(update->state() == StorageJob::Succeeded, qPrintable(update->error().message));
        checkRemote(readerA, update->result());
        QCOMPARE(options.addInstance(idB, {}, {}, true), QString());
        QTRY_VERIFY_WITH_TIMEOUT(ready.contains(idB), 60000);
        b = manager->storage(idB);
        QVERIFY(b && manager->storage(type) == a);
        auto *restored = b->loadNoteAsync(noteB);
        QTRY_VERIFY_WITH_TIMEOUT(restored->isFinished(), 60000);
        QVERIFY2(restored->state() == StorageJob::Succeeded, qPrintable(restored->error().message));
        const auto remoteB = run<XmppNoteResult>([&](auto cb) { readerB.getNoteAsync(noteB, cb); });
        QVERIFY(remoteB.ok && remoteB.note.content == restored->result().text());
        QVERIFY(b->note(noteA).isNull());

        // Require fresh inbound events after reattachment, not a cached body.
        XmppRemoteNote inbound;
        inbound.title = QStringLiteral("Remote");
        inbound.content = QUuid::createUuid().toString();
        inbound.modified = QDateTime::currentDateTimeUtc();
        const auto created = run<XmppNoteResult>([&](auto cb) { readerB.saveNoteAsync(inbound, cb); });
        QVERIFY2(created.ok, qPrintable(created.error));
        const auto id = created.note.id;
        QTRY_VERIFY_WITH_TIMEOUT(!b->note(id).isNull(), 15000);
        QVERIFY(a->note(id).isNull());
        auto *incoming = b->loadNoteAsync(id);
        QTRY_VERIFY_WITH_TIMEOUT(incoming->isFinished(), 30000);
        QVERIFY2(incoming->state() == StorageJob::Succeeded, qPrintable(incoming->error().message));
        QVERIFY(incoming->result().text() == inbound.content);
        const auto removed = run<XmppStatusResult>([&](auto cb) { readerB.deleteNoteAsync(id, cb); });
        QVERIFY2(removed.ok, qPrintable(removed.error));
        QTRY_VERIFY_WITH_TIMEOUT(b->note(id).isNull(), 15000);
        QVERIFY(a->note(id).isNull() && a->note(noteA).text() == changed.text());
        checkRemote(readerA, update->result());
        checkRemote(readerB, restored->result());
        readerB.shutdown();
        readerA.shutdown();
    }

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
