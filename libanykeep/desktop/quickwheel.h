#pragma once

#include <QGuiApplication>
#include <QQuickItem>
#include <QStyleHints>
#include <QWheelEvent>

namespace AnyKeep {

// Filter the item delivery, not the window event. Qt Quick still picks the
// target and gives controls inside the view the first chance to handle it.
class QuickWheel final : public QObject {
public:
    explicit QuickWheel(QObject *parent = nullptr) : QObject(parent) { qApp->installEventFilter(this); }

protected:
    bool eventFilter(QObject *receiver, QEvent *event) override
    {
        if (event->type() != QEvent::Wheel)
            return false;

        auto *wheel = static_cast<QWheelEvent *>(event);
        if (wheel->phase() != Qt::NoScrollPhase || !wheel->pixelDelta().isNull()
            || wheel->modifiers() != Qt::NoModifier || wheel->angleDelta().x() || !wheel->angleDelta().y()
            || wheel->device()->type() == QInputDevice::DeviceType::TouchPad)
            return false;

        // Flickable has no public C++ header. Use its QML properties, also
        // inherited by ListView, TreeView and the viewport of ScrollView.
        if (!receiver->inherits("QQuickFlickable") || !receiver->property("interactive").toBool())
            return false;
        auto *view = static_cast<QQuickItem *>(receiver);
        if (view->property("dragging").toBool()
            || view->property("flickableDirection").toString() == QLatin1String("HorizontalFlick"))
            return false;

        // Match the nominal Qt Quick wheel step, without estimating velocity
        // from event timestamps or replacing unfinished flick animations.
        constexpr qreal pixelsPerLine = 24.0;
        constexpr qreal unitsPerNotch = 120.0;
        const qreal step = QGuiApplication::styleHints()->wheelScrollLines() * pixelsPerLine;
        const qreal origin = view->property("originY").toReal();
        const qreal top = origin - view->property("topMargin").toReal();
        const qreal bottom = origin + view->property("contentHeight").toReal()
            + view->property("bottomMargin").toReal() - view->height();
        const qreal y = view->property("contentY").toReal();
        const qreal delta = -qreal(wheel->angleDelta().y()) / unitsPerNotch * step;
        if (bottom <= top || (delta < 0 && y <= top) || (delta > 0 && y >= bottom) || delta == 0) {
            wheel->ignore(); // let an enclosing view scroll
            return true;
        }

        view->setProperty("contentY", qBound(top, y + delta, bottom));
        wheel->accept();
        return true;
    }
};

} // namespace AnyKeep
