#include <memory>

#include <QGuiApplication>
#include <QIcon>
#include <QPainter>
#include <QPalette>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickImageProvider>
#include <QQuickItem>
#include <QQuickView>
#include <QPointer>
#include <QPersistentModelIndex>
#include <QQuickWindow>
#include <QSettings>
#include <QtTest>

#include "activitylog.h"
#include "backupcontroller.h"
#include "mediagarbagecollector.h"
#include "mediachunkscheduler.h"
#include "filedraftstore.h"
#include "filefoldercatalogstore.h"
#include "foldercatalogmanager.h"
#include "localmediastore.h"
#include "notemanager.h"
#include "secureenvelope.h"

#include <QTemporaryDir>

#include "desktopeditorplatformbackend.h"
#include "desktopnoteeditorhost.h"
#include "draftmanager.h"
#include "noteeditor.h"
#include "pluginlistmodel.h"
#include "themediconimageprovider.h"
#include "windowgeometryutils.h"

#include "desktopqmltestsupport.h"
#include "editortestsupport.h"
#include "quicktestsupport.h"

using namespace AnyKeep;
using namespace AnyKeep::TestSupport;

class SettingsQmlTest : public QObject {
    Q_OBJECT

private slots:
    void desktopOptionsWindowModes_data()
    {
        QTest::addColumn<bool>("recovery");
        QTest::newRow("regular") << false;
        QTest::newRow("startup-recovery") << true;
    }

