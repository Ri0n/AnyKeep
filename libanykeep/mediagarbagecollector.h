#ifndef ANYKEEP_MEDIAGARBAGECOLLECTOR_H
#define ANYKEEP_MEDIAGARBAGECOLLECTOR_H

#include "localmediastore.h"

#include <QHash>
#include <QObject>
#include <QTimer>
#include <QStringList>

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

public:
    struct Provider {
        QString                        manifestPath;
        LocalMediaStore::MarkManifests markManifest;
        MarkRemoteMedia                markRemote;
    };
    using PrepareProvider
        = std::function<void(QObject *context, const QString &profile, std::function<void(Provider)> ready)>;

    static MediaGarbageCollector *instance();
    ~MediaGarbageCollector() override;

    void             start();
    void             registerProvider(const QString &id, PrepareProvider prepare);
    void             schedule();
    Q_INVOKABLE void clean();
    bool             busy() const { return busy_; }
    QString          status() const { return status_; }
    QString          activityLog() const { return activityLog_.join(QLatin1Char('\n')); }

signals:
    void changed();
    void activityLogChanged();

private:
    explicit MediaGarbageCollector(QObject *parent);
    void observeStorage(NoteStorage *storage);
    void prepare(QByteArray key, QList<PrepareProvider> pending, QList<Provider> providers);
    void finish(const LocalMediaCollectionResult &result);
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
    QStringList                     activityLog_;
};

} // namespace AnyKeep

#endif
