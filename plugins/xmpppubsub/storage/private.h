#ifndef ANYKEEP_XMPP_STORAGE_PRIVATE_H
#define ANYKEEP_XMPP_STORAGE_PRIVATE_H

#include "notestorage.h"
#include "xmppdto.h"

#include <QCryptographicHash>
#include <QDir>
#include <QSettings>

namespace AnyKeep::XmppStoragePrivate {

inline constexpr int MinimumRetryDelaySeconds = 30;
inline constexpr int MaximumRetryDelaySeconds = 300;

inline const QString AnyKeepKeychainService    = QStringLiteral("org.xmpp.private-notes");
inline const QString PsiKeychainService        = QStringLiteral("xmpp");
inline const QString IndexRecordTemplateKey    = QStringLiteral("xmpp.xml.v1.index-template");
inline const QString ContentRecordTemplateKey  = QStringLiteral("xmpp.xml.v1.content-template");
inline const QString PendingRevisionBackendKey = QStringLiteral("xmpp.pending-index-revision");
inline const QString ContentRevisionBackendKey = QStringLiteral("xmpp.xml.v1.content-revision");
inline const QString FolderPathBackendKey      = QStringLiteral("xmpp.xml.v1.folder-path");
inline const QString SystemFolderBackendKey    = QStringLiteral("xmpp.xml.v1.system-folder-id");

inline bool isStorageKeyMismatch(const QString &error)
{
    return error.contains(QStringLiteral("storage key mismatch"), Qt::CaseInsensitive);
}

// Only for local credential and device-state keys. Never change the wire JID.
inline QString accountScope(const StorageInstance &instance, const QString &jid)
{
    return instance.id.isEmpty() ? jid : instance.id + QLatin1Char(':') + jid;
}

inline QString passwordKeyName(const QString &jid)
{
    return QStringLiteral("xmpp-password-v1:%1").arg(jid.trimmed().section(QLatin1Char('/'), 0, 0));
}

inline QString storageKeyName(const QString &jid)
{
    return QStringLiteral("xmpp-storage-master-key-v1:%1").arg(jid.trimmed().section(QLatin1Char('/'), 0, 0));
}

inline QString configuredJid(const QSettings &settings)
{
    return settings.value(QStringLiteral("storage.xmpppubsub.jid"))
        .toString()
        .trimmed()
        .section(QLatin1Char('/'), 0, 0);
}

inline QString configuredNodeName(const QSettings &settings)
{
    const auto node = settings.value(QStringLiteral("storage.xmpppubsub.node")).toString().trimmed();
    return node.isEmpty() || node == QLatin1String("urn:xmpp:private-notes:0") ? XmppConfig {}.nodeName : node;
}

// SFS carries a plaintext digest, never the profile-local blob ID. A text
// edit may change the note revision without changing an attachment.
inline void restoreLocalBlob(MediaReference &incoming, const MediaReference &local)
{
    if (incoming.blobId.isEmpty() && !incoming.id.isNull() && incoming.id == local.id
        && local.hasContentFingerprint() && incoming.size == local.size && incoming.checksum == local.checksum)
        incoming.blobId = local.blobId;
}

inline QString cacheScope(const XmppConfig &config)
{
    const auto nodeHash = QCryptographicHash::hash(config.nodeName.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return config.instanceId + QLatin1Char(':') + QString::fromLatin1(nodeHash);
}

inline QString omemoStatePath(const QString &profile, const QString &jid)
{
    const auto hash = QCryptographicHash::hash(jid.toUtf8(), QCryptographicHash::Sha256).toHex().left(16);
    return QDir(profile).filePath(QStringLiteral("xmpp-omemo-") + QString::fromLatin1(hash) + QStringLiteral(".state"));
}

inline QString omemoStateKeyName(const QString &jid) { return QStringLiteral("xmpp-omemo-state-key-v1:%1").arg(jid); }

inline StorageError storageError(const XmppStatusResult &result, StorageError::Code fallback)
{
    auto code = fallback;
    if (result.errorKind == XmppErrorKind::Authentication)
        code = StorageError::Authentication;
    else if (result.errorKind == XmppErrorKind::Configuration || result.errorKind == XmppErrorKind::Security)
        code = StorageError::Unavailable;
    return { code, result.error, result.retryable() };
}

} // namespace AnyKeep::XmppStoragePrivate

#endif // ANYKEEP_XMPP_STORAGE_PRIVATE_H
