#include "secureenvelope.h"

#include <QtCrypto>

#include <QBuffer>
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QThread>
#include <QtPlugin>

#ifdef QCA_STATIC
#ifdef Q_OS_WIN
Q_IMPORT_PLUGIN(qca_wincrypto)
Q_IMPORT_PLUGIN(qca_wingss)
#else
Q_IMPORT_PLUGIN(qca_ossl)
#endif
Q_IMPORT_PLUGIN(qca_cyrus_sasl)
#endif

namespace AnyKeep {
namespace {
    constexpr quint32 EnvelopeMagic   = 0x514e5345; // QNSE
    constexpr quint16 EnvelopeVersion = 1;
    constexpr quint32 AadMagic        = 0x514e4144; // QNAD
    constexpr quint16 AadVersion      = 1;
    constexpr int     NonceSize       = SecureEnvelope::AeadNonceSize;
    constexpr int     TagSize         = SecureEnvelope::AeadTagSize;

    CryptoError error(CryptoError::Code code, const QString &message) { return { code, message }; }

    QByteArray hmacSha256(QByteArray key, const QByteArray &message)
    {
        constexpr int BlockSize = 64;
        if (key.size() > BlockSize)
            key = QCryptographicHash::hash(key, QCryptographicHash::Sha256);
        key.append(BlockSize - key.size(), '\0');
        QByteArray outer(BlockSize, char(0x5c));
        QByteArray inner(BlockSize, char(0x36));
        for (int i = 0; i < BlockSize; ++i) {
            outer[i] = char(uchar(outer[i]) ^ uchar(key[i]));
            inner[i] = char(uchar(inner[i]) ^ uchar(key[i]));
        }
        const auto innerHash = QCryptographicHash::hash(inner + message, QCryptographicHash::Sha256);
        return QCryptographicHash::hash(outer + innerHash, QCryptographicHash::Sha256);
    }

    QByteArray domainLabel(KeyDomain domain)
    {
        switch (domain) {
        case KeyDomain::LocalDraft:
            return QByteArrayLiteral("local-draft");
        case KeyDomain::StorageIndex:
            return QByteArrayLiteral("storage-index");
        case KeyDomain::StorageContent:
            return QByteArrayLiteral("storage-content");
        case KeyDomain::StorageKeyTransport:
            return QByteArrayLiteral("storage-key-transport");
        case KeyDomain::OmemoState:
            return QByteArrayLiteral("omemo-state");
        case KeyDomain::LocalRemoteCache:
            return QByteArrayLiteral("local-remote-cache");
        case KeyDomain::LocalMedia:
            return QByteArrayLiteral("local-media");
        case KeyDomain::LocalFolderCatalog:
            return QByteArrayLiteral("local-folder-catalog");
        case KeyDomain::LocalRuleStore:
            return QByteArrayLiteral("local-rule-store");
        case KeyDomain::RemoteMediaChunk:
            return QByteArrayLiteral("remote-media-chunk");
        case KeyDomain::PortableBackup:
            return QByteArrayLiteral("portable-backup");
        }
        return {};
    }

    QByteArray keyIdPrefix(KeyDerivationProfile profile)
    {
        return profile == KeyDerivationProfile::PrivateNotes ? QByteArrayLiteral("private-notes storage key id v1\0")
                                                             : QByteArrayLiteral("AnyKeep storage key id v1\0");
    }

    QByteArray hkdfSalt(KeyDerivationProfile profile)
    {
        return profile == KeyDerivationProfile::PrivateNotes ? QByteArrayLiteral("private-notes HKDF salt v1")
                                                             : QByteArrayLiteral("AnyKeep HKDF salt v1");
    }

    QByteArray hkdfInfoPrefix(KeyDerivationProfile profile)
    {
        return profile == KeyDerivationProfile::PrivateNotes ? QByteArrayLiteral("private-notes key domain v1:")
                                                             : QByteArrayLiteral("AnyKeep key domain v1:");
    }


    // Both ordinary reads and streaming verification consume the same bounded
    // v1 header. Never allocate memory based on untrusted nonce/tag lengths.
    QString readEnvelopeHeader(QIODevice &device, AeadCiphertext &encrypted, quint32 &cipherSize)
    {
        if (device.isSequential())
            return QStringLiteral("Encrypted envelope requires a seekable device");
        QDataStream in(&device);
        in.setVersion(QDataStream::Qt_5_10);
        const auto readFixed = [&](int size) {
            quint32 stored = 0;
            in >> stored;
            if (stored != quint32(size))
                return QByteArray();
            QByteArray bytes(size, Qt::Uninitialized);
            return in.readRawData(bytes.data(), size) == size ? bytes : QByteArray();
        };
        quint32 magic = 0;
        quint16 version = 0;
        in >> magic >> version;
        if (in.status() != QDataStream::Ok || magic != EnvelopeMagic || version != EnvelopeVersion)
            return QStringLiteral("Invalid encrypted envelope header");
        encrypted.nonce = readFixed(NonceSize);
        encrypted.tag = readFixed(TagSize);
        in >> cipherSize;
        if (in.status() != QDataStream::Ok || encrypted.nonce.isEmpty() || encrypted.tag.isEmpty())
            return QStringLiteral("Invalid encrypted envelope framing");
        if (!cipherSize || cipherSize != device.size() - device.pos())
            return QStringLiteral("Encrypted envelope length mismatch");
        return {};
    }

