#ifndef ANYKEEP_MEDIAPLAYBACKCONTROLLER_H
#define ANYKEEP_MEDIAPLAYBACKCONTROLLER_H

#include "anykeep_export.h"
#include "mediasource.h"

#include <QObject>
#include <QUrl>
#include <memory>

namespace AnyKeep {

class NoteEditor;

class ANYKEEP_EXPORT MediaPlaybackController final : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(QString currentSourceUri READ currentSourceUri NOTIFY currentSourceUriChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY stateChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY stateChanged)
    Q_PROPERTY(bool seeking READ seeking NOTIFY stateChanged)
    Q_PROPERTY(bool hasVideoFrame READ hasVideoFrame NOTIFY stateChanged)
    Q_PROPERTY(qint64 position READ position NOTIFY stateChanged)
    Q_PROPERTY(qint64 duration READ duration NOTIFY stateChanged)
    Q_PROPERTY(QString errorString READ errorString NOTIFY stateChanged)

public:
    explicit MediaPlaybackController(NoteEditor *editor, QObject *parent = nullptr);
    static bool openReferenceWindow(const MediaReference &reference, const QString &title, const QUrl &componentUrl,
                                    const QUrl &previewUrl = {}, MediaSourceFactory offlineSource = {});
    ~MediaPlaybackController() override;

    bool    available() const;
    QString currentSourceUri() const;
    bool    playing() const;
    bool    loading() const;
    bool    seeking() const;
    bool    hasVideoFrame() const;
    qint64  position() const;
    qint64  duration() const;
    QString errorString() const;

    Q_INVOKABLE bool play(const QString &sourceUri);
    Q_INVOKABLE bool toggle(const QString &sourceUri);
    Q_INVOKABLE void pause();
    // Release decoder/network state before the mobile process is suspended.
    void             suspend();
    Q_INVOKABLE void stop();
    Q_INVOKABLE bool seek(const QString &sourceUri, qint64 positionMs);
    Q_INVOKABLE void attachVideoOutput(QObject *output);
    Q_INVOKABLE void detachVideoOutput(QObject *output);
    Q_INVOKABLE bool openWindow(const QString &sourceUri, const QString &title, const QString &previewUrl,
                                const QUrl &componentUrl, QObject *fileActions = nullptr);

signals:
    void currentSourceUriChanged();
    void stateChanged();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace AnyKeep

#endif // ANYKEEP_MEDIAPLAYBACKCONTROLLER_H
