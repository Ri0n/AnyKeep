#include "localmediastore.h"
#include "mediachunkwire.h"
#include "mediachunkwirestream.h"
#include "mediasource.h"
#include "secureenvelope.h"
#include "securekeystore.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QtTest>

#include <cstring>

using namespace AnyKeep;

Q_DECLARE_METATYPE(AnyKeep::AeadContext)

namespace {
class MemoryMediaSource final : public MediaSource {
public:
    explicit MemoryMediaSource(QByteArray bytes) : bytes_(std::move(bytes)) {}

    bool open(QString *error) override
    {
        opened_ = true;
        if (error)
            error->clear();
        return true;
    }

    void close() override { opened_ = false; }
    qint64 size() const override { return bytes_.size(); }

    qint64 read(qint64 offset, char *data, qint64 maxSize, QString *error) override
    {
        if (!opened_ || offset < 0 || maxSize < 0 || offset > bytes_.size() || (!data && maxSize > 0)) {
            if (error)
                *error = QStringLiteral("Invalid memory media read");
            return -1;
        }
        const qint64 count = qMin(maxSize, qint64(bytes_.size()) - offset);
        if (count > 0)
            std::memcpy(data, bytes_.constData() + offset, size_t(count));
        if (error)
            error->clear();
        return count;
    }

private:
    QByteArray bytes_;
    bool       opened_ { false };
};
} // namespace

class SecureEnvelopeTest : public QObject {
    Q_OBJECT

private slots:
    void domainsProduceDifferentKeys();
    void contextIsAuthenticated_data();
    void contextIsAuthenticated();
    void rawAeadRoundTrip();
    void explicitNonceIsDeterministic();
    void privateNotesProfileRoundTrip();
    void mediaChunkWireRoundTripAndMapping();
    void mediaChunkWireStreamIsSeekableAndStable();
    void mediaStoreAsyncInitializationIsDeferredAndContextBound();
    void secureKeyStoreInvalidWritesAreDeferredAndContextBound();
    void mediaChunkWireRejectsTamperingAndWrongIndex();
    void mediaChunkWireRepresentsEmptyFile();
    void recoveryKeyRoundTrip();
    void rejectsRecoveryKeyTypo();
    void opensLargeEnvelope();
};

void SecureEnvelopeTest::domainsProduceDifferentKeys()
{
    const auto master = SecureEnvelope::generateMasterKey();
    QCOMPARE(master.size(), SecureEnvelope::MasterKeySize);
    const auto draft   = SecureEnvelope::deriveKey(master, KeyDomain::LocalDraft);
    const auto index   = SecureEnvelope::deriveKey(master, KeyDomain::StorageIndex);
    const auto content = SecureEnvelope::deriveKey(master, KeyDomain::StorageContent);
    const auto media   = SecureEnvelope::deriveKey(master, KeyDomain::RemoteMediaChunk,
                                                   KeyDerivationProfile::PrivateNotes);
    QCOMPARE(draft.size(), SecureEnvelope::MasterKeySize);
    QCOMPARE(media.size(), SecureEnvelope::MasterKeySize);
    QVERIFY(draft != index);
    QVERIFY(index != content);
    QVERIFY(draft != content);
    QVERIFY(media != SecureEnvelope::deriveKey(master, KeyDomain::StorageContent,
                                               KeyDerivationProfile::PrivateNotes));
}

void SecureEnvelopeTest::contextIsAuthenticated_data()
{
    QTest::addColumn<AeadContext>("changed");
    const AeadContext base { KeyDomain::StorageIndex, QStringLiteral("urn:xmpp:private-notes:index:0"),
                             QStringLiteral("note-1"), 1, QStringLiteral("index") };
    auto              context = base;
    context.domain            = KeyDomain::StorageContent;
    QTest::newRow("domain") << context;
    context           = base;
    context.container = QStringLiteral("urn:xmpp:private-notes:content:0");
    QTest::newRow("container") << context;
    context        = base;
    context.itemId = QStringLiteral("note-2");
    QTest::newRow("item-id") << context;
    context        = base;
    context.schema = 2;
    QTest::newRow("schema") << context;
    context      = base;
    context.kind = QStringLiteral("content");
    QTest::newRow("kind") << context;
}

