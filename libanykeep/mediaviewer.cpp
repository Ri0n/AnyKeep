#include "mediaviewer.h"

#include "localmediaimageprovider.h"
#include "localmediastore.h"
#include "mediaplaybacksession.h"
#include "mediarangeservice.h"
#include "themediconimageprovider.h"

#include <QCoreApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <utility>

namespace AnyKeep {

MediaViewer::MediaViewer(QObject *fileActions) :
    QObject(QCoreApplication::instance()), model_(this), fileActions_(fileActions),
    engine_(std::make_unique<QQmlEngine>())
{
    if (fileActions)
        connect(fileActions, &QObject::destroyed, this, &MediaViewer::fileActionsChanged);
    installThemedIconImageProvider(engine_.get());
}

MediaViewer::~MediaViewer()
{
    delete window_;
    if (session_)
        session_->release(this);
    if (!remoteImage_.isEmpty())
        MediaRangeService::releaseUrl(remoteImage_);
}

QObject *MediaViewer::playback() const { return session_.data(); }
QString MediaViewer::mediaTitle() const
{
    const auto title = model_.entry(index_).title;
    return title.isEmpty() ? MediaListModel::fileName(reference_) : title;
}

bool MediaViewer::open(const MediaListModel &source, int row, const QUrl &componentUrl,
                       QObject *fileActions, const QUrl &initialPreview)
{
    const auto selected = source.entry(row);
    if (!MediaListModel::previewable(selected.reference) || componentUrl.scheme() != QLatin1String("qrc"))
        return false;
    auto *viewer = new MediaViewer(fileActions);
    QList<MediaListModel::Entry> entries;
    for (const auto &entry : source.entries()) {
        if (MediaListModel::previewable(entry.reference))
            entries.append(entry);
    }
    viewer->model_.replace(entries, source.factories());
    // The image provider runs on the engine's loader thread. Capture the
    // immutable snapshot rather than touching a GUI-thread model from it.
    installLocalMediaImageProvider(viewer->engine_.get(),
        [entries = std::move(entries), factories = source.factories()](const QString &id) {
            bool ok = false;
            const int row = id.toInt(&ok);
            return ok && row >= 0 && row < entries.size()
                ? MediaListModel::localSource(entries.at(row).reference, factories) : nullptr;
        });
    if (!viewer->select(viewer->model_.indexOf(selected.token))) {
        delete viewer;
        return false;
    }
    if (!initialPreview.isEmpty() && selected.reference.mediaType.startsWith(QLatin1String("video/")))
        viewer->preview_ = initialPreview;

    QQmlEngine::setObjectOwnership(viewer, QQmlEngine::CppOwnership);
    QQmlEngine::setObjectOwnership(&viewer->model_, QQmlEngine::CppOwnership);
    QQmlComponent component(viewer->engine_.get(), componentUrl);
    auto *object = component.createWithInitialProperties({
        { QStringLiteral("viewer"), QVariant::fromValue(static_cast<QObject *>(viewer)) }
    });
    viewer->window_ = qobject_cast<QQuickWindow *>(object);
    if (!viewer->window_) {
        qWarning() << "Could not create media window:" << component.errorString();
        delete object;
        delete viewer;
        return false;
    }
    QQmlEngine::setObjectOwnership(object, QQmlEngine::CppOwnership);
    connect(viewer->window_, &QWindow::visibleChanged, viewer, [viewer](bool visible) {
        if (!visible)
            viewer->deleteLater();
    });
    viewer->window_->show();
    viewer->window_->requestActivate();
    viewer->playCurrent();
    return true;
}

bool MediaViewer::select(int row)
{
    if (row < 0 || row >= model_.count() || row == index_)
        return false;
    const auto entry = model_.entry(row);
    auto previous = session_;
    const auto oldImage = std::exchange(remoteImage_, QUrl());
    // Hold the previous reference until its presentation has detached.
    const auto previousReference = std::move(reference_);
    Q_UNUSED(previousReference)
    index_ = row;
    reference_ = entry.reference;
    LocalMediaStore::retain(reference_, QStringLiteral("viewer"));
    session_.clear();
    preview_.clear();
    error_.clear();

    auto factory = model_.sourceFactory(row);
    if (reference_.mediaType.startsWith(QLatin1String("image/"))) {
        if (!factory || !factory())
            remoteImage_ = MediaRangeService::urlFor(reference_);
        preview_ = remoteImage_.isEmpty()
            ? QUrl(QStringLiteral("image://anykeep-media/gallery/%1").arg(row)) : remoteImage_;
    } else {
        session_ = MediaPlaybackSession::acquire(reference_, this,
            model_.factories().isEmpty() ? MediaSourceFactory() : std::move(factory));
        if (!session_ || !session_->available())
            error_ = tr("Media playback is unavailable.");
        if (reference_.mediaType.startsWith(QLatin1String("video/"))) {
            if (reference_.posterBlobId.size() == 32
                && LocalMediaStore::instance()->containsManagedBlob(reference_.posterBlobId))
                preview_ = QUrl(QStringLiteral("image://anykeep-media/%1").arg(QString::fromLatin1(reference_.posterBlobId.toHex())));
            else if (MediaReference::isValidVideoThumbnail(reference_.videoThumbnailJpeg))
                preview_ = QUrl(QStringLiteral("data:image/jpeg;base64,%1").arg(QString::fromLatin1(reference_.videoThumbnailJpeg.toBase64())));
        }
    }
    emit currentChanged();
    if (previous && previous.data() != session_.data())
        previous->release(this);
    if (!oldImage.isEmpty())
        MediaRangeService::releaseUrl(oldImage);
    if (window_)
        playCurrent();
    return true;
}

void MediaViewer::playCurrent()
{
    if (session_ && session_->available() && session_->currentSourceUri().isEmpty())
        session_->play(reference_.uri());
}

} // namespace AnyKeep
