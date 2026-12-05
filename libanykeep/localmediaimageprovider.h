#ifndef LOCALMEDIAIMAGEPROVIDER_H
#define LOCALMEDIAIMAGEPROVIDER_H

#include "anykeep_export.h"
#include "mediasource.h"

#include <QQuickImageProvider>

class QQmlEngine;

namespace AnyKeep {

class LocalMediaStore;
struct MediaReference;

class ANYKEEP_EXPORT LocalMediaImageProvider final : public QQuickImageProvider {
public:
    LocalMediaImageProvider();
    explicit LocalMediaImageProvider(LocalMediaStore *store, MediaSourceFactory offlineSource = {}, QString offlineId = {});
    // Carries attachment identity for lazy external sources, without exposing
    // their local filesystem locator to QML or copying the image into a blob.
    static QString imageUrl(const MediaReference &reference);
    QImage         requestImage(const QString &id, QSize *size, const QSize &requestedSize) override;

private:
    LocalMediaStore *store_;
    MediaSourceFactory offlineSource_;
    QString offlineId_;
};

ANYKEEP_EXPORT void installLocalMediaImageProvider(QQmlEngine *engine, MediaSourceFactory offlineSource = {}, QString offlineId = {});

} // namespace AnyKeep

#endif // LOCALMEDIAIMAGEPROVIDER_H