    QCA::Cipher envelopeDecoder(const AeadCiphertext &encrypted, const QByteArray &masterKey,
                                KeyDomain domain, KeyDerivationProfile profile)
    {
        const auto key = SecureEnvelope::deriveKey(masterKey, domain, profile);
        return QCA::Cipher(QStringLiteral("aes256"), QCA::Cipher::GCM, QCA::Cipher::NoPadding, QCA::Decode,
                           QCA::SymmetricKey(key), QCA::InitializationVector(encrypted.nonce), QCA::AuthTag(encrypted.tag));
    }

} // namespace

bool SecureEnvelope::isAvailable() { return QCA::haveSecureRandom() && QCA::isSupported("aes256-gcm"); }

QByteArray SecureEnvelope::generateMasterKey()
{
    return QCA::haveSecureRandom() ? QCA::Random::randomArray(MasterKeySize).toByteArray() : QByteArray {};
}

QByteArray SecureEnvelope::keyId(const QByteArray &masterKey, KeyDerivationProfile profile)
{
    if (masterKey.size() != MasterKeySize)
        return {};
    return QCryptographicHash::hash(keyIdPrefix(profile) + masterKey, QCryptographicHash::Sha256);
}

QByteArray SecureEnvelope::keyId(const QByteArray &masterKey)
{
    return keyId(masterKey, KeyDerivationProfile::AnyKeepLocal);
}

QString SecureEnvelope::encodeRecoveryKey(const QByteArray &masterKey, KeyDerivationProfile profile)
{
    const auto id = keyId(masterKey, profile);
    if (id.isEmpty())
        return {};
    const auto prefix = profile == KeyDerivationProfile::PrivateNotes ? QStringLiteral("private-notes-key-v1")
                                                                      : QStringLiteral("anykeep-key-v1");
    return QStringLiteral("%1:%2:%3")
        .arg(prefix,
             QString::fromLatin1(masterKey.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals)),
             QString::fromLatin1(id.left(6).toHex()));
}

QString SecureEnvelope::encodeRecoveryKey(const QByteArray &masterKey)
{
    return encodeRecoveryKey(masterKey, KeyDerivationProfile::AnyKeepLocal);
}

CryptoResult<QByteArray> SecureEnvelope::decodeRecoveryKey(const QString &encoded, KeyDerivationProfile profile)
{
    const auto parts       = encoded.trimmed().split(QLatin1Char(':'));
    const auto validPrefix = profile == KeyDerivationProfile::PrivateNotes
        ? parts.size() == 3 && parts.at(0) == QStringLiteral("private-notes-key-v1")
        : parts.size() == 3 && parts.at(0) == QStringLiteral("anykeep-key-v1");
    if (!validPrefix)
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid recovery key format")) };
    const auto key = QByteArray::fromBase64(parts.at(1).toLatin1(), QByteArray::Base64UrlEncoding);
    if (key.size() != MasterKeySize
        || QString::fromLatin1(keyId(key, profile).left(6).toHex()) != parts.at(2).toLower())
        return { {}, error(CryptoError::AuthenticationFailed, QStringLiteral("Invalid recovery key checksum")) };
    return { key, {} };
}

CryptoResult<QByteArray> SecureEnvelope::decodeRecoveryKey(const QString &encoded)
{
    return decodeRecoveryKey(encoded, KeyDerivationProfile::AnyKeepLocal);
}

QByteArray SecureEnvelope::deriveKey(const QByteArray &masterKey, KeyDomain domain, KeyDerivationProfile profile)
{
    if (masterKey.size() != MasterKeySize)
        return {};
    // RFC 5869 extract+expand with fixed protocol salt and a one-block output.
    const auto prk = hmacSha256(hkdfSalt(profile), masterKey);
    return hmacSha256(prk, hkdfInfoPrefix(profile) + domainLabel(domain) + QByteArray(1, '\1'));
}

QByteArray SecureEnvelope::deriveKey(const QByteArray &masterKey, KeyDomain domain)
{
    return deriveKey(masterKey, domain, KeyDerivationProfile::AnyKeepLocal);
}