void SecureEnvelopeTest::contextIsAuthenticated()
{
    QFETCH(AeadContext, changed);
    const auto        key = SecureEnvelope::generateMasterKey();
    const AeadContext original { KeyDomain::StorageIndex, QStringLiteral("urn:xmpp:private-notes:index:0"),
                                 QStringLiteral("note-1"), 1, QStringLiteral("index") };
    auto              encrypted = SecureEnvelope::seal(QByteArrayLiteral("secret"), key, original);
    QVERIFY(encrypted);
    auto opened = SecureEnvelope::open(encrypted.value, key, changed);
    QVERIFY(!opened);
    QCOMPARE(opened.error.code, CryptoError::AuthenticationFailed);
}

void SecureEnvelopeTest::rawAeadRoundTrip()
{
    const auto key = SecureEnvelope::generateMasterKey();
    const auto encrypted
        = SecureEnvelope::encryptAead(QByteArrayLiteral("portable plaintext"), key, KeyDomain::StorageIndex);
    QVERIFY2(encrypted, qPrintable(encrypted.error.message));
    QCOMPARE(encrypted.value.nonce.size(), SecureEnvelope::AeadNonceSize);
    QCOMPARE(encrypted.value.tag.size(), SecureEnvelope::AeadTagSize);
    const auto opened = SecureEnvelope::decryptAead(encrypted.value, key, KeyDomain::StorageIndex);
    QVERIFY2(opened, qPrintable(opened.error.message));
    QCOMPARE(opened.value, QByteArrayLiteral("portable plaintext"));
    const auto wrongDomain = SecureEnvelope::decryptAead(encrypted.value, key, KeyDomain::StorageContent);
    QVERIFY(!wrongDomain);
    QCOMPARE(wrongDomain.error.code, CryptoError::AuthenticationFailed);
}

void SecureEnvelopeTest::explicitNonceIsDeterministic()
{
    const auto key = SecureEnvelope::generateMasterKey();
    const QByteArray nonce = QByteArray::fromHex("0102030405060708090a0b0c");
    const QByteArray plain("same immutable representation");
    const auto first = SecureEnvelope::encryptAeadWithNonce(plain, key, KeyDomain::RemoteMediaChunk,
                                                            KeyDerivationProfile::PrivateNotes, nonce);
    const auto second = SecureEnvelope::encryptAeadWithNonce(plain, key, KeyDomain::RemoteMediaChunk,
                                                             KeyDerivationProfile::PrivateNotes, nonce);
    QVERIFY2(first, qPrintable(first.error.message));
    QVERIFY2(second, qPrintable(second.error.message));
    QCOMPARE(first.value.nonce, nonce);
    QCOMPARE(first.value.cipherText, second.value.cipherText);
    QCOMPARE(first.value.tag, second.value.tag);

    auto changedNonce = nonce;
    changedNonce[changedNonce.size() - 1] ^= char(1);
    const auto changed = SecureEnvelope::encryptAeadWithNonce(plain, key, KeyDomain::RemoteMediaChunk,
                                                              KeyDerivationProfile::PrivateNotes, changedNonce);
    QVERIFY2(changed, qPrintable(changed.error.message));
    QVERIFY(first.value.cipherText != changed.value.cipherText || first.value.tag != changed.value.tag);

    const auto opened = SecureEnvelope::decryptAead(first.value, key, KeyDomain::RemoteMediaChunk,
                                                    KeyDerivationProfile::PrivateNotes);
    QVERIFY2(opened, qPrintable(opened.error.message));
    QCOMPARE(opened.value, plain);
}

void SecureEnvelopeTest::privateNotesProfileRoundTrip()
{
    const auto key       = SecureEnvelope::generateMasterKey();
    const auto encrypted = SecureEnvelope::encryptAead(QByteArrayLiteral("portable plaintext"), key,
                                                       KeyDomain::StorageIndex, KeyDerivationProfile::PrivateNotes);
    QVERIFY2(encrypted, qPrintable(encrypted.error.message));
    const auto opened = SecureEnvelope::decryptAead(encrypted.value, key, KeyDomain::StorageIndex,
                                                    KeyDerivationProfile::PrivateNotes);
    QVERIFY2(opened, qPrintable(opened.error.message));
    QCOMPARE(opened.value, QByteArrayLiteral("portable plaintext"));
    QVERIFY(SecureEnvelope::keyId(key, KeyDerivationProfile::PrivateNotes) != SecureEnvelope::keyId(key));

    const auto recovery = SecureEnvelope::encodeRecoveryKey(key, KeyDerivationProfile::PrivateNotes);
    QVERIFY(recovery.startsWith(QStringLiteral("private-notes-key-v1:")));
    QVERIFY(SecureEnvelope::decodeRecoveryKey(recovery, KeyDerivationProfile::PrivateNotes));
    QVERIFY(!SecureEnvelope::decodeRecoveryKey(recovery));
}

