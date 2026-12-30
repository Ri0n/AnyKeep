#ifndef STICKYNOTEWINDOW_H
#define STICKYNOTEWINDOW_H

#include <QPoint>
#include <QQuickView>
#include <QTimer>
#include <QUuid>

#include "anykeep_export.h"

namespace AnyKeep {

class StickyNotesServiceInterface;

class ANYKEEP_EXPORT StickyNoteWindow : public QQuickView {
    Q_OBJECT
    Q_PROPERTY(QString noteTitle READ noteTitle NOTIFY noteChanged)
    Q_PROPERTY(QString noteBody READ noteBody NOTIFY noteChanged)
    Q_PROPERTY(bool noteIsHtml READ noteIsHtml NOTIFY noteChanged)

public:
    StickyNoteWindow(const QUuid &stickyId, StickyNotesServiceInterface *service, bool restoring = false);
    ~StickyNoteWindow() override;

    QUuid   stickyId() const { return stickyId_; }
    QString noteTitle() const { return title_; }
    QString noteBody() const { return body_; }
    bool    noteIsHtml() const { return html_; }

    Q_INVOKABLE void openNote();
    Q_INVOKABLE void unpinNote();
    Q_INVOKABLE void beginGesture(const QPointF &globalPosition, bool resize);
    Q_INVOKABLE void updateGesture(const QPointF &globalPosition);
    Q_INVOKABLE void endGesture();

public slots:
    void refresh();

signals:
    void noteChanged();
    void geometryCommitted(const QRect &geometry);

private:
    void commitGeometry();

    QUuid                        stickyId_;
    StickyNotesServiceInterface *service_ = nullptr;
    QString                      title_;
    QString                      body_;
    bool                         html_ = false;
    QPoint                       pressGlobalPosition_;
    QRect                        pressGeometry_;
    QTimer                       geometryCommitTimer_;
    bool                         gesturePressed_ = false;
    bool                         resizeGesture_ = false;
    bool                         moving_ = false;
    bool                         nativeGesture_ = false;
};

} // namespace AnyKeep

#endif // STICKYNOTEWINDOW_H