QByteArray SecureEnvelope::associatedData(const AeadContext &context)
{
    QByteArray  result;
    QDataStream stream(&result, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_5_10);
    stream << AadMagic << AadVersion << quint8(context.domain) << context.container << context.itemId << context.schema
           << context.kind;
    return result;
}

CryptoResult<AeadCiphertext> SecureEnvelope::encryptAeadWithNonce(const QByteArray &plainText,
                                                                  const QByteArray &masterKey, KeyDomain domain,
                                                                  KeyDerivationProfile profile, const QByteArray &nonce)
{
    if (masterKey.size() != MasterKeySize)
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid encryption key")) };
    if (nonce.size() != NonceSize)
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid AES-GCM nonce")) };
    if (!isAvailable())
        return { {}, error(CryptoError::Unavailable, QStringLiteral("AES-256-GCM is unavailable")) };

    AeadCiphertext encrypted;
    encrypted.nonce = nonce;
    const auto  key = deriveKey(masterKey, domain, profile);
    QCA::Cipher cipher(QStringLiteral("aes256"), QCA::Cipher::GCM, QCA::Cipher::NoPadding, QCA::Encode,
                       QCA::SymmetricKey(key), QCA::InitializationVector(encrypted.nonce), QCA::AuthTag(TagSize));
    encrypted.cipherText = cipher.process(QCA::SecureArray(plainText)).toByteArray();
    encrypted.tag        = cipher.tag().toByteArray();
    if (!cipher.ok() || encrypted.tag.size() != TagSize)
        return { {}, error(CryptoError::Unavailable, QStringLiteral("Encryption failed")) };
    return { encrypted, {} };
}

CryptoResult<AeadCiphertext> SecureEnvelope::encryptAead(const QByteArray &plainText, const QByteArray &masterKey,
                                                         KeyDomain domain, KeyDerivationProfile profile)
{
    if (masterKey.size() != MasterKeySize)
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid encryption key")) };
    if (!isAvailable())
        return { {}, error(CryptoError::Unavailable, QStringLiteral("AES-256-GCM is unavailable")) };
    const QByteArray nonce = QCA::Random::randomArray(NonceSize).toByteArray();
    if (nonce.size() != NonceSize)
        return { {}, error(CryptoError::Unavailable, QStringLiteral("Could not generate AES-GCM nonce")) };
    return encryptAeadWithNonce(plainText, masterKey, domain, profile, nonce);
}

CryptoResult<AeadCiphertext> SecureEnvelope::encryptAead(const QByteArray &plainText, const QByteArray &masterKey,
                                                         KeyDomain domain)
{
    return encryptAead(plainText, masterKey, domain, KeyDerivationProfile::AnyKeepLocal);
}

CryptoResult<QByteArray> SecureEnvelope::decryptAead(const AeadCiphertext &encrypted, const QByteArray &masterKey,
                                                     KeyDomain domain, KeyDerivationProfile profile)
{
    if (masterKey.size() != MasterKeySize)
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid encryption key")) };
    if (encrypted.nonce.size() != NonceSize || encrypted.tag.size() != TagSize || encrypted.cipherText.isEmpty())
        return { {}, error(CryptoError::Corrupt, QStringLiteral("Invalid encrypted envelope")) };
    if (!isAvailable())
        return { {}, error(CryptoError::Unavailable, QStringLiteral("AES-256-GCM is unavailable")) };

    auto cipher = envelopeDecoder(encrypted, masterKey, domain, profile);
    const auto  plainText = cipher.process(QCA::SecureArray(encrypted.cipherText)).toByteArray();
    if (!cipher.ok())
        return { {}, error(CryptoError::AuthenticationFailed, QStringLiteral("Authentication failed")) };
    return { plainText, {} };
}

CryptoResult<QByteArray> SecureEnvelope::decryptAead(const AeadCiphertext &encrypted, const QByteArray &masterKey,
                                                     KeyDomain domain)
{
    return decryptAead(encrypted, masterKey, domain, KeyDerivationProfile::AnyKeepLocal);
}

CryptoResult<QByteArray> SecureEnvelope::seal(const QByteArray &plainText, const QByteArray &masterKey,
                                              const AeadContext &context)
{
    if (masterKey.size() != MasterKeySize || context.container.isEmpty() || context.itemId.isEmpty()
        || context.kind.isEmpty()) {
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid encryption key or context")) };
    }
    QByteArray  authenticatedPlainText;
    QDataStream framed(&authenticatedPlainText, QIODevice::WriteOnly);
    framed.setVersion(QDataStream::Qt_5_10);
    framed << associatedData(context) << plainText;

    const auto encrypted = encryptAead(authenticatedPlainText, masterKey, context.domain);
    if (!encrypted)
        return { {}, encrypted.error };

    QByteArray  envelope;
    QDataStream out(&envelope, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_5_10);
    out << EnvelopeMagic << EnvelopeVersion << encrypted.value.nonce << encrypted.value.tag
        << encrypted.value.cipherText;
    return { envelope, {} };
}

