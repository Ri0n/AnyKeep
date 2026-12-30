#pragma once

#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QVariantMap>
#include <QtTest>

namespace AnyKeep::TestSupport {

// QtTest exposes keyClicks(QString) for QWidget only. Send the same
// individual key events to a real QWindow instead of synthesizing a paste.
inline void typeKeys(QWindow *window, const QString &text)
{
    for (const auto character : text) {
        Q_ASSERT(character.unicode() <= 0xff);
        QTest::keyClick(window, character.toLatin1());
    }
}


// A popup can emit opened() before its actions have their final geometry.
// Wait for the layout to reach the screen before computing touch coordinates.
inline bool waitForQuickFrame(QQuickItem *item)
{
    auto *window = item->window();
    if (!window)
        return false;
    QSignalSpy frame(window, &QQuickWindow::frameSwapped);
    window->update();
    return QTest::qWaitFor([&frame] { return !frame.isEmpty(); });
}

template <typename View>
bool loadQuickFixture(View *view, const QUrl &source, const QVariantMap &properties, QString *error)
{
    auto *component = new QQmlComponent(view->engine(), source, view);
    if (!component->isReady()) {
        *error = component->errorString();
        delete component;
        return false;
    }
    QObject *object = component->createWithInitialProperties(properties);
    if (!object) {
        *error = component->errorString();
        delete component;
        return false;
    }
    view->setContent(source, component, object);
    return true;
}

inline QQuickItem *quickItemByName(QQuickItem *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem *child : root->childItems())
        if (auto *match = quickItemByName(child, name))
            return match;
    return nullptr;
}

inline QQuickItem *quickVisibleItemByName(QQuickItem *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name && root->isVisible())
        return root;
    for (QQuickItem *child : root->childItems())
        if (auto *match = quickVisibleItemByName(child, name))
            return match;
    return nullptr;
}

inline QQuickItem *quickItemByNameAndProperty(QQuickItem *root, const QString &name, const char *property,
                                              const QVariant &value)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name && root->property(property) == value)
        return root;
    for (auto *child : root->childItems())
        if (auto *match = quickItemByNameAndProperty(child, name, property, value))
            return match;
    return nullptr;
}

// A child's z value cannot raise it above a sibling of its visual parent.
inline QQuickItem *quickChildBranch(QQuickItem *root, QQuickItem *descendant)
{
    for (auto *item = descendant; item && item != root; item = item->parentItem())
        if (item->parentItem() == root)
            return item;
    return nullptr;
}

inline QQuickItem *ancestorWithProperty(QQuickItem *item, const char *propertyName)
{
    for (auto *candidate = item; candidate; candidate = candidate->parentItem())
        if (candidate->property(propertyName).isValid())
            return candidate;
    return nullptr;
}

template <typename Window> void clickQuickItem(Window *window, QQuickItem *item)
{
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
}

template <typename Window>
void moveMouseAlong(Window *window, const QPointF &from, const QPointF &to, int steps, int delayMs = 15,
                    int settleMs = 0)
{
    for (int step = 1; step <= steps; ++step) {
        QTest::mouseMove(window, (from + (to - from) * (qreal(step) / steps)).toPoint(), delayMs);
        if (settleMs > 0)
            QTest::qWait(settleMs);
    }
}

} // namespace AnyKeep::TestSupport
