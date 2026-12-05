#ifndef FILEREMOTECACHESTORE_H
#define FILEREMOTECACHESTORE_H

#include "remotecachestore.h"
#include <QHash>

#include <QByteArray>

namespace AnyKeep {

class LocalMediaReachability;

class ANYKEEP_EXPORT FileRemoteCacheStore final : public RemoteCacheStore {
public:
    FileRemoteCacheStore(QString filePath, QString instanceId, QByteArray masterKey);

    RemoteCacheResult<QList<RemoteCacheRecord>> records() const override;
    RemoteCacheError                            replaceRecords(const QList<RemoteCacheRecord> &records) override;
    RemoteCacheError                            put(const RemoteCacheRecord &record) override;
    RemoteCacheError                            remove(const QString &id) override;
    static QString profileCachePath(const QString &profile, const QString &provider, const QString &instanceId);
    static RemoteCacheError markProfileMedia(const QString &profile, const QByteArray &key,
                                             LocalMediaReachability &marked,
                                             const QHash<QString, QString> &activeCaches = {});

private:
    RemoteCacheResult<QList<RemoteCacheRecord>> readRecords(bool allowMissing) const;
    QString    filePath_;
    QString    instanceId_;
    QByteArray masterKey_;
};

} // namespace AnyKeep

#endif // FILEREMOTECACHESTORE_H
