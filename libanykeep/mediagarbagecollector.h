#ifndef ANYKEEP_MEDIAGARBAGECOLLECTOR_H
#define ANYKEEP_MEDIAGARBAGECOLLECTOR_H

#include "activitylog.h"
#include "localmediastore.h"

#include <QHash>
#include <QObject>
#include <QTimer>

class QThread;

namespace AnyKeep {
class NoteStorage;

// Coordinates existing ownership readers. The layout and deletion policy of
// the media directory belong exclusively to LocalMediaStore.
class ANYKEEP_EXPORT MediaGarbageCollector final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(QString activityLog READ activityLog NOTIFY activityLogChanged)
    Q_PROPERTY(QVariantList ownership READ ownership NOTIFY ownershipChanged)
    Q_PROPERTY(QString ownershipStatus READ ownershipStatus NOTIFY ownershipChanged)

public:
    struct Provider {
        QString                        manifestPath;
        LocalMediaStore::MarkManifests markManifest;
        MarkRemoteMedia                markRemote;
        QString                        activeCachePath;
        QString                        storageId;
    };
    using PrepareProvider
        = std::function<void(QObject *context, const QString &profile, std::function<void(Provider)> ready)>;

    static MediaGarbageCollector *instance();
    ~MediaGarbageCollector() override;

    void             start();
    void             registerProvider(const QString &id, PrepareProvider prepare);
    void             schedule();
    Q_INVOKABLE void clean();
    Q_INVOKABLE void inspectOwnership();
    QVariantList ownership() const { return ownership_; }
    QString ownershipStatus() const { return ownershipStatus_; }
    bool             busy() const { return busy_; }
    QString          status() const { return status_; }
    QString          activityLog() const { return activityLog_.text(); }

signals:
    void changed();
    void activityLogChanged();
    void ownershipChanged();

private:
    explicit MediaGarbageCollector(QObject *parent);
    void observeStorage(NoteStorage *storage);
    void begin(bool inspection);
    void prepare(QByteArray key, QList<PrepareProvider> pending, QList<Provider> providers);
    void finish(const LocalMediaCollectionResult &result);
    void finishInspection(const LocalMediaCollectionResult &result, QVariantList rows);
    void appendActivity(const QString &message, const QString &timestamp = {});

    QHash<QString, PrepareProvider> providers_;
    QTimer                          timer_;
    QThread                        *worker_ { nullptr };
    bool                            started_ { false };
    bool                            busy_ { false };
    bool                            pending_ { false };
    int                             retries_ { 0 };
    qint64                          reclaimed_ { 0 };
    QString                         status_;
    ActivityLog                     activityLog_;
    bool                            inspecting_ { false };
    QVariantList                    ownership_;
    QString                         ownershipStatus_;
};

} // namespace AnyKeep

#endif
