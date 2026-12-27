#include <QElapsedTimer>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QPalette>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWidget>
#include <QQuickView>
#include <QStandardItemModel>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QtTest>

#include "desktopnoteeditorhost.h"
#include "draftmanager.h"
#include "noteeditor.h"
#include "notesmanagerwindow.h"
#include "themediconimageprovider.h"

#include "desktopqmltestsupport.h"
#include "editortestsupport.h"
#include "notesmanagerqml_test.h"
#include "quicktestsupport.h"

using namespace AnyKeep;
using namespace AnyKeep::TestSupport;

void NotesManagerQmlTest::recentNoteSwipeClosesEveryDeleteAction()
{
    QQuickWidget quick;
    quick.setResizeMode(QQuickWidget::SizeRootObjectToView);
    quick.resize(360, 220);
    installThemedIconImageProvider(quick.engine());

    QStandardItemModel notesModel;
    notesModel.setItemRoleNames({
        { Qt::UserRole + 1, "storageId" },
        { Qt::UserRole + 2, "noteId" },
        { Qt::UserRole + 3, "itemType" },
        { Qt::UserRole + 4, "title" },
    });
    const auto appendNote = [&notesModel](const QString &id) {
        auto *item = new QStandardItem;
        item->setData(QStringLiteral("storage"), Qt::UserRole + 1);
        item->setData(id, Qt::UserRole + 2);
        item->setData(1, Qt::UserRole + 3);
        item->setData(id, Qt::UserRole + 4);
        notesModel.appendRow(item);
    };
    appendNote(QStringLiteral("first"));
    appendNote(QStringLiteral("second"));
    quick.rootContext()->setContextProperty(QStringLiteral("swipeNotesModel"), &notesModel);

    QQmlComponent component(quick.engine());
    component.setData(R"QML(
        import QtQuick
        import QtQuick.Controls
        import QtQuick.Controls.Material
        import "notelist" as NoteList

        Item {
            readonly property color expectedTouchTitleColor: Material.foreground
            NoteList.NoteCollectionView {
                anchors.fill: parent
                model: swipeNotesModel
                nativeModelHierarchy: false
                touchActions: true
                swipeDeleteEnabled: true
                allowNoteDrag: false
                allowGroupDrag: false
                rowObjectNameProvider: function(item) {
                    return "swipeRow-" + item.noteId
                }
            }
        }
    )QML",
                      QUrl(QStringLiteral("qrc:/qml/SwipeHarness.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QObject *root = component.create();
    QVERIFY2(root, qPrintable(component.errorString()));
    quick.setContent(QUrl(QStringLiteral("qrc:/qml/SwipeHarness.qml")), &component, root);
    quick.show();

    auto       *rootItem = qobject_cast<QQuickItem *>(root);
    QQuickItem *second   = nullptr;
    QQuickItem *action   = nullptr;
    QTRY_VERIFY((second = quickItemByName(rootItem, QStringLiteral("swipeRow-second"))));

    // An Android-style touch delegate must render its model's title.  A
    // missing Label or role binding used to look like a blank note in Recent.
    QQuickItem *titleLabel = nullptr;
    QTRY_VERIFY((titleLabel = quickItemByName(rootItem, QStringLiteral("noteTitle-storage-second"))));
    QTRY_COMPARE(titleLabel->property("text").toString(), QStringLiteral("second"));
    QCOMPARE(titleLabel->property("color").value<QColor>(),
             rootItem->property("expectedTouchTitleColor").value<QColor>());
    const QModelIndex secondIndex = notesModel.index(1, 0);
    QVERIFY(notesModel.setData(secondIndex, QStringLiteral("Updated title"), Qt::UserRole + 4));
    QTRY_COMPARE(titleLabel->property("text").toString(), QStringLiteral("Updated title"));

    QVERIFY(QMetaObject::invokeMethod(second, "openDeleteSwipe"));
    QTRY_VERIFY((action = quickItemByName(rootItem, QStringLiteral("noteSwipeDelete-storage-second"))));
    QTRY_VERIFY(action->opacity() > 0.99);
    QVERIFY(QMetaObject::invokeMethod(second, "closeDeleteSwipe"));
    QTRY_VERIFY(action->opacity() < 0.01);
}

void NotesManagerQmlTest::touchNoteCollectionDistinguishesTapScrollAndHold()
{
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.resize(360, 220);
    installThemedIconImageProvider(view.engine());

    QStandardItemModel notesModel;
    notesModel.setItemRoleNames({
        { Qt::UserRole + 1, "storageId" },
        { Qt::UserRole + 2, "noteId" },
        { Qt::UserRole + 3, "itemType" },
        { Qt::UserRole + 4, "title" },
    });
    for (int i = 0; i < 24; ++i) {
        auto *item = new QStandardItem;
        const auto id = QString::number(i);
        item->setData(QStringLiteral("storage"), Qt::UserRole + 1);
        item->setData(id, Qt::UserRole + 2);
        item->setData(1, Qt::UserRole + 3);
        item->setData(id, Qt::UserRole + 4);
        notesModel.appendRow(item);
    }
    view.rootContext()->setContextProperty(QStringLiteral("touchSelectionNotesModel"), &notesModel);

    QQmlComponent component(view.engine());
    component.setData(R"QML(
        import QtQuick
        import QtQuick.Controls
        import "notelist" as NoteList

        Item {
            id: harness
            property int activationCount: 0
            property int contextCount: 0
            property int dropCount: 0
            property string droppedNoteId: ""

            NoteList.NoteCollectionView {
                id: notes
                objectName: "touchSelectionCollection"
                anchors.fill: parent
                model: touchSelectionNotesModel
                nativeModelHierarchy: false
                flatNoteRows: true
                touchActions: true
                allowNoteDrag: true
                allowGroupDrag: false
                swipeDeleteEnabled: true
                rowObjectNameProvider: function(item) { return "touchSelectionRow-" + item.noteId }
                noteActivateHandler: function(item) { ++harness.activationCount }
                noteContextHandler: function(item, position) { ++harness.contextCount }
                commitHandler: function(payload, boundary, target) {
                    ++harness.dropCount
                    harness.droppedNoteId = payload.notes[0].noteId
                    return true
                }
            }
        }
    )QML",
                      QUrl(QStringLiteral("qrc:/qml/TouchSelectionHarness.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QObject *root = component.create();
    QVERIFY2(root, qPrintable(component.errorString()));
    view.setContent(QUrl(QStringLiteral("qrc:/qml/TouchSelectionHarness.qml")), &component, root);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));

    auto       *rootItem   = qobject_cast<QQuickItem *>(root);
    QQuickItem *collection = nullptr;
    QQuickItem *tree       = nullptr;
    QQuickItem *first      = nullptr;
    QQuickItem *firstMenu  = nullptr;
    QQuickItem *firstCheck = nullptr;
    QTRY_VERIFY((collection = quickItemByName(rootItem, QStringLiteral("touchSelectionCollection"))));
    QTRY_VERIFY((tree = quickItemByName(rootItem, QStringLiteral("noteCollectionView"))));
    QTRY_VERIFY((first = quickVisibleItemByName(rootItem, QStringLiteral("touchSelectionRow-0"))));
    QTRY_VERIFY((firstMenu = quickVisibleItemByName(first, QStringLiteral("noteMenuButton-storage-0"))));
    QTRY_VERIFY((firstCheck = quickItemByName(first, QStringLiteral("noteSelectionCheckBox-storage-0"))));
    QVERIFY(!quickVisibleItemByName(first, QStringLiteral("noteReorderHandle-storage-0")));
    QVERIFY(!firstCheck->isVisible());

    auto *device = QTest::createTouchDevice();
    const auto center = [](QQuickItem *item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint();
    };
    const auto tap = [&view, device](const QPoint &position) {
        QTest::touchEvent(&view, device).press(0, position);
        QTest::touchEvent(&view, device).release(0, position);
    };

    tap(center(first));
    QTRY_COMPARE(root->property("activationCount").toInt(), 1);
    QCOMPARE(collection->property("selectedNotes").toMap().size(), 0);

    const auto overflowPosition = center(firstMenu);
    QTest::touchEvent(&view, device).press(0, overflowPosition);
    QCOMPARE(root->property("contextCount").toInt(), 0);
    QTest::touchEvent(&view, device).release(0, overflowPosition);
    QTRY_COMPARE(root->property("contextCount").toInt(), 1);
    QCOMPARE(root->property("activationCount").toInt(), 1);
    QVERIFY(!collection->property("selectionMode").toBool());

    // Swiping from either the old left grip or the new overflow button
    // must scroll, not start a drag, open a note or open a menu.
    for (bool fromMenu : { false, true }) {
        tree->setProperty("contentY", 0);
        QQuickItem *fourth = nullptr;
        QTRY_VERIFY((fourth = quickVisibleItemByName(rootItem, QStringLiteral("touchSelectionRow-3"))));
        auto *menu = quickVisibleItemByName(fourth, QStringLiteral("noteMenuButton-storage-3"));
        QVERIFY(menu);
        const auto start = fromMenu ? center(menu) : fourth->mapToScene(QPointF(18, fourth->height() / 2)).toPoint();
        QVERIFY(start.y() > 100 && start.y() < view.height());
        QTest::touchEvent(&view, device).press(0, start);
        for (int step = 1; step <= 8; ++step) {
            QTest::touchEvent(&view, device).move(0, start - QPoint(0, step * 12));
            QTest::qWait(15);
            QVERIFY(!collection->property("dragging").toBool());
        }
        QTest::touchEvent(&view, device).release(0, start - QPoint(0, 96));
        QTRY_VERIFY(tree->property("contentY").toReal() > 20);
        QTRY_VERIFY_WITH_TIMEOUT(!collection->property("scrolling").toBool(), 3000);
        QCOMPARE(root->property("activationCount").toInt(), 1);
        QCOMPARE(root->property("contextCount").toInt(), 1);
        QCOMPARE(root->property("dropCount").toInt(), 0);
    }

    tree->setProperty("contentY", 0);
    QTRY_VERIFY((first = quickVisibleItemByName(rootItem, QStringLiteral("touchSelectionRow-0"))));
    const auto source = center(first);
    // A stationary hold lifts the note but releasing without motion cancels.
    QTest::touchEvent(&view, device).press(0, source);
    QTRY_VERIFY_WITH_TIMEOUT(collection->property("dragging").toBool(), 2500);
    QTRY_COMPARE(collection->property("previewCount").toInt(), 1);
    QTest::touchEvent(&view, device).release(0, source);
    QTRY_VERIFY(!collection->property("dragging").toBool());
    QCOMPARE(root->property("dropCount").toInt(), 0);
    QCOMPARE(root->property("activationCount").toInt(), 1);

    // The next hold/move uses the same reorder controller as desktop. A
    // release must complete exactly one drag, never navigate to the note.
    QTest::touchEvent(&view, device).press(0, source);
    QTRY_VERIFY_WITH_TIMEOUT(collection->property("dragging").toBool(), 2500);
    const auto destination = source + QPoint(0, 68);
    QTest::touchEvent(&view, device).move(0, destination);
    QTRY_VERIFY(collection->property("dragTranslationY").toReal() > 50);
    QTest::touchEvent(&view, device).release(0, destination);
    QTRY_COMPARE(root->property("dropCount").toInt(), 1);
    QTRY_VERIFY(!collection->property("dragging").toBool());
    QCOMPARE(root->property("droppedNoteId").toString(), QStringLiteral("0"));
    QCOMPARE(root->property("activationCount").toInt(), 1);
    QCOMPARE(root->property("contextCount").toInt(), 1);
    tap(center(first));
    QTRY_COMPARE(root->property("activationCount").toInt(), 2);

    // Explicit selection still lets users tap additional rows to toggle them.
    QVERIFY(QMetaObject::invokeMethod(collection, "setNoteSelected",
                                      Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject *>(first))),
                                      Q_ARG(QVariant, QVariant(true))));
    QTRY_VERIFY(collection->property("selectionMode").toBool());
    QTRY_VERIFY((firstCheck = quickVisibleItemByName(first, QStringLiteral("noteSelectionCheckBox-storage-0"))));
    QQuickItem *second = nullptr;
    QTRY_VERIFY((second = quickVisibleItemByName(rootItem, QStringLiteral("touchSelectionRow-1"))));
    tap(center(second));
    QTRY_COMPARE(collection->property("selectedNotes").toMap().size(), 2);
    QCOMPARE(root->property("activationCount").toInt(), 2);
    tap(center(first));
    tap(center(second));
    QTRY_VERIFY(!collection->property("selectionMode").toBool());

    // Share-target pickers still only support tap-to-open.
    collection->setProperty("shareTargetMode", true);
    QTRY_VERIFY(!first->property("touchMenuVisible").toBool());
    QVERIFY(!quickVisibleItemByName(first, QStringLiteral("noteReorderHandle-storage-0")));
    QVERIFY(!collection->property("selectionMode").toBool());
    tap(center(first));
    QTRY_COMPARE(root->property("activationCount").toInt(), 3);
    QCOMPARE(root->property("contextCount").toInt(), 1);
    QTest::touchEvent(&view, device).press(0, source);
    QTest::qWait(QGuiApplication::styleHints()->mousePressAndHoldInterval() + 100);
    QVERIFY(!collection->property("dragging").toBool());
    QTest::touchEvent(&view, device).release(0, source);
    QCOMPARE(root->property("activationCount").toInt(), 3);
}

