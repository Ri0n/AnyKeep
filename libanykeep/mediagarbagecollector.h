#ifndef ANYKEEP_MEDIAGARBAGECOLLECTOR_H
#define ANYKEEP_MEDIAGARBAGECOLLECTOR_H

#include "activitylog.h"
#include "localmediastore.h"
#include "medialistmodel.h"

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
    Q_PROPERTY(QVariantList files READ files NOTIFY ownershipChanged)
    Q_PROPERTY(QString ownershipStatus READ ownershipStatus NOTIFY ownershipChanged)
    Q_PROPERTY(MediaListModel *mediaModel READ mediaModel CONSTANT)

public:
    using CachedMediaFactory = MediaListModel::CachedMediaFactory;
    struct Provider {
        QString                        manifestPath;
        LocalMediaStore::MarkManifests markManifest;
        MarkRemoteMedia                markRemote;
        // Inspection-only reader for publication-journal snapshot metadata.
        CachedMediaFactory              cachedMedia;
        QString                        activeCachePath;
        QString                        storageId;
    };
    using PrepareProvider
        = std::function<void(QObject *context, const QString &profile, std::function<void(Provider)> ready)>;

    static MediaGarbageCollector *instance();
    ~MediaGarbageCollector() override;

    void             start();
    void             setBackgroundSuspended(bool suspended);
    void             registerProvider(const QString &id, PrepareProvider prepare, CachedMediaFactory cachedMedia = {});
    void             schedule();
    Q_INVOKABLE void clean();
    Q_INVOKABLE void inspectOwnership();
    Q_INVOKABLE void verifyMedia();
    Q_INVOKABLE void removeUnused(const QStringList &tokens);
    QVariantList files() const { return files_; }
    MediaListModel *mediaModel() { return &mediaModel_; }
    QVariantList ownership() const { return ownership_; }
    QString ownershipStatus() const { return ownershipStatus_; }
    bool             busy() const { return mode_ != Mode::Idle; }
    QString          status() const { return status_; }
    QString          activityLog() const { return activityLog_.text(); }

signals:
    void changed();
    void activityLogChanged();
    void ownershipChanged();

private:
    explicit MediaGarbageCollector(QObject *parent);
    void observeStorage(NoteStorage *storage);
    enum class Mode { Idle, Clean, Inspect };
    void begin(Mode mode);
    void prepare(QByteArray key, QList<PrepareProvider> pending, QList<Provider> providers);
    void finish(const LocalMediaCollectionResult &result);
    void finishInspection(const LocalMediaCollectionResult &result, QVariantList rows);
    void appendActivity(const QString &message, const QString &timestamp = {});

    QHash<QString, PrepareProvider> providers_;
    QTimer                          timer_;
    QThread                        *worker_ { nullptr };
    bool                            started_ { false };
    bool                            backgroundSuspended_ { false };
    Mode                            mode_ { Mode::Idle };
    bool                            pending_ { false };
    int                             retries_ { 0 };
    qint64                          reclaimed_ { 0 };
    QString                         status_;
    ActivityLog                     activityLog_;
    QVariantList                    ownership_;
    QVariantList                    files_;
    MediaInventoryRequest           inventory_;
    QHash<QString, QByteArray>      candidates_;
    QHash<QString, QString>         removalIds_;
    QString                         ownershipStatus_;
    MediaListModel mediaModel_ { this };
};

} // namespace AnyKeep

#endif