void SecureEnvelopeTest::mediaChunkWireRoundTripAndMapping()
{
    QByteArray plain(2500, Qt::Uninitialized);
    for (int i = 0; i < plain.size(); ++i)
        plain[i] = char(i % 251);
    const auto checksum  = QCryptographicHash::hash(plain, QCryptographicHash::Sha256);
    const auto generated = MediaChunkWire::generate(plain.size(), checksum, 1024);
    QVERIFY(generated);
    const auto parameters = *generated;
    QCOMPARE(parameters.chunkCount(), quint64(3));

    const auto totalWireSize = MediaChunkWire::wireSize(parameters);
    QVERIFY(totalWireSize);
    QCOMPARE(*totalWireSize, quint64(2740));
    const auto offset0 = MediaChunkWire::wireChunkOffset(parameters, 0);
    const auto offset1 = MediaChunkWire::wireChunkOffset(parameters, 1);
    const auto offset2 = MediaChunkWire::wireChunkOffset(parameters, 2);
    QVERIFY(offset0);
    QVERIFY(offset1);
    QVERIFY(offset2);
    QCOMPARE(*offset0, quint64(0));
    QCOMPARE(*offset1, quint64(1104));
    QCOMPARE(*offset2, quint64(2208));
    const auto firstWireChunkSize = MediaChunkWire::wireChunkSize(parameters, 0);
    const auto lastWireChunkSize  = MediaChunkWire::wireChunkSize(parameters, 2);
    QVERIFY(firstWireChunkSize);
    QVERIFY(lastWireChunkSize);
    QCOMPARE(*firstWireChunkSize, quint64(1104));
    QCOMPARE(*lastWireChunkSize, quint64(532));

    QByteArray wire;
    QByteArray restored;
    for (quint64 index = 0; index < parameters.chunkCount(); ++index) {
        const auto actual = MediaChunkWire::plainChunkSize(parameters, index);
        QVERIFY(actual);
        const QByteArray plainChunk = plain.mid(qsizetype(index * parameters.chunkSize), *actual);
        const auto encrypted = MediaChunkWire::encryptChunk(parameters, index, plainChunk);
        QVERIFY2(encrypted, qPrintable(encrypted.error));
        const auto repeated = MediaChunkWire::encryptChunk(parameters, index, plainChunk);
        QVERIFY2(repeated, qPrintable(repeated.error));
        QCOMPARE(repeated.value, encrypted.value);
        wire.append(encrypted.value);
        const auto decrypted = MediaChunkWire::decryptChunk(parameters, index, encrypted.value);
        QVERIFY2(decrypted, qPrintable(decrypted.error));
        restored.append(decrypted.value);
    }
    QCOMPARE(restored, plain);
    QCOMPARE(quint64(wire.size()), *totalWireSize);

    const auto index0End = MediaChunkWire::chunkIndexForWireOffset(parameters, 1103);
    const auto index1    = MediaChunkWire::chunkIndexForWireOffset(parameters, 1104);
    const auto indexLast = MediaChunkWire::chunkIndexForWireOffset(parameters, quint64(wire.size() - 1));
    QVERIFY(index0End);
    QVERIFY(index1);
    QVERIFY(indexLast);
    QCOMPARE(*index0End, quint64(0));
    QCOMPARE(*index1, quint64(1));
    QCOMPARE(*indexLast, quint64(2));
    QVERIFY(!MediaChunkWire::chunkIndexForWireOffset(parameters, quint64(wire.size())));
}