CryptoResult<QByteArray> SecureEnvelope::open(const QByteArray &envelope, const QByteArray &masterKey,
                                              const AeadContext &context)
{
    if (masterKey.size() != MasterKeySize)
        return { {}, error(CryptoError::InvalidArgument, QStringLiteral("Invalid encryption key")) };
    if (!isAvailable())
        return { {}, error(CryptoError::Unavailable, QStringLiteral("AES-256-GCM is unavailable")) };

    AeadCiphertext encrypted;
    QBuffer device;
    device.setData(envelope);
    device.open(QIODevice::ReadOnly);
    quint32 cipherSize = 0;
    if (const auto reason = readEnvelopeHeader(device, encrypted, cipherSize); !reason.isEmpty())
        return { {}, error(CryptoError::Corrupt, reason) };
    encrypted.cipherText = device.read(cipherSize);
    if (encrypted.cipherText.size() != cipherSize)
        return { {}, error(CryptoError::Corrupt, QStringLiteral("Invalid encrypted envelope")) };
    const auto opened = decryptAead(encrypted, masterKey, context.domain);
    if (!opened)
        return opened;

    QByteArray  embeddedContext;
    QByteArray  plainText;
    QDataStream framed(opened.value);
    framed.setVersion(QDataStream::Qt_5_10);
    framed >> embeddedContext >> plainText;
    if (framed.status() != QDataStream::Ok || !framed.atEnd() || embeddedContext != associatedData(context))
        return { {}, error(CryptoError::AuthenticationFailed, QStringLiteral("Encryption context mismatch")) };
    return { plainText, {} };
}

bool SecureEnvelope::verify(QIODevice &device, const QByteArray &masterKey, const AeadContext &context,
                            QString *errorText)
{
    const auto fail = [&](const QString &reason) {
        if (errorText)
            *errorText = reason;
        return false;
    };
    if (errorText)
        errorText->clear();
    if (masterKey.size() != MasterKeySize)
        return fail(QStringLiteral("Invalid encryption key"));
    if (!isAvailable())
        return fail(QStringLiteral("AES-256-GCM is unavailable"));
    AeadCiphertext encrypted;
    quint32 cipherSize = 0;
    if (const auto reason = readEnvelopeHeader(device, encrypted, cipherSize); !reason.isEmpty())
        return fail(reason);

    QByteArray  prefix;
    QDataStream frame(&prefix, QIODevice::WriteOnly);
    frame.setVersion(QDataStream::Qt_5_10);
    frame << associatedData(context);
    const auto payloadSize = qint64(cipherSize) - prefix.size() - qint64(sizeof(quint32));
    if (payloadSize < 0)
        return fail(QStringLiteral("Encrypted envelope payload is too short"));
    frame << quint32(payloadSize);
    auto nullPayloadPrefix = prefix;
    if (payloadSize == 0)
        nullPayloadPrefix.replace(prefix.size() - 4, 4, QByteArray(4, '\xff'));

    auto cipher = envelopeDecoder(encrypted, masterKey, context.domain, KeyDerivationProfile::AnyKeepLocal);
    QByteArray  decodedPrefix;
    const auto  capturePrefix = [&](const QCA::MemoryRegion &decoded) {
        const auto needed = prefix.size() - decodedPrefix.size();
        if (needed > 0)
            decodedPrefix.append(decoded.toByteArray().first(qMin<qsizetype>(decoded.size(), needed)));
    };
    for (qint64 remaining = cipherSize; remaining > 0;) {
        if (QThread::currentThread()->isInterruptionRequested())
            return fail(QStringLiteral("Verification interrupted"));
        const auto chunk = device.read(qMin(remaining, qint64(1024 * 1024)));
        if (chunk.isEmpty())
            return fail(QStringLiteral("Could not read encrypted envelope payload"));
        capturePrefix(cipher.update(QCA::SecureArray(chunk)));
        if (!cipher.ok())
            return fail(QStringLiteral("AES-256-GCM streaming update failed"));
        remaining -= chunk.size();
    }
    capturePrefix(cipher.final());
    if (!cipher.ok())
        return fail(QStringLiteral("Authentication failed"));
    if (decodedPrefix != prefix && decodedPrefix != nullPayloadPrefix)
        return fail(QStringLiteral("Encryption context or payload framing mismatch"));
    return true;
}

} // namespace AnyKeep