    void desktopOptionsWindowModes()
    {
        QFETCH(bool, recovery);
        QQmlEngine engine;
        installThemedIconImageProvider(&engine);
        // The recovery window must not depend on the models or preferences
        // initialized only after desktop integration is successfully loaded.
        QQmlComponent controllerComponent(&engine);
        const QByteArray common = R"qml(
            import QtQuick
            QtObject {
                property string recoveryMessage: ""
                property var pluginModel: null
                property int canceled: 0
                signal operationFailed(string message)
                function cancel() { canceled++ }
                function configurePlugin(id) {}
        )qml";
        const QByteArray regular = R"qml(
                property var priorityModel: null
                property var rulesModel: null
                property var mediaCleanup: null
                property var mediaScheduler: null
                property var mediaWorkspace: null
                property var mediaFileActions: null
                property var updates: null
                property bool showUpdates: false
                property bool showAutostart: false
                property bool askOnDelete: true
                property bool autostart: false
                property bool automaticUpdates: true
                property int menuNotesAmount: 15
                property font editorFont: Qt.font({family: "Sans Serif", pointSize: 12})
                property color titleColor: "#80ff0000"
                property var fontFamilies: ["Sans Serif"]
                property var shortcuts: []
                property string applyResult: "test-conflict"
                property int applied: 0
                function apply() { applied++; return applyResult }
        )qml";
        controllerComponent.setData(common + (recovery ? QByteArray() : regular) + "}", QUrl());
        QVERIFY2(controllerComponent.isReady(), qPrintable(controllerComponent.errorString()));
        std::unique_ptr<QObject> controller(controllerComponent.create());
        QVERIFY(controller);
        if (recovery)
            controller->setProperty("recoveryMessage", "Missing desktop integration");

        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/DesktopOptionsWindow.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> object(component.createWithInitialProperties(
            { { QStringLiteral("controller"), QVariant::fromValue(controller.get()) } }));
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.get());
        QVERIFY(window);
        window->show();

        auto *root = window->contentItem();
        QTRY_VERIFY(quickItemByName(root, QStringLiteral("animatedPluginsView")));
        if (recovery) {
            QVERIFY(!quickItemByName(root, QStringLiteral("generalOptionsPage")));
            QVERIFY(!quickItemByName(root, QStringLiteral("rulesView")));
            QVERIFY(!quickItemByName(root, QStringLiteral("acceptOptionsButton")));
            window->close();
        } else {
            QVERIFY(quickItemByName(root, QStringLiteral("animatedStoragePriorityView")));
            QVERIFY(quickItemByName(root, QStringLiteral("addStorage")));
            QVERIFY(quickItemByName(root, QStringLiteral("mediaStorageSettings")));
            QVERIFY(quickItemByName(root, QStringLiteral("rulesView")));
            auto *tabs = quickItemByName(root, QStringLiteral("optionsTabs"));
            auto *accept = quickItemByName(root, QStringLiteral("acceptOptionsButton"));
            QVERIFY(tabs);
            QVERIFY(accept);

            auto *content = quickItemByName(root, QStringLiteral("desktopOptionsContent"));
            auto *general = quickItemByName(root, QStringLiteral("generalOptionsPage"));
            auto *priority = quickItemByName(root, QStringLiteral("animatedStoragePriorityView"));
            QVERIFY(content);
            QVERIFY(general);
            QVERIFY(priority);
            QCOMPARE(tabs->property("count").toInt(), 6);
            QVERIFY(general->isVisible());
            QVERIFY(!priority->isVisible());
            const auto minimumWidth =
                QQmlProperty::read(content, QStringLiteral("Layout.minimumWidth"), qmlContext(content)).toReal();
            const auto minimumHeight =
                QQmlProperty::read(content, QStringLiteral("Layout.minimumHeight"), qmlContext(content)).toReal();
            QVERIFY(minimumWidth > 0);
            QVERIFY(minimumHeight > 0);
            QTRY_VERIFY(window->minimumWidth() >= minimumWidth);
            QTRY_VERIFY(window->minimumHeight() >= minimumHeight);
            window->resize(window->minimumSize());
            // The previous (larger) page also satisfies the height check.
            // Wait for Qt Quick to lay out the footer at the requested size.
            QVERIFY(waitForQuickFrame(root));
            QCOMPARE(window->size(), window->minimumSize());
            QVERIFY(general->height() >= general->implicitHeight() - 1);
            QVERIFY(accept->mapToItem(root, QPointF(0, accept->height())).y() <= root->height());
            QVERIFY(tabs->setProperty("currentIndex", 3));
            QTRY_VERIFY(priority->isVisible());
            QVERIFY(!general->isVisible());

            // A shortcut registration failure keeps the settings window
            // open and switches to the Shortcuts page, allowing retry.
            QVERIFY(QMetaObject::invokeMethod(accept, "clicked"));
            QCOMPARE(controller->property("applied").toInt(), 1);
            QCOMPARE(tabs->property("currentIndex").toInt(), 1);
            QVERIFY(window->isVisible());

            controller->setProperty("applyResult", QString());
            QVERIFY(QMetaObject::invokeMethod(accept, "clicked"));
            QCOMPARE(controller->property("applied").toInt(), 2);
        }
        QTRY_VERIFY(!window->isVisible());
        QCOMPARE(controller->property("canceled").toInt(), 1);
    }

    void restoredWindowGeometryIsConstrainedToAvailableScreens()
    {
        const QList<QRect> screens {
            QRect(0, 0, 1920, 1040),
            QRect(1920, 0, 2560, 1400),
        };

        QCOMPARE(WindowGeometryUtils::constrainToAvailableScreens(QRect(3900, 100, 560, 520), screens, QSize(320, 240)),
                 QRect(3900, 100, 560, 520));

        const QList<QRect> remaining { QRect(0, 0, 1920, 1040) };
        QCOMPARE(
            WindowGeometryUtils::constrainToAvailableScreens(QRect(3900, 100, 560, 520), remaining, QSize(320, 240)),
            QRect(1360, 100, 560, 520));
        QCOMPARE(
            WindowGeometryUtils::constrainToAvailableScreens(QRect(-400, -300, 2600, 1600), remaining, QSize(320, 240)),
            QRect(0, 0, 1920, 1040));
    }

    void themedIconsStayUntintedAndFallbackRecoloringIsExplicit()
    {
        QQmlEngine engine;
        installThemedIconImageProvider(&engine);
        auto *provider = dynamic_cast<QQuickImageProvider *>(engine.imageProvider(QStringLiteral("anykeepicons")));
        QVERIFY(provider);

        const auto request = [provider](const QString &id, const QSize &requestedSize = QSize(20, 20)) {
            QSize  actualSize;
            QImage image = provider->requestImage(id, &actualSize, requestedSize);
            return image;
        };

        const QIcon themed = QIcon::fromTheme(QStringLiteral("preferences-system-symbolic"));
        if (!themed.isNull()) {
            const QImage expected = themed.pixmap(20, 20).toImage();
            const QImage actual
                = request(QStringLiteral("preferences-system-symbolic/preferences-system-symbolic.svg/%23ff0000"));
            QCOMPARE(actual, expected);
        }

        const QString missingTheme = QStringLiteral("__missing_theme_icon__/");
        const QImage  original     = request(missingTheme + QStringLiteral("preferences-system-symbolic.svg/original"));
        const QImage  recolored = request(missingTheme + QStringLiteral("preferences-system-symbolic.svg/%23ff0000"));
        QVERIFY(!original.isNull());
        QVERIFY(!recolored.isNull());
        QCOMPARE(original.size(), recolored.size());
        QVERIFY(original != recolored);

        bool foundRedPixel = false;
        for (int y = 0; y < recolored.height() && !foundRedPixel; ++y) {
            for (int x = 0; x < recolored.width(); ++x) {
                const auto pixel = recolored.pixel(x, y);
                if (qAlpha(pixel) > 0 && qRed(pixel) == 255 && qGreen(pixel) == 0 && qBlue(pixel) == 0) {
                    foundRedPixel = true;
                    break;
                }
            }
        }
        QVERIFY(foundRedPixel);

        // The mobile navigation uses these exact fallback assets.  Keep the
        // extension in the resource URL: QIcon uses it to select the SVG
        // handler, whereas extensionless aliases can yield a null pixmap.
        QVERIFY(!request(missingTheme + QStringLiteral("pin.svg/auto")).isNull());
        QVERIFY(!request(missingTheme + QStringLiteral("anykeep-symbolic.svg/auto")).isNull());
        // The MIME icon can fall back to another icon *in the system theme*
        // before the generic bundled document SVG is used.
        const QImage genericFileFallback = request(
            QStringLiteral("__missing_theme_icon__/file-generic-symbolic.svg/original/cache/__missing_generic__"));
        QVERIFY(!genericFileFallback.isNull());
        const QIcon systemGeneric = QIcon::fromTheme(QStringLiteral("preferences-system-symbolic"));
        if (!systemGeneric.isNull()) {
            const QImage genericThemeImage = request(
                QStringLiteral("__missing_theme_icon__/file-generic-symbolic.svg/original/cache/preferences-system-symbolic"));
            QCOMPARE(genericThemeImage, systemGeneric.pixmap(QSize(20, 20)).toImage());
        }

        QImage expectedAtFractionalScale
            = QIcon(QStringLiteral(":/svg/preferences-system-symbolic.svg")).pixmap(QSize(25, 25)).toImage();
        {
            QPainter painter(&expectedAtFractionalScale);
            painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
            painter.fillRect(expectedAtFractionalScale.rect(), QColor(Qt::red));
        }
        const QImage recoloredAtFractionalScale
            = request(missingTheme + QStringLiteral("preferences-system-symbolic.svg/%23ff0000"), QSize(25, 25));
        QCOMPARE(recoloredAtFractionalScale, expectedAtFractionalScale);
    }

    void themedIconSourceTracksApplicationPalette()
    {
        class PaletteRestorer {
        public:
            PaletteRestorer() : original(QGuiApplication::palette()) {}
            ~PaletteRestorer()
            {
                QGuiApplication::setPalette(original);
                QCoreApplication::processEvents();
            }

            QPalette original;
        } restore;

        QQuickView quick;
        installThemedIconImageProvider(quick.engine());
        QQmlComponent component(quick.engine(), QUrl(QStringLiteral("qrc:/qml/ThemedIcon.qml")));
        QCOMPARE(component.status(), QQmlComponent::Ready);

        QVariantMap properties;
        properties.insert(QStringLiteral("themeName"), QStringLiteral("__missing_theme_icon__"));
        properties.insert(QStringLiteral("fallbackName"), QStringLiteral("preferences-system-symbolic.svg"));
        properties.insert(QStringLiteral("recolorFallback"), true);
        auto *item = qobject_cast<QQuickItem *>(component.createWithInitialProperties(properties));
        QVERIFY2(item, qPrintable(component.errorString()));
        quick.setContent(QUrl(QStringLiteral("qrc:/qml/ThemedIcon.qml")), &component, item);
        quick.show();

        const QUrl originalSource = item->property("iconSource").toUrl();
        QVERIFY(originalSource.isValid());

        QPalette changed = QGuiApplication::palette();
        changed.setColor(QPalette::Window, QColor(QStringLiteral("#123456")));
        changed.setColor(QPalette::WindowText, QColor(QStringLiteral("#fedcba")));
        changed.setColor(QPalette::Button, QColor(QStringLiteral("#234567")));
        changed.setColor(QPalette::ButtonText, QColor(QStringLiteral("#edcba9")));
        QGuiApplication::setPalette(changed);

        QTRY_VERIFY(item->property("iconSource").toUrl() != originalSource);
    }

    void mediaSelectionIsLimitedToVisibleUnusedFiles()
    {
        QQuickView quick;
        installThemedIconImageProvider(quick.engine());
        QQmlComponent controller(quick.engine());
        controller.setData(R"(
            import QtQuick
            QtObject {
                id: mockController
                property bool busy: false
                property string status: ""
                property string ownershipStatus: ""
                property string activityLog: ""
                property string opened: ""
                property bool mediaExportBusy: false
                property string mediaExportError: ""
                property bool downloading: false
                readonly property var mediaModel: mockController
                signal downloadFinished(string error)
                function fileInfo(token) { return { viewAvailable: token === "playable" } }
                function openMedia(model, token, url) { opened = token }
                property string removed: ""
                function removeUnused(tokens) { removed = tokens.join(",") }
                property var files: [
                    { id: "audio", used: true, mediaToken: "playable", bytes: 15 },
                    { id: "good", used: false, bytes: 10, removalToken: "healthy" },
                    { id: "bad", used: false, bytes: 20, problem: true, removalToken: "damaged" },
                    { id: "owned", used: true, bytes: 30, problem: true },
                    { id: "new", used: false, bytes: 40, problem: true, recent: true }
                ]
            }
        )", QUrl());
        std::unique_ptr<QObject> cleanup(controller.create());
        QVERIFY2(cleanup, qPrintable(controller.errorString()));
        quick.rootContext()->setContextProperty(QStringLiteral("mediaCleanupController"), cleanup.get());
        quick.rootContext()->setContextProperty(QStringLiteral("mediaOwnerFileActions"), cleanup.get());
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(360, 650);
        quick.setSource(QUrl(QStringLiteral("qrc:/qml/MediaStorageSettings.qml")));
        QCOMPARE(quick.status(), QQuickView::Ready);
        auto *root = quick.rootObject();
        QVERIFY(root && root->setProperty("panel", QStringLiteral("owners")));
        quick.show();
        auto *confirm = root->findChild<QObject *>(QStringLiteral("confirmMediaDeletion"));
        auto *filter = quickItemByName(root, QStringLiteral("mediaFilter"));
        auto *select = quickItemByName(root, QStringLiteral("selectUnusedMedia"));
        auto *remove = quickItemByName(root, QStringLiteral("removeUnusedMedia"));
        auto *list = quickItemByName(root, QStringLiteral("mediaOwnersList"));
        QVERIFY(confirm && filter && select && remove && list);
        QTRY_COMPARE(list->property("count").toInt(), 5);
        QTRY_VERIFY(list->property("currentItem").value<QQuickItem *>());
        auto *first = list->property("currentItem").value<QQuickItem *>();
        QVERIFY(first);
        auto *view = quickItemByName(first, QStringLiteral("viewOwnedMedia"));
        QVERIFY(view && view->isVisible() && view->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(view, "clicked"));
        QCOMPARE(cleanup->property("opened").toString(), QStringLiteral("playable"));
        QVERIFY(filter->setProperty("currentIndex", 3));
        QTRY_COMPARE(list->property("count").toInt(), 3);
        QVERIFY(QMetaObject::invokeMethod(select, "clicked"));
        QTRY_VERIFY(remove->isEnabled());
        QVERIFY(QMetaObject::invokeMethod(remove, "clicked"));
        QTRY_VERIFY(confirm->property("visible").toBool());
        QVERIFY(cleanup->property("removed").toString().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(confirm, "accept"));
        QCOMPARE(cleanup->property("removed").toString(), QStringLiteral("damaged"));
        QVERIFY(filter->setProperty("currentIndex", 1));
        QTRY_COMPARE(list->property("count").toInt(), 2);
        QVERIFY(!remove->isEnabled());
        QVERIFY(!select->isEnabled());
    }

    void mediaOwnerDetailsStayVisibleAfterResize()
    {
        QQuickView quick;
        installThemedIconImageProvider(quick.engine());
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(900, 700);
        quick.setSource(QUrl(QStringLiteral("qrc:/qml/MediaStorageSettings.qml")));
        QCOMPARE(quick.status(), QQuickView::Ready);
        auto *root = quick.rootObject();
        QVERIFY(root);
        quick.show();
        QVERIFY(root->setProperty("panel", QStringLiteral("owners")));
        auto *list = quickItemByName(root, QStringLiteral("mediaOwnersList"));
        QVERIFY(list);
        QTRY_VERIFY(list->width() > 0);
        const QVariantMap publication { { "source", "jingle" }, { "title", "publication-uuid" },
                                        { "note", "note-uuid" }, { "noteTitle", "Recording" },
                                        { "storageName", "Personal XMPP" }, { "kind", "attachment" } };
        const QVariantMap row { { QStringLiteral("owners"), QVariantList { publication } },
                                { QStringLiteral("name"), QStringLiteral("voice.wav") },
                                { QStringLiteral("kind"), QStringLiteral("blob") },
                                { QStringLiteral("identity"), QString(64, QLatin1Char('a')) } };
        QVERIFY(list->setProperty("model", QVariantList { row }));
        QTRY_VERIFY(quickItemByName(list, QStringLiteral("mediaOwnerDetails")));
        auto *details = quickItemByName(list, QStringLiteral("mediaOwnerDetails"));
        auto *actions = quickItemByName(list, QStringLiteral("mediaOwnerActions"));
        QVERIFY(actions);
        QVERIFY(details->property("text").toString().contains(QStringLiteral("voice.wav")));
        QVERIFY(details->property("readOnly").toBool());
        QVERIFY(details->property("selectByMouse").toBool());
        QVERIFY(QMetaObject::invokeMethod(details, "selectAll"));
        QCOMPARE(details->property("selectedText").toString(), details->property("text").toString());
        QVERIFY(QMetaObject::invokeMethod(details, "deselect"));
        auto *usage = quickItemByName(list, QStringLiteral("showMediaUsage"));
        auto *technical = quickItemByName(list, QStringLiteral("showMediaIdentifiers"));
        auto *identifier = quickItemByName(list, QStringLiteral("mediaFileId"));
        QVERIFY(usage && technical && identifier);
        QVERIFY(usage->setProperty("checked", true));
        QTRY_VERIFY(quickItemByName(list, QStringLiteral("mediaUsageDescription")));
        const auto title = quickItemByName(list, QStringLiteral("mediaUsageTitle"));
        const auto description = quickItemByName(list, QStringLiteral("mediaUsageDescription"));
        QVERIFY(title && description);
        const auto text = title->property("text").toString() + description->property("text").toString();
        QVERIFY(text.contains(QStringLiteral("Jingle")));
        QVERIFY(text.contains(QStringLiteral("Personal XMPP")));
        QVERIFY(text.contains(QStringLiteral("Recording")));
        QVERIFY(!text.contains(QStringLiteral("uuid")));
        QVERIFY(!identifier->isVisible());
        QVERIFY(technical->setProperty("checked", true));
        QTRY_VERIFY(identifier->isVisible());
        QVERIFY(usage->setProperty("checked", false));
        QTRY_VERIFY(!identifier->isVisible());
        for (int width : { 900, 360, 900 }) {
            quick.resize(width, 700);
            QTRY_COMPARE(root->width(), qreal(width));
            QVERIFY(waitForQuickFrame(list));
            QVERIFY(details->isVisible());
            QVERIFY(details->width() > list->width() / 2);
            QVERIFY(details->height() >= details->property("contentHeight").toReal());
            QVERIFY(actions->x() >= details->x() + details->width());
            QVERIFY(actions->x() + actions->width() <= list->width());
        }
    }

    void mediaStorageSettingsExposesCleanupAndLog()
    {
        ActivityLog history(2);
        QVERIFY(history.append(QStringLiteral("first"), QStringLiteral("2026-12-05 12:00:00.001")));
        QVERIFY(history.append(QStringLiteral("second")));
        QVERIFY(!history.append({}));
        QVERIFY(history.append(QStringLiteral("third"), QStringLiteral("2026-12-05 12:00:00.003")));
        QCOMPARE(history.entries().size(), 2);
        QVERIFY(!history.text().contains(QStringLiteral("first")));
        QVERIFY(history.text().endsWith(QStringLiteral("[2026-12-05 12:00:00.003] third")));
        QVERIFY(history.clear());
        QVERIFY(!history.clear());

        MediaChunkScheduler scheduler;
        scheduler.setBandwidthLimitBytesPerSecond(123456);
        QQuickView quick;
        quick.rootContext()->setContextProperty(QStringLiteral("mediaCleanupController"),
                                                MediaGarbageCollector::instance());
        quick.rootContext()->setContextProperty(QStringLiteral("mediaDownloadScheduler"), &scheduler);
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(500, 500);
        quick.setSource(QUrl(QStringLiteral("qrc:/qml/MediaStorageSettings.qml")));
        QCOMPARE(quick.status(), QQuickView::Ready);
        auto *root = quick.rootObject();
        QVERIFY(root);
        auto *rate = quickItemByName(root, QStringLiteral("mediaDownloadLimit"));
        QVERIFY(rate);
        QCOMPARE(rate->property("text").toString(), QStringLiteral("123456"));
        auto *logButton = quickItemByName(root, QStringLiteral("viewMediaCleanupLog"));
        QVERIFY(logButton && logButton->isEnabled());
        auto *cleanButton = quickItemByName(root, QStringLiteral("cleanMediaButton"));
        auto *ownersButton = quickItemByName(root, QStringLiteral("viewMediaOwners"));
        QVERIFY(cleanButton && ownersButton);
        quick.show();
        quick.resize(900, 550);
        QTRY_COMPARE(cleanButton->y(), logButton->y());
        QTRY_COMPARE(logButton->y(), ownersButton->y());
        quick.resize(320, 650);
        QTRY_VERIFY(cleanButton->y() < logButton->y());
        QTRY_VERIFY(logButton->y() < ownersButton->y());
        const auto closedHeight = root->implicitHeight();
        QVERIFY(root->setProperty("panel", QStringLiteral("log")));
        QTRY_VERIFY(root->implicitHeight() > closedHeight);
        quick.resize(900, 550);
        QTRY_COMPARE(root->width(), qreal(900));
        auto *log = quickItemByName(root, QStringLiteral("mediaCleanupLog"));
        QVERIFY(log && log->property("readOnly").toBool());
        auto *viewer = log->parentItem();
        while (viewer && viewer->metaObject()->indexOfProperty("logText") < 0)
            viewer = viewer->parentItem();
        QVERIFY(viewer);
        auto *viewport = quickItemByName(root, QStringLiteral("activityLogViewport"));
        QVERIFY(viewport);
        auto *scrollBar = quickItemByName(root, QStringLiteral("activityLogScrollBar"));
        QVERIFY(scrollBar);
        QTRY_VERIFY(viewport->width() > 0);
        QCOMPARE(viewport->width() + scrollBar->width(), viewport->parentItem()->width());
        QVERIFY(viewer->setProperty("logText", QString(3000, QLatin1Char('x'))));
        QTRY_VERIFY(viewport->height() > 100);
        QVERIFY(waitForQuickFrame(viewport));
        const auto oldViewportWidth = viewport->width();
        const auto oldContentHeight = viewport->property("contentHeight").toReal();
        quick.resize(700, 650);
        QTRY_COMPARE(root->width(), qreal(700));
        QTRY_VERIFY(viewport->width() < oldViewportWidth);
        QTRY_VERIFY(viewport->property("contentHeight").toReal() > oldContentHeight);
        QTRY_VERIFY(viewport->height() > 100);
        QVERIFY(viewer->setProperty("logText", QStringLiteral("one\nerror two\nthree")));
        auto *search = quickItemByName(root, QStringLiteral("activityLogSearch"));
        auto *filter = quickItemByName(root, QStringLiteral("activityLogFilter"));
        QVERIFY(search && filter);
        QVERIFY(search->setProperty("text", QStringLiteral("ERROR")));
        QVERIFY(filter->setProperty("checked", true));
        QTRY_COMPARE(log->property("text").toString(), QStringLiteral("error two"));
        QVERIFY(filter->setProperty("checked", false));
        QTRY_COMPARE(log->property("text").toString(), QStringLiteral("one\nerror two\nthree"));
        QVERIFY(QMetaObject::invokeMethod(viewer, "clearView"));
        QTRY_VERIFY(log->property("text").toString().isEmpty());
        QVERIFY(viewer->setProperty("logText", QStringLiteral("one\nerror two\nthree\nfour")));
        QTRY_COMPARE(log->property("text").toString(), QStringLiteral("four"));
    }

    void backupDialogKeepsArchiveAndEncryptionIndependent()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto key = SecureEnvelope::generateMasterKey();
        DraftManager drafts(std::make_unique<FileDraftStore>(directory.filePath(QStringLiteral("drafts")), key));
        FolderCatalogManager folders(std::make_unique<FileFolderCatalogStore>(
            directory.filePath(QStringLiteral("folders")), key));
        LocalMediaStore media(directory.filePath(QStringLiteral("media")), key);
        BackupController controller(*NoteManager::instance(), drafts, folders, media, directory.path());
        QQmlEngine engine;
        QQuickWindow window;
        window.resize(800, 700);
        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/BackupDialog.qml")));
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> dialog(component.createWithInitialProperties({
            { QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller)) },
            { QStringLiteral("parent"), QVariant::fromValue(window.contentItem()) }
        }));
        QVERIFY2(dialog, qPrintable(component.errorString()));
        window.show();
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "open"));

        auto *encrypt = dialog->findChild<QObject *>(QStringLiteral("backupEncrypt"));
        auto *archive = dialog->findChild<QObject *>(QStringLiteral("backupArchive"));
        auto *password = dialog->findChild<QObject *>(QStringLiteral("backupExportPassword"));
        auto *confirm = dialog->findChild<QObject *>(QStringLiteral("backupPasswordConfirmation"));
        auto *start = dialog->findChild<QObject *>(QStringLiteral("backupStart"));
        QVERIFY(encrypt && archive && password && confirm && start);
        QVERIFY(dialog->setProperty("exportFolder", QUrl::fromLocalFile(directory.path())));
        QTRY_VERIFY(start->property("enabled").toBool());
        QVERIFY(!encrypt->property("checked").toBool());
        QVERIFY(archive->setProperty("checked", true));
        QVERIFY(!encrypt->property("checked").toBool());
        QTRY_VERIFY(start->property("enabled").toBool());
        QVERIFY(encrypt->setProperty("checked", true));
        QVERIFY(archive->property("checked").toBool());
        QTRY_VERIFY(!start->property("enabled").toBool());
        QVERIFY(password->setProperty("text", QStringLiteral("backup password")));
        QVERIFY(confirm->setProperty("text", QStringLiteral("other password")));
        QTRY_VERIFY(!start->property("enabled").toBool());
        QVERIFY(confirm->setProperty("text", QStringLiteral("backup password")));
        QTRY_VERIFY(start->property("enabled").toBool());
        QVERIFY(archive->setProperty("checked", false));
        QVERIFY(encrypt->property("checked").toBool());
        QTRY_VERIFY(start->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "close"));
        QTRY_VERIFY(password->property("text").toString().isEmpty());
        QTRY_VERIFY(confirm->property("text").toString().isEmpty());
    }

    void addingRemoteStorageShowsAccountFields()
    {
        SettingsFormTestController form;
        QQmlEngine engine;
        QQuickWindow window;
        window.resize(420, 520);
        QQmlComponent modelComponent(&engine);
        modelComponent.setData(R"qml(
            import QtQuick
            QtObject {
                required property var form
                function storageTypes() {
                    return [{ id: "files", name: "Files", local: true },
                            { id: "remote", name: "Account", local: false,
                              iconSource: "qrc:/icons/plugin" }]
                }
                function beginSetup(type) { return type === "remote" ? form : null }
                function cancelSetup() {}
            }
        )qml", QUrl());
        std::unique_ptr<QObject> model(modelComponent.createWithInitialProperties({
            { QStringLiteral("form"), QVariant::fromValue(static_cast<QObject *>(&form)) }
        }));
        QVERIFY2(model, qPrintable(modelComponent.errorString()));
        QQmlComponent component(&engine, QUrl(QStringLiteral("qrc:/qml/StorageInstanceDialog.qml")));
        std::unique_ptr<QObject> dialog(component.createWithInitialProperties({
            { QStringLiteral("storageModel"), QVariant::fromValue(model.get()) },
            { QStringLiteral("parent"), QVariant::fromValue(window.contentItem()) }
        }));
        QVERIFY2(dialog, qPrintable(component.errorString()));
        window.show();
        QVERIFY(QMetaObject::invokeMethod(dialog.get(), "add"));
        auto *type = dialog->findChild<QObject *>(QStringLiteral("storageType"));
        auto *icon = dialog->findChild<QObject *>(QStringLiteral("selectedStorageIcon"));
        auto *fields = dialog->findChild<QQuickItem *>(QStringLiteral("storageAccountForm"));
        QVERIFY(type && icon && fields);
        QTRY_VERIFY(dialog->property("visible").toBool());
        QVERIFY(!fields->isVisible());
        QVERIFY(type->setProperty("currentIndex", 1));
        QTRY_VERIFY(icon->property("source").toUrl() == QUrl(QStringLiteral("qrc:/icons/plugin")));
        QTRY_VERIFY(quickItemByName(fields, QStringLiteral("settingsFieldEditor-0")));
        QTRY_VERIFY(fields->isVisible() && fields->height() > 0);
        QVERIFY(dialog->property("height").toReal() <= window.height());
        QVERIFY(type->setProperty("currentIndex", 0));
        QTRY_VERIFY(!fields->isVisible());
        QVERIFY(!dialog->property("setup").value<QObject *>());
    }

    void genericSettingsFormCreatesBoundEditors()
    {
        SettingsFormTestController controller;
        QQmlEngine                 engine;
        QQmlComponent              component(&engine, QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")));
        QCOMPARE(component.status(), QQmlComponent::Ready);

        QVariantMap properties;
        properties.insert(QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller)));
        std::unique_ptr<QObject> form(component.createWithInitialProperties(properties));
        QVERIFY2(form, qPrintable(component.errorString()));
        auto *formItem = qobject_cast<QQuickItem *>(form.get());
        QVERIFY(formItem);
        for (int row = 0; row < controller.rowCount(); ++row) {
            const auto objectName = QStringLiteral("settingsFieldEditor-%1").arg(row);
            QTRY_VERIFY2(quickItemByName(formItem, objectName), qPrintable(objectName));
        }
        auto *usage = quickItemByName(formItem, QStringLiteral("settingsFieldEditor-3"));
        QVERIFY(usage);
        QVERIFY(usage->property("textFormat").toInt() != 0);

        const auto progress = [&] { return quickItemByName(formItem, QStringLiteral("settingsFieldProgress-1")); };
        QVERIFY(!progress());
        controller.setProgress(-1.0);
        QTRY_VERIFY(progress());
        QPointer<QQuickItem> bar = progress();
        QVERIFY(bar->property("indeterminate").toBool());
        controller.setProgress(0.0);
        QTRY_VERIFY(bar && !bar->property("indeterminate").toBool());
        controller.setProgress(0.42);
        QTRY_COMPARE(bar->property("value").toDouble(), 0.42);
        controller.setProgress({});
        QTRY_VERIFY(!progress());
        QVERIFY(!controller.dirty());
    }

    void genericSettingsFormCanShowOnlySelectedFields()
    {
        SettingsFormTestController controller;
        QQmlEngine                 engine;
        QQmlComponent              component(&engine, QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")));
        QCOMPARE(component.status(), QQmlComponent::Ready);

        QVariantMap properties;
        properties.insert(QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(&controller)));
        properties.insert(QStringLiteral("includedIndices"), QVariantList { 0, 2 });
        std::unique_ptr<QObject> form(component.createWithInitialProperties(properties));
        QVERIFY2(form, qPrintable(component.errorString()));
        auto *formItem = qobject_cast<QQuickItem *>(form.get());
        QVERIFY(formItem);
        QTRY_VERIFY(quickItemByName(formItem, QStringLiteral("settingsFieldEditor-0")));
        QTRY_VERIFY(quickItemByName(formItem, QStringLiteral("settingsFieldEditor-2")));
        QVERIFY(!quickItemByName(formItem, QStringLiteral("settingsFieldEditor-1")));
        QVERIFY(!quickItemByName(formItem, QStringLiteral("settingsFieldEditor-3")));
    }

    void settingsListsUseAnimatedReordering()
    {
        const auto exercise = [](bool pluginMode) {
            SettingsReorderTestModel model;
            QQuickView             quick;
            quick.setResizeMode(QQuickView::SizeRootObjectToView);
            quick.resize(360, 180);
            installThemedIconImageProvider(quick.engine());
            quick.rootContext()->setContextProperty(QStringLiteral("settingsReorderModel"), &model);
            quick.rootContext()->setContextProperty(QStringLiteral("settingsPluginMode"), pluginMode);
            quick.setSource(QUrl(QStringLiteral("qrc:/qml/AnimatedSettingsList.qml")));
            QCOMPARE(quick.status(), QQuickView::Ready);
            quick.show();
            QTest::qWait(30);

            auto *root = qobject_cast<QQuickItem *>(quick.rootObject());
            QVERIFY(root);
            QCOMPARE(root->property("backgroundColor").value<QColor>(),
                     QGuiApplication::palette().color(QPalette::Base));
            auto *first  = quickItemByName(root, QStringLiteral("settingsRow-a"));
            auto *second = quickItemByName(root, QStringLiteral("settingsRow-b"));
            auto *last   = quickItemByName(root, QStringLiteral("settingsRow-c"));
            QTRY_VERIFY(first);
            QTRY_VERIFY(second);
            QTRY_VERIFY(last);
            auto *onlineBadge  = quickItemByName(root, QStringLiteral("settingsConnectivityBadge-a"));
            auto *offlineBadge = quickItemByName(root, QStringLiteral("settingsConnectivityBadge-b"));
            auto *localBadge   = quickItemByName(root, QStringLiteral("settingsConnectivityBadge-c"));
            QTRY_VERIFY(onlineBadge);
            QTRY_VERIFY(offlineBadge);
            QTRY_VERIFY(localBadge);
            QCOMPARE(onlineBadge->property("visible").toBool(), !pluginMode);
            QCOMPARE(offlineBadge->property("visible").toBool(), !pluginMode);
            QCOMPARE(localBadge->property("visible").toBool(), false);
            if (!pluginMode) {
                QCOMPARE(first->property("subtitle").toString(), QStringLiteral("Online"));
                QCOMPARE(second->property("subtitle").toString(), QStringLiteral("Offline"));
                // A live disconnect must update the badge label through
                // QAbstractItemModel::dataChanged, not a restarted page.
                model.setConnectivityA(1);
                QTRY_COMPARE(first->property("subtitle").toString(), QStringLiteral("Offline"));
            }
            if (pluginMode) {
                auto *firstCheck  = quickItemByName(root, QStringLiteral("settingsPolicyCheck-a"));
                auto *secondCheck = quickItemByName(root, QStringLiteral("settingsPolicyCheck-b"));
                auto *configure   = quickItemByName(root, QStringLiteral("settingsConfigureButton-a"));
                QTRY_VERIFY(firstCheck);
                QTRY_VERIFY(secondCheck);
                QTRY_VERIFY(configure);
                const qreal firstX  = firstCheck->mapToItem(root, QPointF()).x();
                const qreal secondX = secondCheck->mapToItem(root, QPointF()).x();
                QVERIFY(qAbs(firstX - secondX) < 0.5);
                QVERIFY(configure->mapToItem(root, QPointF()).x() < firstX);
            }

            const QPointF from = first->mapToItem(root, QPointF(13, first->height() / 2));
            const QPointF to   = last->mapToItem(root, QPointF(13, last->height() / 2));
            QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, from.toPoint());
            for (int step = 1; step <= 8; ++step)
                QTest::mouseMove(&quick, (from + (to - from) * (qreal(step) / 8)).toPoint(), 15);
            QTRY_VERIFY(root->property("dragging").toBool());
            QTRY_COMPARE(root->property("previewCount").toInt(), 1);
            QQuickItem *preview = nullptr;
            QTRY_VERIFY(preview = quickItemByName(root, QStringLiteral("settingsDragPreviewItem-0")));
            QVERIFY(preview->isVisible());
            QVERIFY(preview->width() > 0 && preview->height() > 0);
            auto *previewBranch = quickChildBranch(root, preview);
            auto *listBranch = quickChildBranch(root, first);
            QVERIFY(previewBranch && listBranch && previewBranch != listBranch);
            QVERIFY(previewBranch->z() > listBranch->z());
            QTRY_VERIFY(second->property("reorderOffset").toReal() < -1);

            QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, to.toPoint());
            QTRY_VERIFY(!root->property("dragging").toBool());
            QCOMPARE(model.ids(), QStringList({ QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("a") }));
            QCOMPARE(model.storageMoves, pluginMode ? 0 : 1);
            QCOMPARE(model.pluginMoves, pluginMode ? 1 : 0);
        };

        exercise(false);
        exercise(true);

        // PluginListModel persists through its source and synchronously resets
        // itself during the drop. Keep that real lifecycle covered as well.
        SettingsPluginSource source;
        PluginListModel      model(&source);
        QQuickView         quick;
        quick.setResizeMode(QQuickView::SizeRootObjectToView);
        quick.resize(360, 180);
        installThemedIconImageProvider(quick.engine());
        quick.rootContext()->setContextProperty(QStringLiteral("settingsReorderModel"), &model);
        quick.rootContext()->setContextProperty(QStringLiteral("settingsPluginMode"), true);
        quick.setSource(QUrl(QStringLiteral("qrc:/qml/AnimatedSettingsList.qml")));
        QCOMPARE(quick.status(), QQuickView::Ready);
        quick.show();
        QTest::qWait(30);

        auto *root  = qobject_cast<QQuickItem *>(quick.rootObject());
        auto *first = quickItemByName(root, QStringLiteral("settingsRow-a"));
        auto *last  = quickItemByName(root, QStringLiteral("settingsRow-c"));
        QTRY_VERIFY(first);
        QTRY_VERIFY(last);
        const QPointF from = first->mapToItem(root, QPointF(13, first->height() / 2));
        const QPointF to   = last->mapToItem(root, QPointF(13, last->height() / 2));
        QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, from.toPoint());
        for (int step = 1; step <= 8; ++step)
            QTest::mouseMove(&quick, (from + (to - from) * (qreal(step) / 8)).toPoint(), 15);
        QTRY_VERIFY(root->property("dragging").toBool());
        QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, to.toPoint());
        QTRY_VERIFY(!root->property("dragging").toBool());
        QCOMPARE(source.ids, QStringList({ QStringLiteral("b"), QStringLiteral("c"), QStringLiteral("a") }));
        QCOMPARE(source.orderChanges, 1);
    }

    void mobileStoragePriorityUsesHoldInsteadOfScroll()
    {
        SettingsReorderTestModel model;
        QStringList ids { QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c") };
        for (int index = 3; index < 12; ++index)
            ids.append(QString::number(index));
        model.setIds(ids);
        QQuickView view;
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(360, 380);
        installThemedIconImageProvider(view.engine());
        QString error;
        QVERIFY2(loadQuickFixture(&view, QUrl(QStringLiteral("qrc:/qml/StoragesPage.qml")),
                                  { { QStringLiteral("storageModel"), QVariant::fromValue(&model) } }, &error),
                 qPrintable(error));
        auto *root = view.rootObject();
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *list = quickItemByName(root, QStringLiteral("mobileStoragesList"));
        QVERIFY(list);
        QSignalSpy settings(root, SIGNAL(openSettings(QString,QString)));
        QVERIFY(settings.isValid());
        QSignalSpy moved(&model, &QAbstractItemModel::rowsMoved);
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
        const QPersistentModelIndex stableIndex(model.index(1, 0));
        QQuickItem *first = nullptr;
        QQuickItem *third = nullptr;
        QTRY_VERIFY((first = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-a"))));
        QTRY_VERIFY((third = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-c"))));
        const auto center = [](QQuickItem *item) {
            return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
        };
        const auto body = [](QQuickItem *row) {
            return row->mapToScene(QPointF(60, row->height() / 2)).toPoint();
        };
        auto *device = QTest::createTouchDevice();
        const auto initialY = list->property("contentY").toReal();
        for (bool menuSwipe : { false, true }) {
            list->setProperty("contentY", initialY);
            QTRY_VERIFY((third = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-c"))));
            auto *button = quickVisibleItemByName(third, QStringLiteral("mobileStorageMenuButton-c"));
            auto *menu = third->findChild<QObject *>(QStringLiteral("mobileStoragePriorityMenu-c"));
            QVERIFY(button);
            QVERIFY(menu);
            const QPoint start = menuSwipe ? center(button) : body(third);
            QVERIFY(start.y() > 100 && start.y() < view.height());
            QTest::touchEvent(&view, device).press(0, start);
            for (int step = 1; step <= 8; ++step) {
                QTest::touchEvent(&view, device).move(0, start - QPoint(0, step * 12));
                QTest::qWait(15);
                QVERIFY(!root->property("dragging").toBool());
            }
            QTest::touchEvent(&view, device).release(0, start - QPoint(0, 96));
            QTRY_VERIFY(list->property("contentY").toReal() > initialY + 20);
            QTRY_VERIFY_WITH_TIMEOUT(!list->property("moving").toBool(), 5000);
            QVERIFY(!menu->property("visible").toBool());
            QCOMPARE(settings.count(), 0);
            QCOMPARE(model.ids(), ids);
        }

        list->setProperty("contentY", initialY);
        QTRY_VERIFY((first = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-a"))));
        QTRY_VERIFY((third = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-c"))));
        const QPoint start = body(first);
        QTest::touchEvent(&view, device).press(0, start);
        QTRY_VERIFY_WITH_TIMEOUT(root->property("dragging").toBool(), 2500);
        QTest::touchEvent(&view, device).release(0, start);
        QTRY_VERIFY(!root->property("dragging").toBool());
        QCOMPARE(moved.count(), 0);
        QCOMPARE(settings.count(), 0);

        QTRY_VERIFY((first = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-a"))));
        QTRY_VERIFY((third = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-c"))));
        const QPoint from = body(first);
        const QPoint to = body(third);
        QTest::touchEvent(&view, device).press(0, from);
        QTRY_VERIFY_WITH_TIMEOUT(root->property("dragging").toBool(), 2500);
        QVERIFY(!list->property("interactive").toBool());
        for (int step = 1; step <= 8; ++step)
            QTest::touchEvent(&view, device).move(0, from + (to - from) * step / 8);
        QTest::touchEvent(&view, device).release(0, to);
        QTRY_VERIFY(!root->property("dragging").toBool());
        QTRY_VERIFY(list->property("interactive").toBool());
        ids.move(0, 2);
        QCOMPARE(model.ids(), ids);
        QCOMPARE(moved.count(), 1);
        QCOMPARE(reset.count(), 0);
        QCOMPARE(stableIndex.data(SettingsReorderTestModel::StorageIdRole).toString(), QStringLiteral("b"));
        QCOMPARE(settings.count(), 0);

        QTRY_VERIFY((first = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-a"))));
        // rowsMoved precedes the ListView layout. The old position may
        // already belong to the next delegate when the touch is delivered.
        QTRY_VERIFY(qAbs(body(first).y() - to.y()) < first->height() / 2);
        const QPoint tap = body(first);
        QTest::touchEvent(&view, device).press(0, tap);
        QTest::touchEvent(&view, device).release(0, tap);
        QTRY_COMPARE(settings.count(), 1);
        QCOMPARE(settings.first().first().toString(), QStringLiteral("a"));
        QCOMPARE(moved.count(), 1);

        // The explicit menu is also accessible without a drag gesture.
        QTRY_VERIFY((first = quickVisibleItemByName(root, QStringLiteral("mobileStorageRow-a"))));
        auto *menuButton = quickVisibleItemByName(first, QStringLiteral("mobileStorageMenuButton-a"));
        auto *menu = first->findChild<QObject *>(QStringLiteral("mobileStoragePriorityMenu-a"));
        QVERIFY(menuButton);
        QVERIFY(menu);
        const QPoint menuPoint = center(menuButton);
        QTest::touchEvent(&view, device).press(0, menuPoint);
        QVERIFY(!menu->property("visible").toBool());
        QTest::touchEvent(&view, device).release(0, menuPoint);
        QTRY_VERIFY(menu->property("opened").toBool());
        auto *up = menu->findChild<QQuickItem *>(QStringLiteral("mobileStorageMoveUp-a"));
        QVERIFY(up);
        QVERIFY(up->isEnabled());
        QVERIFY(up->window());
        QVERIFY(waitForQuickFrame(up));
        const QPoint upPoint = center(up);
        QVERIFY(QRect(QPoint(), up->window()->size()).contains(upPoint));
        QTest::touchEvent(up->window(), device).press(0, upPoint);
        QTest::touchEvent(up->window(), device).release(0, upPoint);
        QTRY_COMPARE(moved.count(), 2);
        ids.move(2, 1);
        QCOMPARE(model.ids(), ids);
        QCOMPARE(settings.count(), 1);
        QCOMPARE(reset.count(), 0);
    }

    void quickWindowClearColorTracksApplicationPalette()
    {
        class PaletteRestorer {
        public:
            PaletteRestorer() : original(QGuiApplication::palette()) {}
            ~PaletteRestorer()
            {
                QGuiApplication::setPalette(original);
                QCoreApplication::processEvents();
            }

            QPalette original;
        } restore;

        const QColor initialBase(QStringLiteral("#334455"));
        QPalette     initial = QGuiApplication::palette();
        initial.setColor(QPalette::Base, initialBase);
        QGuiApplication::setPalette(initial);

        DraftManager          drafts(std::make_unique<MemoryDraftStore>());
        NoteEditor            editor(plainNote(), drafts);
        DesktopNoteEditorHost host(&editor);
        QCOMPARE(host.quickView()->color(), initialBase);

        const QColor changedBase(QStringLiteral("#f1f3f4"));
        QPalette     changed = QGuiApplication::palette();
        changed.setColor(QPalette::Base, changedBase);
        QGuiApplication::setPalette(changed);

        QTRY_COMPARE(host.quickView()->color(), changedBase);
    }

    void customSpellingDictionaryPersistsAndCanBeEdited()
    {
        QSettings      settings;
        const QString  key      = QStringLiteral("editor/customSpellingDictionary");
        const QVariant previous = settings.value(key);

        {
            DesktopEditorPlatformBackend backend;
            backend.setCustomSpellingDictionary(
                { QStringLiteral("Beta"), QStringLiteral("alpha"), QStringLiteral("ALPHA"), QStringLiteral(" ") });
            const auto words = backend.customSpellingDictionary();
            QCOMPARE(words.size(), 2);
            QVERIFY(words.contains(QStringLiteral("alpha")));
            QVERIFY(words.contains(QStringLiteral("Beta")));
        }
        {
            DesktopEditorPlatformBackend backend;
            const auto                   words = backend.customSpellingDictionary();
            QCOMPARE(words.size(), 2);
            QVERIFY(words.contains(QStringLiteral("alpha")));
            QVERIFY(words.contains(QStringLiteral("Beta")));
        }

        if (previous.isValid())
            settings.setValue(key, previous);
        else
            settings.remove(key);
    }
};

QTEST_MAIN(SettingsQmlTest)

#include "settingsqml_test.moc"