void SecureEnvelopeTest::mediaChunkWireStreamIsSeekableAndStable()
{
    QByteArray plain(2500, Qt::Uninitialized);
    for (int i = 0; i < plain.size(); ++i)
        plain[i] = char(17 + (i % 101));
    const auto generated
        = MediaChunkWire::generate(plain.size(), QCryptographicHash::hash(plain, QCryptographicHash::Sha256), 1024);
    QVERIFY(generated);
    const auto parameters = *generated;

    MediaChunkWireStream sequential(std::make_unique<MemoryMediaSource>(plain), parameters);
    QVERIFY2(sequential.open(QIODevice::ReadOnly), qPrintable(sequential.errorString()));
    const QByteArray wire = sequential.readAll();
    QCOMPARE(wire.size(), sequential.size());
    QCOMPARE(sequential.completedWireSha256(), QCryptographicHash::hash(wire, QCryptographicHash::Sha256));

    MediaChunkWireStream ranged(std::make_unique<MemoryMediaSource>(plain), parameters);
    QVERIFY2(ranged.open(QIODevice::ReadOnly), qPrintable(ranged.errorString()));
    const qint64 firstSpan = qint64(parameters.chunkSize + MediaChunkWire::Overhead);
    QVERIFY(ranged.seek(firstSpan - 19));
    const QByteArray slice = ranged.read(73);
    QCOMPARE(slice, wire.mid(qsizetype(firstSpan - 19), 73));
    QVERIFY(ranged.completedWireSha256().isEmpty());

    QVERIFY(ranged.seek(0));
    QCOMPARE(ranged.read(97), wire.left(97));
    QVERIFY(ranged.completedWireSha256().isEmpty());
}

void SecureEnvelopeTest::mediaStoreAsyncInitializationIsDeferredAndContextBound()
{
    // No platform keychain is needed: an injected master key exercises the
    // already-initialized fast path used by an active publication transfer.
    LocalMediaStore store({}, QByteArray(SecureEnvelope::MasterKeySize, 'k'));
    QObject         receiver;
    int             called = 0;
    QString         error = QStringLiteral("not called");

    store.initializeAsync(&receiver, [&](QString result) {
        ++called;
        error = std::move(result);
    });
    QCOMPARE(called, 0);
    QCoreApplication::processEvents();
    QCOMPARE(called, 1);
    QVERIFY(error.isEmpty());

    // Queued work must not outlive the Jingle content that requested it.
    auto abandoned = std::make_unique<QObject>();
    store.initializeAsync(abandoned.get(), [&](QString) { ++called; });
    abandoned.reset();
    QCoreApplication::processEvents();
    QCOMPARE(called, 1);
}

void SecureEnvelopeTest::secureKeyStoreInvalidWritesAreDeferredAndContextBound()
{
    QObject context;
    int called = 0;
    CryptoError observed;
    SecureKeyStore::writeAsync(&context, QStringLiteral("test-key"), QByteArray(7, 'x'),
                               [&](CryptoError error) {
                                   ++called;
                                   observed = std::move(error);
                               });
    // Errors from the facade are delivered through the context event loop,
    // just like results returned by the real platform keychain.
    QCOMPARE(called, 0);
    QTRY_COMPARE(called, 1);
    QCOMPARE(observed.code, CryptoError::InvalidArgument);

    auto abandoned = std::make_unique<QObject>();
    SecureKeyStore::writeAsync(abandoned.get(), QStringLiteral("test-key"), {},
                               [&](CryptoError) { ++called; });
    abandoned.reset();
    QCoreApplication::processEvents();
    QCOMPARE(called, 1);

    SecureKeyStore::writePasswordAsync(&context, {}, QStringLiteral("test-key"), QStringLiteral("secret"),
                                       [&](CryptoError error) {
                                           ++called;
                                           QCOMPARE(error.code, CryptoError::InvalidArgument);
                                       });
    QCOMPARE(called, 1);
    QTRY_COMPARE(called, 2);
}

