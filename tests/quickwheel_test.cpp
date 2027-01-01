#include "desktop/quickwheel.h"

#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QtTest>

class QuickWheelTest : public QObject {
    Q_OBJECT

    static void send(QQuickWindow &window, int angle, ulong time)
    {
        const QPoint local(50, 50);
        QWheelEvent event(local, window.mapToGlobal(local), {}, QPoint(0, angle), Qt::NoButton,
                          Qt::NoModifier, Qt::NoScrollPhase, false);
        event.setTimestamp(time);
        QCoreApplication::sendEvent(&window, &event);
    }

private slots:
    void distance_data()
    {
        QTest::addColumn<QByteArray>("qml");
        QTest::newRow("editor-list") << QByteArray(R"(
            import QtQuick
            ListView {
                width: 240; height: 200; model: 1000
                delegate: Item { width: 240; height: 40 }
            })");
        QTest::newRow("notes-tree") << QByteArray(R"(
            import QtQuick
            TreeView {
                width: 240; height: 200
                model: ListModel { Component.onCompleted: { for (let i=0; i<1000; ++i) append({n:i}) } }
                delegate: Item { implicitWidth: 240; implicitHeight: 40 }
            })");
        QTest::newRow("settings") << QByteArray(R"(
            import QtQuick
            Flickable { width: 240; height: 200; contentHeight: 40000 }
        )");
    }

    void distance()
    {
        QFETCH(QByteArray, qml);
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(qml, QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QQuickWindow window;
        window.resize(240, 200);
        QScopedPointer<QQuickItem> view(qobject_cast<QQuickItem *>(component.create()));
        QVERIFY2(view, qPrintable(component.errorString()));
        view->setParentItem(window.contentItem());
        window.show();
        QTRY_VERIFY(view->property("contentHeight").toReal() > 2000);
        const auto y = [&] { return view->property("contentY").toReal(); };
        const qreal step = QGuiApplication::styleHints()->wheelScrollLines() * 24.0;
        QVERIFY(step > 0);
        AnyKeep::QuickWheel filter;
        for (int interval : { 200, 2 }) {
            view->setProperty("contentY", 0);
            for (int i = 0; i < 8; ++i)
                send(window, -120, 1000 + interval * i);
            QCOMPARE(y(), 8 * step);
            send(window, 240, 3000);
            QCOMPARE(y(), 6 * step);
            send(window, -60, 3001);
            QCOMPARE(y(), 6.5 * step);
            QVERIFY(!view->property("flicking").toBool());
        }
    }

    void nativeInput()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nFlickable { width: 240; height: 200; contentHeight: 4000 }", QUrl());
        QScopedPointer<QObject> view(component.create());
        QVERIFY2(view, qPrintable(component.errorString()));

        // An item filter runs after the application filter, before Qt starts a flick.
        struct Receiver final : QObject {
            int count = 0;
            bool eventFilter(QObject *, QEvent *event) override
            {
                if (event->type() != QEvent::Wheel)
                    return false;
                ++count;
                return true;
            }
        } receiver;
        view->installEventFilter(&receiver);
        AnyKeep::QuickWheel filter;
        const auto deliver = [&](QPoint pixels, QPoint angle, Qt::KeyboardModifiers mods, Qt::ScrollPhase phase) {
            QWheelEvent event({}, {}, pixels, angle, Qt::NoButton, mods, phase, false);
            QCoreApplication::sendEvent(view.data(), &event);
        };
        deliver({0, -10}, {0, -120}, Qt::NoModifier, Qt::NoScrollPhase);
        deliver({}, {0, -120}, Qt::NoModifier, Qt::ScrollUpdate);
        deliver({}, {0, -120}, Qt::ControlModifier, Qt::NoScrollPhase);
        deliver({}, {-120, 0}, Qt::NoModifier, Qt::NoScrollPhase);
        view->setProperty("interactive", false);
        deliver({}, {0, -120}, Qt::NoModifier, Qt::NoScrollPhase);
        QCOMPARE(receiver.count, 5);
        QCOMPARE(view->property("contentY").toReal(), 0.0);
    }

    void nested()
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            Flickable {
                width: 240; height: 200; contentHeight: 4000
                Flickable {
                    objectName: "inner"
                    width: 240; height: 180; contentHeight: 300
                    topMargin: 10; bottomMargin: 15
                }
            })", QUrl());
        QQuickWindow window;
        window.resize(240, 200);
        QScopedPointer<QQuickItem> outer(qobject_cast<QQuickItem *>(component.create()));
        QVERIFY2(outer, qPrintable(component.errorString()));
        outer->setParentItem(window.contentItem());
        auto *inner = outer->findChild<QQuickItem *>(QStringLiteral("inner"));
        QVERIFY(inner);
        window.show();
        AnyKeep::QuickWheel filter;
        inner->setProperty("contentY", 130);
        send(window, -120, 100);
        QCOMPARE(inner->property("contentY").toReal(), 135.0);
        QCOMPARE(outer->property("contentY").toReal(), 0.0);
        send(window, -120, 101);
        QVERIFY(outer->property("contentY").toReal() > 0);
        outer->setProperty("contentY", 0);
        inner->setProperty("contentY", 0);
        send(window, 120, 102);
        QCOMPARE(inner->property("contentY").toReal(), -10.0);
    }
};

QTEST_MAIN(QuickWheelTest)
#include "quickwheel_test.moc"
