#include <QGuiApplication>
#include <QAction>
#include <QAbstractListModel>
#include <QQmlContext>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickItem>
#include <QSignalSpy>
#include <QStyleHints>
#include <QTimer>
#include <QQuickWindow>
#include <QtTest>

#include "desktopdialogs.h"
#include "stickynotesintegrationinterface.h"
#include "stickynotewindow.h"

#include "quicktestsupport.h"

using namespace AnyKeep;

class TestStickyNotesService final : public QObject, public StickyNotesServiceInterface {
    Q_OBJECT
public:
    QString noteJson(const QUuid &stickyId) const override
    {
        return QString::fromUtf8(QJsonDocument(QJsonObject {
            { "stickyId", stickyId.toString(QUuid::WithoutBraces) },
            { "title", title }, { "body", body }, { "format", format }
        }).toJson(QJsonDocument::Compact));
    }

    bool open(const QUuid &id) override
    {
        opened = id;
        return true;
    }

    bool unpin(const QUuid &id) override
    {
        unpinned = id;
        return true;
    }

    QObject *notifier() override { return this; }

    void replaceContents(const QString &newTitle, const QString &newBody, const QString &newFormat)
    {
        title = newTitle;
        body = newBody;
        format = newFormat;
        emit notesChanged();
    }

    QString title = QStringLiteral("Title");
    QString body = QStringLiteral("Body");
    QString format = QStringLiteral("plainText");
    QUuid opened;
    QUuid unpinned;

signals:
    void notesChanged();
};

class TestTrayNotesModel final : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QString query MEMBER query NOTIFY queryChanged)
    Q_PROPERTY(bool searchInText MEMBER searchInText NOTIFY searchInTextChanged)
public:
    int rowCount(const QModelIndex & = {}) const override { return 0; }
    QVariant data(const QModelIndex &, int) const override { return {}; }
    Q_INVOKABLE void openNote(int) {}
    QString query;
    bool searchInText = false;
signals:
    void queryChanged();
    void searchInTextChanged();
};

class DesktopUtilityWindowsTest : public QObject {
    Q_OBJECT

private slots:
    void dismissingRecoveryChoiceDoesNotAccept()
    {
        const bool previous = QGuiApplication::quitOnLastWindowClosed();
        QGuiApplication::setQuitOnLastWindowClosed(false);
        bool found = false;
        QTimer action;
        action.setSingleShot(false);
        connect(&action, &QTimer::timeout, this, [&] {
            for (auto *window : QGuiApplication::topLevelWindows()) {
                if (window->objectName() == QStringLiteral("desktopChoiceDialog")) {
                    action.stop();
                    found = true;
                    window->close();
                    break;
                }
            }
        });
        action.start(10);
        const int choice = DesktopDialogs::choose(QStringLiteral("Recovery"), QStringLiteral("Test"),
            {QStringLiteral("Recreate"), QStringLiteral("Quit")}, 1);
        QGuiApplication::setQuitOnLastWindowClosed(previous);
        QVERIFY(found);
        QCOMPARE(choice, -1);
    }

    void explicitRecoveryChoiceReturnsSelectedButton()
    {
        const bool previous = QGuiApplication::quitOnLastWindowClosed();
        QGuiApplication::setQuitOnLastWindowClosed(false);
        bool clicked = false;
        QTimer action;
        action.setSingleShot(false);
        connect(&action, &QTimer::timeout, this, [&] {
            for (auto *window : QGuiApplication::topLevelWindows()) {
                if (window->objectName() != QStringLiteral("desktopChoiceDialog"))
                    continue;
                action.stop();
                auto *quickWindow = qobject_cast<QQuickWindow *>(window);
                auto *button = quickWindow ? TestSupport::quickItemByName(quickWindow->contentItem(),
                    QStringLiteral("desktopChoiceButton-1")) : nullptr;
                clicked = button && QMetaObject::invokeMethod(button, "clicked");
                if (!clicked)
                    window->close();
                break;
            }
        });
        action.start(10);
        const int choice = DesktopDialogs::choose(QStringLiteral("Recovery"), QStringLiteral("Test"),
            {QStringLiteral("Recreate"), QStringLiteral("Quit")}, 1);
        QGuiApplication::setQuitOnLastWindowClosed(previous);
        QVERIFY(clicked);
        QCOMPARE(choice, 1);
    }

    void trayTextSearchAppearsOnlyForNonBlankQuery()
    {
        TestTrayNotesModel model;
        QAction action(QStringLiteral("Test"));
        QQuickView view;
        auto *context = view.rootContext();
        context->setContextProperty(QStringLiteral("trayNotesModel"), &model);
        context->setContextProperty(QStringLiteral("trayContextOnly"), false);
        context->setContextProperty(QStringLiteral("trayVisibleRows"), 15);
        context->setContextProperty(QStringLiteral("trayPopup"), &view);
        for (const auto name : {"trayNewAction", "trayManagerAction", "trayOptionsAction",
                                "trayAboutAction", "trayQuitAction", "trayStatusAction"})
            context->setContextProperty(QString::fromLatin1(name), &action);
        view.setSource(QUrl(QStringLiteral("qrc:/qml/DesktopTrayPopup.qml")));
        QCOMPARE(view.status(), QQuickView::Ready);
        view.show();
        auto *search = TestSupport::quickItemByName(view.rootObject(), QStringLiteral("traySearchField"));
        auto *checkbox = TestSupport::quickItemByName(view.rootObject(), QStringLiteral("traySearchInText"));
        QVERIFY(search);
        QVERIFY(checkbox);
        QVERIFY(!checkbox->isVisible());
        model.setProperty("query", QStringLiteral("   "));
        QVERIFY(!checkbox->isVisible());
        model.setProperty("query", QStringLiteral("hello"));
        QTRY_VERIFY(checkbox->isVisible());
        model.setProperty("query", QString());
        QTRY_VERIFY(!checkbox->isVisible());
    }

