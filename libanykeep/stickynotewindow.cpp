#include "stickynotewindow.h"

#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStyleHints>
#include <QSurfaceFormat>
#include <QVariant>
#include <QUrl>

#include "stickynotesintegrationinterface.h"

namespace AnyKeep {

namespace {
    constexpr int MinimumWidth  = 220;
    constexpr int MinimumHeight = 140;

    Qt::WindowFlags stickyWindowFlags(bool restoring)
    {
        const auto type = QGuiApplication::platformName() == QLatin1String("xcb") ? Qt::Window : Qt::Tool;
        auto flags = type | Qt::FramelessWindowHint;
        // QWindow has no WA_ShowWithoutActivating. Restored sticky
        // presentations are passive; their double-click still opens a note.
        if (restoring)
            flags |= Qt::WindowDoesNotAcceptFocus;
        return flags;
    }
}

StickyNoteWindow::StickyNoteWindow(const QUuid &stickyId, StickyNotesServiceInterface *service, bool restoring) :
    stickyId_(stickyId), service_(service)
{
    setFlags(stickyWindowFlags(restoring));
    auto surfaceFormat = format();
    surfaceFormat.setAlphaBufferSize(8);
    setFormat(surfaceFormat);
    setColor(Qt::transparent);
    setMinimumSize(QSize(MinimumWidth, MinimumHeight));
    setTitle(tr("AnyKeep Sticky Note"));
    setResizeMode(QQuickView::SizeRootObjectToView);

    geometryCommitTimer_.setSingleShot(true);
    geometryCommitTimer_.setInterval(250);
    connect(&geometryCommitTimer_, &QTimer::timeout, this, &StickyNoteWindow::commitGeometry);
    const auto geometryChanged = [this] {
        if (isVisible())
            geometryCommitTimer_.start();
    };
    connect(this, &QWindow::xChanged, this, geometryChanged);
    connect(this, &QWindow::yChanged, this, geometryChanged);
    connect(this, &QWindow::widthChanged, this, geometryChanged);
    connect(this, &QWindow::heightChanged, this, geometryChanged);
    connect(this, &QWindow::visibleChanged, this, [this](bool visible) {
        // Flush a pending save before hiding. Dismissal then removes the
        // geometry entry synchronously, so no delayed write can recreate it.
        if (!visible && geometryCommitTimer_.isActive())
            commitGeometry();
    });

    if (service_ && service_->notifier())
        connect(service_->notifier(), SIGNAL(notesChanged()), this, SLOT(refresh()));
    refresh();
    setInitialProperties({ { QStringLiteral("stickyWindow"), QVariant::fromValue(static_cast<QObject *>(this)) } });
    setSource(QUrl(QStringLiteral("qrc:/qml/StickyNote.qml")));
}

StickyNoteWindow::~StickyNoteWindow()
{
    setSource(QUrl());
    if (geometryCommitTimer_.isActive())
        commitGeometry();
}

void StickyNoteWindow::refresh()
{
    const auto document = QJsonDocument::fromJson(service_ ? service_->noteJson(stickyId_).toUtf8() : QByteArray {});
    const auto object   = document.object();
    const auto title    = object.value(QStringLiteral("title")).toString(tr("[No Title]"));
    const auto body     = object.value(QStringLiteral("body")).toString();
    const bool html     = object.value(QStringLiteral("format")).toString() == QLatin1String("html");
    if (title_ == title && body_ == body && html_ == html)
        return;
    title_ = title;
    body_  = body;
    html_  = html;
    emit noteChanged();
}

void StickyNoteWindow::openNote()
{
    if (service_)
        service_->open(stickyId_);
}

void StickyNoteWindow::unpinNote()
{
    if (service_)
        service_->unpin(stickyId_);
}

void StickyNoteWindow::beginGesture(const QPointF &globalPosition, bool resize)
{
    pressGlobalPosition_ = globalPosition.toPoint();
    pressGeometry_       = geometry();
    gesturePressed_      = true;
    resizeGesture_       = resize;
    moving_              = false;
    nativeGesture_       = false;
}

void StickyNoteWindow::updateGesture(const QPointF &globalPosition)
{
    if (!gesturePressed_ || nativeGesture_)
        return;

    const QPoint delta = globalPosition.toPoint() - pressGlobalPosition_;
    if (!moving_) {
        // A click (including either click of a double-click) must not start a
        // native window move. Wait until the ordinary desktop drag threshold.
        if (delta.manhattanLength() < qMax(1, QGuiApplication::styleHints()->startDragDistance()))
            return;
        moving_ = true;
        nativeGesture_ = resizeGesture_ ? startSystemResize(Qt::RightEdge | Qt::BottomEdge) : startSystemMove();
        if (nativeGesture_)
            return;
    }

    // Fall back to direct geometry changes on platforms without the native
    // interactive operation. Wayland compositors normally take the path above.
    if (resizeGesture_)
        resize(qMax(MinimumWidth, pressGeometry_.width() + delta.x()),
               qMax(MinimumHeight, pressGeometry_.height() + delta.y()));
    else
        setPosition(pressGeometry_.topLeft() + delta);
}

void StickyNoteWindow::endGesture()
{
    const bool manualMove = gesturePressed_ && moving_ && !nativeGesture_;
    gesturePressed_ = false;
    moving_         = false;
    nativeGesture_  = false;
    if (manualMove)
        commitGeometry();
}

void StickyNoteWindow::commitGeometry()
{
    geometryCommitTimer_.stop();
    emit geometryCommitted(geometry());
}

} // namespace AnyKeep