void NotesManagerQmlTest::notesManagerOutsideDropRecyclesOrPermanentlyDeletes()
{
    QQuickWidget quick;
    quick.setResizeMode(QQuickWidget::SizeRootObjectToView);
    quick.resize(420, 300);
    installThemedIconImageProvider(quick.engine());

    QQmlComponent component(quick.engine());
    component.setData(R"QML(
        import QtQuick
        import QtQuick.Controls

        Item {
            id: harness
            objectName: "permanentDropHarness"
            property bool askPermanent: false

            ListModel {
                id: notes
                ListElement { storageId: "storage"; noteId: "ordinary"; itemType: 1; title: "Ordinary" }
                ListElement { storageId: "storage"; noteId: "recycled"; itemType: 1; title: "Recycled" }
            }

            QtObject {
                id: workspace
                objectName: "permanentDropWorkspace"
                property var groupedNotesModel: notes
                property var recentNotesModel: notes
                property var folderNotesModel: null
                property bool folderCatalogAvailable: true
                property var currentEditor: null
                property string currentStorageId: ""
                property string currentNoteId: ""
                property string currentTitle: ""
                property string errorString: ""
                property string searchText: ""
                property bool searchInBody: false
                property bool loading: false
                property bool busy: false
                property int noteCount: 2
                property var storages: []
                property int trashCount: 0
                property int deleteCount: 0

                function saveCurrentNote() { return true }
                function closeCurrentNote() { return true }
                function reloadCurrentNote() { return true }
                function openNote(storageId, noteId) { return true }
                function createNote(storageId) { return true }
                function createNoteInFolder(folderId, storageId) { return true }
                function folderIdForNote(storageId, noteId) { return "" }
                function assignNoteFolder(storageId, noteId, folderId) { return true }
                function openStandalone(storageId, noteId) { return true }
                function deleteNote(storageId, noteId) { ++deleteCount; return true }
                function trashNote(storageId, noteId) { ++trashCount; return true }
                function restoreRecycledNote(storageId, noteId) { return true }
                function isRecycledNote(storageId, noteId) { return noteId === "recycled" }
                function askBeforePermanentDelete() { return harness.askPermanent }
                function copyNote(sourceStorageId, noteId, destinationStorageId) { return true }
                function moveNote(sourceStorageId, noteId, destinationStorageId) { return true }
                function moveNotes(notes, destinationStorageId, anchorNoteId, insertAfter) { return true }
                function moveStorage(sourceStorageId, destinationStorageId) { return true }
                function moveStorageToRow(sourceStorageId, destinationRow) { return true }
                function openStorageSettings(storageId) {}
            }

            NotesManagerPage {
                id: page
                objectName: "permanentDropPage"
                anchors.fill: parent
                workspace: workspace
                embeddedEditor: false
                showCreateButton: false
                showViewModeSelector: false
                viewMode: recentMode
            }

            function dropNotes(notes) { return page.handleNotesDroppedOutside(notes) }
        }
    )QML",
                      QUrl(QStringLiteral("qrc:/qml/PermanentDropHarness.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QObject *root = component.create();
    QVERIFY2(root, qPrintable(component.errorString()));
    quick.setContent(QUrl(QStringLiteral("qrc:/qml/PermanentDropHarness.qml")), &component, root);
    quick.show();

    auto *workspace = root->findChild<QObject *>(QStringLiteral("permanentDropWorkspace"));
    auto *page      = root->findChild<QQuickItem *>(QStringLiteral("permanentDropPage"));
    QVERIFY(workspace);
    QVERIFY(page);

    const QVariantList mixedNotes {
        QVariantMap { { QStringLiteral("storageId"), QStringLiteral("storage") },
                      { QStringLiteral("noteId"), QStringLiteral("ordinary") },
                      { QStringLiteral("title"), QStringLiteral("Ordinary") } },
        QVariantMap { { QStringLiteral("storageId"), QStringLiteral("storage") },
                      { QStringLiteral("noteId"), QStringLiteral("recycled") },
                      { QStringLiteral("title"), QStringLiteral("Recycled") } },
    };
    QVariant dropped;
    QVERIFY(QMetaObject::invokeMethod(root, "dropNotes", Q_RETURN_ARG(QVariant, dropped), Q_ARG(QVariant, mixedNotes)));
    QVERIFY(dropped.toBool());
    QCOMPARE(workspace->property("trashCount").toInt(), 1);
    QCOMPARE(workspace->property("deleteCount").toInt(), 1);

    root->setProperty("askPermanent", true);
    const QVariantList recycledOnly { mixedNotes.constLast() };
    QVERIFY(
        QMetaObject::invokeMethod(root, "dropNotes", Q_RETURN_ARG(QVariant, dropped), Q_ARG(QVariant, recycledOnly)));
    QVERIFY(dropped.toBool());
    QCOMPARE(workspace->property("deleteCount").toInt(), 1);
    QObject *dialog = root->findChild<QObject *>(QStringLiteral("permanentDeleteDialog"));
    QTRY_VERIFY(dialog && dialog->property("visible").toBool());
    QTRY_VERIFY(dialog->property("height").toReal() >= 140.0);

    QVariant committed;
    QVERIFY(QMetaObject::invokeMethod(page, "commitPermanentDeletion", Q_RETURN_ARG(QVariant, committed)));
    QVERIFY(committed.toBool());
    QCOMPARE(workspace->property("deleteCount").toInt(), 2);
    QVERIFY(QMetaObject::invokeMethod(dialog, "close"));
}

void NotesManagerQmlTest::flatNoteCollectionUsesSharedTreeDragAnimation()
{
    QQuickWidget quick;
    quick.setResizeMode(QQuickWidget::SizeRootObjectToView);
    quick.resize(360, 220);
    installThemedIconImageProvider(quick.engine());

    QStandardItemModel notesModel;
    notesModel.setItemRoleNames({
        { Qt::UserRole + 1, "storageId" },
        { Qt::UserRole + 2, "noteId" },
        { Qt::UserRole + 3, "itemType" },
        { Qt::UserRole + 4, "title" },
    });
    QStringList noteIds { QStringLiteral("first"), QStringLiteral("second"), QStringLiteral("third") };
    for (int index = 3; index < 30; ++index)
        noteIds.push_back(QStringLiteral("note-%1").arg(index, 2, 10, QLatin1Char('0')));
    for (const auto &id : noteIds) {
        auto *item = new QStandardItem;
        item->setData(QStringLiteral("storage"), Qt::UserRole + 1);
        item->setData(id, Qt::UserRole + 2);
        item->setData(1, Qt::UserRole + 3);
        item->setData(id, Qt::UserRole + 4);
        notesModel.appendRow(item);
    }
    quick.rootContext()->setContextProperty(QStringLiteral("flatTreeNotesModel"), &notesModel);

    QQmlComponent component(quick.engine());
    component.setData(R"QML(
        import QtQuick
        import QtQuick.Controls
        import "notelist" as NoteList

        Item {
            id: harness
            property int commitCount: 0
            property string draggedNoteId: ""
            property int incrementalFetchRequests: 0
            property string incrementalFetchNoteId: ""

            NoteList.NoteCollectionView {
                id: notes
                objectName: "flatTreeCollection"
                anchors.fill: parent
                model: flatTreeNotesModel
                nativeModelHierarchy: false
                flatNoteRows: true
                viewObjectName: "flatTreeView"
                previewObjectName: "flatTreePreview"
                previewObjectNamePrefix: "flatTreePreviewItem-"
                rowObjectNameProvider: function(item) {
                    return "flatTreeRow-" + item.noteId
                }
                incrementalFetchHandler: function(storageId, noteId) {
                    ++harness.incrementalFetchRequests
                    harness.incrementalFetchNoteId = noteId
                    return false
                }
                boundaryProvider: function(view, payload, items) {
                    return view.boundaries(items, function(item, after) {
                        return {
                            anchorNoteId: item ? item.noteId : "",
                            insertAfter: after
                        }
                    })
                }
                directTargetProvider: function() { return null }
                commitHandler: function(payload) {
                    ++harness.commitCount
                    harness.draggedNoteId = payload.notes[0].noteId
                    return true
                }
            }
        }
    )QML",
                      QUrl(QStringLiteral("qrc:/qml/FlatTreeDragHarness.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QObject *root = component.create();
    QVERIFY2(root, qPrintable(component.errorString()));
    quick.setContent(QUrl(QStringLiteral("qrc:/qml/FlatTreeDragHarness.qml")), &component, root);
    quick.show();

    auto       *rootItem   = qobject_cast<QQuickItem *>(root);
    auto       *collection = quickItemByName(rootItem, QStringLiteral("flatTreeCollection"));
    auto       *tree       = quickItemByName(rootItem, QStringLiteral("flatTreeView"));
    auto       *preview    = quickItemByName(rootItem, QStringLiteral("flatTreePreview"));
    QQuickItem *first      = nullptr;
    QQuickItem *second     = nullptr;
    QQuickItem *third      = nullptr;
    QVERIFY(collection);
    QVERIFY(tree);
    QVERIFY(preview);
    QTRY_COMPARE(tree->property("rows").toInt(), 30);
    QTRY_VERIFY((first = quickItemByName(rootItem, QStringLiteral("flatTreeRow-first"))));
    QTRY_VERIFY((second = quickItemByName(rootItem, QStringLiteral("flatTreeRow-second"))));
    QTRY_VERIFY((third = quickItemByName(rootItem, QStringLiteral("flatTreeRow-third"))));
    QVERIFY(first->property("compactFlatNoteRow").toBool());
    QCOMPARE(first->property("leadingInset").toReal(), 8.0);

    const QPointF from = first->mapToItem(rootItem, QPointF(first->width() / 2, first->height() / 2));
    QPointF       to   = third->mapToItem(rootItem, QPointF(third->width() / 2, third->height() - 2));
    QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, from.toPoint());
    for (int step = 1; step <= 8; ++step)
        QTest::mouseMove(&quick, (from + (to - from) * (qreal(step) / 8)).toPoint(), 15);

    QTRY_VERIFY(collection->property("dragging").toBool());
    QTRY_COMPARE(preview->property("previewCount").toInt(), 1);
    QTRY_VERIFY(second->property("reorderOffset").toReal() < -1);
    QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, to.toPoint());
    QTRY_VERIFY(!collection->property("dragging").toBool());
    QTRY_COMPARE(root->property("commitCount").toInt(), 1);
    QCOMPARE(root->property("draggedNoteId").toString(), QStringLiteral("first"));

    const int fetchRequestsBeforeScroll = root->property("incrementalFetchRequests").toInt();
    tree->setProperty("contentY", 600);
    QTRY_VERIFY(root->property("incrementalFetchRequests").toInt() > fetchRequestsBeforeScroll);
    QVERIFY(!root->property("incrementalFetchNoteId").toString().isEmpty());
    QQuickItem *beforeScrolledSource = nullptr;
    QQuickItem *scrolledSource       = nullptr;
    QQuickItem *scrolledTarget       = nullptr;
    QTRY_VERIFY((beforeScrolledSource = quickItemByName(rootItem, QStringLiteral("flatTreeRow-note-19"))));
    QTRY_VERIFY((scrolledSource = quickItemByName(rootItem, QStringLiteral("flatTreeRow-note-20"))));
    QTRY_VERIFY((scrolledTarget = quickItemByName(rootItem, QStringLiteral("flatTreeRow-note-22"))));
    const QPointF scrolledFrom
        = scrolledSource->mapToItem(rootItem, QPointF(scrolledSource->width() / 2, scrolledSource->height() / 2));
    const QPointF scrolledTo
        = scrolledTarget->mapToItem(rootItem, QPointF(scrolledTarget->width() / 2, scrolledTarget->height() - 2));
    QTest::mousePress(&quick, Qt::LeftButton, Qt::NoModifier, scrolledFrom.toPoint());
    for (int step = 1; step <= 8; ++step)
        QTest::mouseMove(&quick, (scrolledFrom + (scrolledTo - scrolledFrom) * (qreal(step) / 8)).toPoint(), 15);
    QTRY_VERIFY(collection->property("dragging").toBool());
    QTest::qWait(220);
    QVERIFY2(qAbs(beforeScrolledSource->property("reorderOffset").toReal()) < 1,
             "A row above the scrolled drag source must not animate");
    QTest::mouseRelease(&quick, Qt::LeftButton, Qt::NoModifier, scrolledTo.toPoint());
    QTRY_VERIFY(!collection->property("dragging").toBool());
    QTRY_COMPARE(root->property("commitCount").toInt(), 2);
    QCOMPARE(root->property("draggedNoteId").toString(), QStringLiteral("note-20"));
}

void NotesManagerQmlTest::genericReorderUsesOutsideDropHandler()
{
    QQuickWidget quick;
    quick.setResizeMode(QQuickWidget::SizeRootObjectToView);
    quick.resize(180, 120);

    QQmlComponent component(quick.engine());
    component.setData(R"QML(
        import QtQuick
        import "reorder" as Reorder

        Item {
            id: root
            property int normalDropCount: 0
            property int outsideDropCount: 0

            Rectangle {
                id: source
                width: 80
                height: 24
            }

            Reorder.GenericReorderController {
                id: controller
                anchors.fill: parent
                geometryItem: root
                boundaryProvider: function() { return [] }
                commitHandler: function() {
                    ++root.normalDropCount
                    return true
                }
                outsideDropProvider: function() { return true }
                outsideDropHandler: function(payload) {
                    if (payload.kind !== "notes")
                        return false
                    ++root.outsideDropCount
                    return true
                }
            }

            function dropOutside() {
                controller.beginDrag({
                    sources: [source],
                    pointerItem: source,
                    payload: { kind: "notes" }
                })
                return controller.finishDrag()
            }
        }
    )QML",
                      QUrl(QStringLiteral("qrc:/qml/OutsideDropHarness.qml")));
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    QObject *root = component.create();
    QVERIFY2(root, qPrintable(component.errorString()));
    quick.setContent(QUrl(QStringLiteral("qrc:/qml/OutsideDropHarness.qml")), &component, root);

    QVERIFY(QMetaObject::invokeMethod(root, "dropOutside"));
    QCOMPARE(root->property("outsideDropCount").toInt(), 1);
    QCOMPARE(root->property("normalDropCount").toInt(), 0);
}