    void contentsAndActionsStayBoundToService()
    {
        TestStickyNotesService service;
        const auto id = QUuid::createUuid();
        StickyNoteWindow window(id, &service);
        QCOMPARE(window.status(), QQuickView::Ready);
        QCOMPARE(window.minimumSize(), QSize(220, 140));
        QVERIFY(window.flags().testFlag(Qt::FramelessWindowHint));

        auto *title = TestSupport::quickItemByName(window.rootObject(), QStringLiteral("stickyTitle"));
        auto *body = TestSupport::quickItemByName(window.rootObject(), QStringLiteral("stickyBody"));
        auto *unpin = TestSupport::quickItemByName(window.rootObject(), QStringLiteral("stickyUnpinButton"));
        QVERIFY(title);
        QVERIFY(body);
        QVERIFY(unpin);
        QCOMPARE(title->property("text").toString(), service.title);
        QCOMPARE(body->property("text").toString(), service.body);

        QSignalSpy changed(&window, &StickyNoteWindow::noteChanged);
        service.replaceContents(QStringLiteral("Updated"), QStringLiteral("<b>HTML</b>"), QStringLiteral("html"));
        QCOMPARE(changed.size(), 1);
        QCOMPARE(title->property("text").toString(), service.title);
        QCOMPARE(body->property("text").toString(), service.body);
        QVERIFY(window.noteIsHtml());
        service.replaceContents(service.title, service.body, service.format);
        QCOMPARE(changed.size(), 1);

        window.resize(300, 220);
        window.show();
        QTRY_VERIFY(window.isExposed());
        QTRY_VERIFY(unpin->width() > 0 && unpin->height() > 0);

        // A click below the drag threshold must not move the sticky window.
        const auto initialGeometry = window.geometry();
        window.beginGesture(QPointF(initialGeometry.topLeft()), false);
        const int jitter = qMax(0, QGuiApplication::styleHints()->startDragDistance() - 1);
        window.updateGesture(QPointF(initialGeometry.topLeft()) + QPointF(jitter, 0));
        window.endGesture();
        QCOMPARE(window.geometry(), initialGeometry);

        window.openNote();
        QCOMPARE(service.opened, id);
        TestSupport::clickQuickItem(&window, unpin);
        QTRY_COMPARE(service.unpinned, id);
    }

    void aboutPageShowsVersionAndInstructionAction()
    {
        QQuickView window;
        window.setInitialProperties({ { QStringLiteral("appVersion"), QStringLiteral("4.1-test") } });
        window.setSource(QUrl(QStringLiteral("qrc:/qml/AboutWindow.qml")));
        QCOMPARE(window.status(), QQuickView::Ready);
        auto *root = window.rootObject();
        auto *version = TestSupport::quickItemByName(root, QStringLiteral("aboutVersion"));
        auto *instructions = TestSupport::quickItemByName(root, QStringLiteral("aboutInstructionsButton"));
        auto *close = TestSupport::quickItemByName(root, QStringLiteral("aboutCloseButton"));
        QVERIFY(version);
        QVERIFY(instructions);
        QVERIFY(close);
        QCOMPARE(version->property("text").toString(), QStringLiteral("AnyKeep 4.1-test"));
        QSignalSpy instructionsRequested(root, SIGNAL(instructionsRequested()));
        QSignalSpy closeRequested(root, SIGNAL(closeRequested()));
        QVERIFY(QMetaObject::invokeMethod(instructions, "clicked"));
        QCOMPARE(instructionsRequested.size(), 1);
        QVERIFY(QMetaObject::invokeMethod(close, "clicked"));
        QCOMPARE(closeRequested.size(), 1);
    }

    void restoredPresentationDoesNotAcceptFocus()
    {
        TestStickyNotesService service;
        StickyNoteWindow window(QUuid::createUuid(), &service, true);
        QCOMPARE(window.status(), QQuickView::Ready);
        QVERIFY(window.flags().testFlag(Qt::WindowDoesNotAcceptFocus));
        QCOMPARE(window.color(), QColor(Qt::transparent));
    }

    void hidingFlushesGeometryWithoutDelayedRewrite()
    {
        TestStickyNotesService service;
        StickyNoteWindow window(QUuid::createUuid(), &service);
        QCOMPARE(window.status(), QQuickView::Ready);
        window.show();
        QSignalSpy committed(&window, &StickyNoteWindow::geometryCommitted);
        window.resize(410, 270);
        QTRY_COMPARE(window.size(), QSize(410, 270));
        QCoreApplication::processEvents();
        window.hide();

        // Dismissal removes the saved geometry after hiding. There must not
        // be a second deferred commit which recreates the deleted entry.
        QVERIFY(!committed.isEmpty());
        QCOMPARE(committed.constLast().constFirst().toRect(), window.geometry());
        const auto commitsAtHide = committed.size();
        QTest::qWait(350);
        QCOMPARE(committed.size(), commitsAtHide);
    }
};

QTEST_MAIN(DesktopUtilityWindowsTest)

#include "desktoputilitywindows_test.moc"