void SecureEnvelopeTest::mediaChunkWireRejectsTamperingAndWrongIndex()
{
    const QByteArray plain(2048, 'm');
    const auto generated
        = MediaChunkWire::generate(plain.size(), QCryptographicHash::hash(plain, QCryptographicHash::Sha256), 1024);
    QVERIFY(generated);
    const auto parameters = *generated;
    const auto first      = MediaChunkWire::encryptChunk(parameters, 0, plain.left(1024));
    QVERIFY2(first, qPrintable(first.error));

    auto tampered = first.value;
    tampered[tampered.size() / 2] ^= char(1);
    QVERIFY(!MediaChunkWire::decryptChunk(parameters, 0, tampered));

    // Full records have the same byte length, but a record is bound to its
    // chunk index through both nonce selection and the encrypted context.
    QVERIFY(!MediaChunkWire::decryptChunk(parameters, 1, first.value));

    auto wrongIdentity = parameters;
    wrongIdentity.plainChecksum[0] ^= char(1);
    QVERIFY(!MediaChunkWire::decryptChunk(wrongIdentity, 0, first.value));
}

void SecureEnvelopeTest::mediaChunkWireRepresentsEmptyFile()
{
    const QByteArray checksum  = QCryptographicHash::hash(QByteArray(), QCryptographicHash::Sha256);
    const auto       generated = MediaChunkWire::generate(0, checksum, 1024);
    QVERIFY(generated);
    const auto parameters = *generated;
    QCOMPARE(parameters.chunkCount(), quint64(1));
    const auto totalWireSize = MediaChunkWire::wireSize(parameters);
    QVERIFY(totalWireSize);
    QCOMPARE(*totalWireSize, quint64(MediaChunkWire::Overhead));
    const auto encrypted = MediaChunkWire::encryptChunk(parameters, 0, {});
    QVERIFY2(encrypted, qPrintable(encrypted.error));
    QCOMPARE(encrypted.value.size(), qsizetype(MediaChunkWire::Overhead));
    const auto decrypted = MediaChunkWire::decryptChunk(parameters, 0, encrypted.value);
    QVERIFY2(decrypted, qPrintable(decrypted.error));
    QVERIFY(decrypted.value.isEmpty());
}

void SecureEnvelopeTest::recoveryKeyRoundTrip()
{
    const auto key     = SecureEnvelope::generateMasterKey();
    const auto encoded = SecureEnvelope::encodeRecoveryKey(key);
    QVERIFY(encoded.startsWith(QStringLiteral("anykeep-key-v1:")));
    auto decoded = SecureEnvelope::decodeRecoveryKey(encoded);
    QVERIFY(decoded);
    QCOMPARE(decoded.value, key);
}

void SecureEnvelopeTest::rejectsRecoveryKeyTypo()
{
    auto encoded = SecureEnvelope::encodeRecoveryKey(SecureEnvelope::generateMasterKey());
    QVERIFY(!encoded.isEmpty());
    encoded[encoded.size() - 1] = encoded.back() == QLatin1Char('0') ? QLatin1Char('1') : QLatin1Char('0');
    QVERIFY(!SecureEnvelope::decodeRecoveryKey(encoded));
}

void SecureEnvelopeTest::opensLargeEnvelope()
{
    const auto        key = SecureEnvelope::generateMasterKey();
    const AeadContext context { KeyDomain::OmemoState, QStringLiteral("xmpp-omemo"),
                                QStringLiteral("account@example.org"), 1, QStringLiteral("state") };
    QByteArray        plainText(16467, '\0');
    for (int i = 0; i < plainText.size(); ++i)
        plainText[i] = char(i % 251);

    const auto sealed = SecureEnvelope::seal(plainText, key, context);
    QVERIFY2(sealed, qPrintable(sealed.error.message));
    const auto opened = SecureEnvelope::open(sealed.value, key, context);
    QVERIFY2(opened, qPrintable(opened.error.message));
    QCOMPARE(opened.value, plainText);

    QBuffer device;
    device.setData(sealed.value);
    QVERIFY(device.open(QIODevice::ReadOnly));
    QVERIFY(SecureEnvelope::verify(device, key, context));
    device.close();

    // Both readers must enforce the same outer framing.
    for (const auto &malformed : { sealed.value.chopped(1), sealed.value + 'x' }) {
        QVERIFY(!SecureEnvelope::open(malformed, key, context));
        device.setData(malformed);
        QVERIFY(device.open(QIODevice::ReadOnly));
        QVERIFY(!SecureEnvelope::verify(device, key, context));
        device.close();
    }
}

QTEST_GUILESS_MAIN(SecureEnvelopeTest)
#include "secureenvelope_test.moc"
