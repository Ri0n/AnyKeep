#ifndef ANYKEEP_MEDIAVIEWER_H
#define ANYKEEP_MEDIAVIEWER_H

#include "medialistmodel.h"

#include <QPointer>
#include <QUrl>
#include <memory>

class QQmlEngine;
class QQuickWindow;

namespace AnyKeep {
class MediaPlaybackSession;

// Owns a stable gallery snapshot and only the currently presented playback
// session. It has no dependency on a note, storage or garbage collector.
class ANYKEEP_EXPORT MediaViewer final : public QObject {
    Q_OBJECT
    Q_PROPERTY(MediaListModel *model READ model CONSTANT)
    Q_PROPERTY(int currentIndex READ currentIndex NOTIFY currentChanged)
    Q_PROPERTY(QString currentToken READ currentToken NOTIFY currentChanged)
    Q_PROPERTY(QString sourceUri READ sourceUri NOTIFY currentChanged)
    Q_PROPERTY(QString mediaTitle READ mediaTitle NOTIFY currentChanged)
    Q_PROPERTY(QString mediaType READ mediaType NOTIFY currentChanged)
    Q_PROPERTY(QUrl previewUrl READ previewUrl NOTIFY currentChanged)
    Q_PROPERTY(QObject *playback READ playback NOTIFY currentChanged)
    Q_PROPERTY(QObject *fileActions READ fileActions NOTIFY fileActionsChanged)
    Q_PROPERTY(QString errorString READ errorString NOTIFY currentChanged)

public:
    static bool open(const MediaListModel &source, int row, const QUrl &componentUrl,
                     QObject *fileActions = nullptr, const QUrl &initialPreview = {});
    ~MediaViewer() override;

    MediaListModel *model() { return &model_; }
    int currentIndex() const { return index_; }
    QString currentToken() const { return model_.entry(index_).token; }
    QString sourceUri() const { return reference_.uri(); }
    QString mediaTitle() const;
    QString mediaType() const { return reference_.mediaType; }
    QUrl previewUrl() const { return preview_; }
    QObject *playback() const;
    QObject *fileActions() const { return fileActions_.data(); }
    QString errorString() const { return error_; }
    Q_INVOKABLE bool select(int row);

signals:
    void currentChanged();
    void fileActionsChanged();

private:
    explicit MediaViewer(QObject *fileActions);
    void playCurrent();
    MediaListModel model_;
    QPointer<QObject> fileActions_;
    MediaReference reference_;
    QPointer<MediaPlaybackSession> session_;
    QUrl preview_, remoteImage_;
    QString error_;
    int index_ = -1;
    std::unique_ptr<QQmlEngine> engine_;
    QQuickWindow *window_ = nullptr;
};

} // namespace AnyKeep
#endif
