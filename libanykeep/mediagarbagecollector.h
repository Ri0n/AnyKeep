#ifndef ANYKEEP_MEDIAGARBAGECOLLECTOR_H
#define ANYKEEP_MEDIAGARBAGECOLLECTOR_H

#include "activitylog.h"
#include "localmediastore.h"
#include "mediasource.h"

#include <QHash>
#include <QObject>
#include <QTimer>
#include <QUrl>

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
    Q_PROPERTY(bool mediaActionBusy READ mediaActionBusy NOTIFY mediaActionChanged)
    Q_PROPERTY(QString mediaActionError READ mediaActionError NOTIFY mediaActionChanged)

public:
    using CachedMediaFactory = std::function<std::unique_ptr<MediaSource>(const MediaReference &)>;
    struct Provider {
        QString                        manifestPath;
        LocalMediaStore::MarkManifests markManifest;
        MarkRemoteMedia                markRemote;
        CachedMediaFactory              cachedMedia;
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
    Q_INVOKABLE void openOwnerMedia(const QString &token, const QUrl &componentUrl);
    MediaReference ownerMediaReference(const QString &token) const;
    MediaSourceFactory ownerMediaSourceFactory(const QString &token) const;
    void saveOwnerMedia(const QString &token, const QUrl &destination);
    QString ownerMediaName(const QString &token) const;
    QString ownerMediaType(const QString &token) const;
    bool mediaActionBusy() const { return mediaActionBusy_; }
    QString mediaActionError() const { return mediaActionError_; }
    QVariantList ownership() const { return ownership_; }
    QString ownershipStatus() const { return ownershipStatus_; }
    bool             busy() const { return mode_ != Mode::Idle; }
    QString          status() const { return status_; }
    QString          activityLog() const { return activityLog_.text(); }

signals:
    void changed();
    void activityLogChanged();
    void ownershipChanged();
    void mediaActionChanged();

private:
    explicit MediaGarbageCollector(QObject *parent);
    void observeStorage(NoteStorage *storage);
    enum class Mode { Idle, Clean, Inspect };
    void begin(Mode mode);
    void prepare(QByteArray key, QList<PrepareProvider> pending, QList<Provider> providers);
    void finish(const LocalMediaCollectionResult &result);
    void finishInspection(const LocalMediaCollectionResult &result, QVariantList rows);
    void appendActivity(const QString &message, const QString &timestamp = {});
    void finishMediaAction(const QString &error);

    QHash<QString, PrepareProvider> providers_;
    QTimer                          timer_;
    QThread                        *worker_ { nullptr };
    bool                            started_ { false };
    Mode                            mode_ { Mode::Idle };
    bool                            pending_ { false };
    int                             retries_ { 0 };
    qint64                          reclaimed_ { 0 };
    QString                         status_;
    ActivityLog                     activityLog_;
    QVariantList                    ownership_;
    QString                         ownershipStatus_;
    QHash<QString, MediaReference> ownerMedia_;
    QList<CachedMediaFactory> cachedMediaFactories_;
    bool mediaActionBusy_ { false };
    QString mediaActionError_;
};

} // namespace AnyKeep

#endif
