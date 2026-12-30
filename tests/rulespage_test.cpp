#include "quicktestsupport.h"
#include "filefoldercatalogstore.h"
#include "filenoterulestore.h"
#include "foldercatalogmanager.h"
#include "noterulemanager.h"
#include "rulescontroller.h"
#include "secureenvelope.h"

#include <QColor>
#include <QQmlContext>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickView>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace AnyKeep;

class RulesPageTest : public QObject {
    Q_OBJECT

private slots:
    void loadsWithAnEmptyRuleStore();
    void loadsWithAnEditableRule();
    void savesPendingEditsThroughPublicMethod();
    void conditionValueEditorKeepsFocusWhileTyping();
    void reordersRulesWithSharedAnimation_data();
    void reordersRulesWithSharedAnimation();
};

namespace {

struct RuleEnvironment {
    QTemporaryDir        directory;
    QByteArray           key { SecureEnvelope::generateMasterKey() };
    FolderCatalogManager folders { std::make_unique<FileFolderCatalogStore>(
        directory.filePath(QStringLiteral("folders.bin")), key) };
    NoteRuleManager rules { std::make_unique<FileNoteRuleStore>(directory.filePath(QStringLiteral("rules.bin")), key) };

    RuleEnvironment()
    {
        Q_ASSERT(directory.isValid());
        const bool foldersInitialized = folders.initialize();
        const bool rulesInitialized   = rules.initialize();
        Q_ASSERT(foldersInitialized);
        Q_ASSERT(rulesInitialized);
        Q_UNUSED(foldersInitialized);
        Q_UNUSED(rulesInitialized);
    }
};

QQuickItem *quickItemByName(QQuickItem *root, const QString &objectName)
{
    if (!root)
        return nullptr;
    if (root->objectName() == objectName)
        return root;
    for (auto *child : root->childItems())
        if (auto *match = quickItemByName(child, objectName))
            return match;
    return nullptr;
}

void verifyPageLoads(RulesController *controller)
{
    QQuickView view;
    view.resize(760, 520);
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.rootContext()->setContextProperty(QStringLiteral("rulesController"), controller);
    view.setSource(QUrl(QStringLiteral("qrc:/qml/RulesPage.qml")));
    QCOMPARE(view.status(), QQuickView::Ready);
    QVERIFY(view.rootObject());
    QCOMPARE(view.rootObject()->objectName(), QStringLiteral("rulesPage"));
}

} // namespace

void RulesPageTest::loadsWithAnEmptyRuleStore()
{
    QVERIFY2(FileFolderCatalogStore::cryptoAvailable(), "AES-256-GCM unavailable");
    QVERIFY2(FileNoteRuleStore::cryptoAvailable(), "AES-256-GCM unavailable");
    RuleEnvironment environment;
    RulesController controller(&environment.rules, &environment.folders);
    verifyPageLoads(&controller);
}

void RulesPageTest::loadsWithAnEditableRule()
{
    RuleEnvironment environment;
    RulesController controller(&environment.rules, &environment.folders);
    QVERIFY(!controller.createRule().isEmpty());
    verifyPageLoads(&controller);
}

void RulesPageTest::savesPendingEditsThroughPublicMethod()
{
    RuleEnvironment environment;
    FolderRecord    folder;
    folder.name            = QStringLiteral("Confidential");
    const auto addedFolder = environment.folders.addFolder(folder);
    QVERIFY2(addedFolder, qPrintable(addedFolder.error.message));

    RulesController controller(&environment.rules, &environment.folders);
    const auto      ruleId = controller.createRule();
    QVERIFY(!ruleId.isEmpty());

    QQuickView view;
    view.resize(760, 520);
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.rootContext()->setContextProperty(QStringLiteral("rulesController"), &controller);
    view.setSource(QUrl(QStringLiteral("qrc:/qml/RulesPage.qml")));
    QCOMPARE(view.status(), QQuickView::Ready);
    auto *root = view.rootObject();
    QVERIFY(root);

    root->setProperty("selectedRuleId", ruleId);
    root->setProperty("editedName", QStringLiteral("Secret notes"));
    root->setProperty("editedConditions",
                      QVariantList {
                          QVariantMap {
                              { QStringLiteral("kind"), int(NoteRuleConditionKind::TitleMatches) },
                              { QStringLiteral("value"), QStringLiteral("*secret*") },
                              { QStringLiteral("negated"), false },
                          },
                      });
    root->setProperty("editedActions",
                      QVariantList {
                          QVariantMap {
                              { QStringLiteral("kind"), int(NoteRuleActionKind::AssignFolder) },
                              { QStringLiteral("folderId"), addedFolder.value.toString(QUuid::WithoutBraces) },
                              { QStringLiteral("storageId"), QString() },
                          },
                      });
    root->setProperty("dirty", true);

    QVariant saved;
    QVERIFY(QMetaObject::invokeMethod(root, "saveCurrent", Q_RETURN_ARG(QVariant, saved)));
    QVERIFY(saved.toBool());
    QVERIFY(!root->property("dirty").toBool());

    const auto *rule = environment.rules.rule(QUuid(ruleId));
    QVERIFY(rule);
    QVERIFY(rule->enabled);
    QCOMPARE(rule->name, QStringLiteral("Secret notes"));
    QCOMPARE(rule->conditions.constFirst().value, QStringLiteral("*secret*"));
    QCOMPARE(rule->actions.constFirst().folderId, addedFolder.value);
}

void RulesPageTest::conditionValueEditorKeepsFocusWhileTyping()
{
    RuleEnvironment environment;
    RulesController controller(&environment.rules, &environment.folders);
    const auto      ruleId = controller.createRule();
    QVERIFY(!ruleId.isEmpty());

    QQuickView view;
    view.resize(760, 520);
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.rootContext()->setContextProperty(QStringLiteral("rulesController"), &controller);
    view.setSource(QUrl(QStringLiteral("qrc:/qml/RulesPage.qml")));
    QCOMPARE(view.status(), QQuickView::Ready);
    view.show();

    auto *root = qobject_cast<QQuickItem *>(view.rootObject());
    QVERIFY(root);
    QTRY_COMPARE(root->property("selectedRuleId").toString(), ruleId);
    root->setProperty("editedConditions",
                      QVariantList {
                          QVariantMap {
                              { QStringLiteral("kind"), int(NoteRuleConditionKind::HasTag) },
                              { QStringLiteral("value"), QStringLiteral("old") },
                              { QStringLiteral("negated"), false },
                          },
                      });

    QQuickItem *valueField = nullptr;
    QTRY_VERIFY(valueField = quickItemByName(root, QStringLiteral("ruleConditionValue-0")));
    valueField->forceActiveFocus(Qt::MouseFocusReason);
    QTRY_VERIFY(valueField->hasActiveFocus());
    QTest::keyClick(&view, Qt::Key_A, Qt::ControlModifier);
    for (const QChar character : QStringLiteral("tag")) {
        AnyKeep::TestSupport::typeKeys(&view, QString(character));
        QCoreApplication::processEvents();
        QVERIFY(valueField->hasActiveFocus());
    }
    QCOMPARE(valueField->property("text").toString(), QStringLiteral("tag"));

    auto *tabs = quickItemByName(root, QStringLiteral("ruleEditorTabs"));
    auto *conditions = quickItemByName(root, QStringLiteral("ruleConditionsPage"));
    auto *actions = quickItemByName(root, QStringLiteral("ruleActionsPage"));
    auto *saveButton = quickItemByName(root, QStringLiteral("saveRuleButton"));
    QVERIFY(tabs);
    QVERIFY(conditions);
    QVERIFY(actions);
    QVERIFY(saveButton);
    QVERIFY(conditions->isVisible());
    QVERIFY(!actions->isVisible());
    QVERIFY(tabs->setProperty("currentIndex", 1));
    QTRY_VERIFY(actions->isVisible());
    QVERIFY(!conditions->isVisible());
    QVERIFY(saveButton->isVisible());
    QVERIFY(saveButton->isEnabled());
    const auto saveBottom = saveButton->mapToItem(root, QPointF(0, saveButton->height())).y();
    QVERIFY(saveBottom <= root->height());
    QVERIFY(tabs->setProperty("currentIndex", 0));
    QTRY_VERIFY(valueField->isVisible());
    QCOMPARE(valueField->property("text").toString(), QStringLiteral("tag"));
    QVERIFY(root->property("dirty").toBool());

    QVariant saved;
    QVERIFY(QMetaObject::invokeMethod(root, "saveCurrent", Q_RETURN_ARG(QVariant, saved)));
    QVERIFY(saved.toBool());
    const auto *rule = environment.rules.rule(QUuid(ruleId));
    QVERIFY(rule);
    QCOMPARE(rule->conditions.constFirst().kind, NoteRuleConditionKind::HasTag);
    QCOMPARE(rule->conditions.constFirst().value, QStringLiteral("tag"));
}

void RulesPageTest::reordersRulesWithSharedAnimation_data()
{
    QTest::addColumn<bool>("multiple");
    QTest::newRow("single-rule") << false;
    QTest::newRow("multiple-rules") << true;
}

void RulesPageTest::reordersRulesWithSharedAnimation()
{
    QFETCH(bool, multiple);
    RuleEnvironment environment;
    RulesController controller(&environment.rules, &environment.folders);
    const auto      firstId  = controller.createRule();
    const auto      secondId = multiple ? controller.createRule() : QString();
    const auto      thirdId  = multiple ? controller.createRule() : QString();
    QVERIFY(!firstId.isEmpty());
    if (multiple) {
        QVERIFY(!secondId.isEmpty());
        QVERIFY(!thirdId.isEmpty());
    }

    QQuickView view;
    view.resize(760, 520);
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.rootContext()->setContextProperty(QStringLiteral("rulesController"), &controller);
    view.setSource(QUrl(QStringLiteral("qrc:/qml/RulesPage.qml")));
    QCOMPARE(view.status(), QQuickView::Ready);
    view.show();

    auto *root = qobject_cast<QQuickItem *>(view.rootObject());
    QVERIFY(root);
    QQuickItem *first  = nullptr;
    QQuickItem *second = nullptr;
    QQuickItem *third  = nullptr;
    QTRY_VERIFY(first = quickItemByName(root, QStringLiteral("ruleRow-%1").arg(firstId)));
    if (multiple) {
        QTRY_VERIFY(second = quickItemByName(root, QStringLiteral("ruleRow-%1").arg(secondId)));
        QTRY_VERIFY(third = quickItemByName(root, QStringLiteral("ruleRow-%1").arg(thirdId)));
    }

    auto *grip = quickItemByName(root, QStringLiteral("ruleDragHandleIcon-%1").arg(firstId));
    QVERIFY(grip);
    QTRY_COMPARE(root->property("selectedRuleId").toString(), firstId);
    QTRY_VERIFY(first->property("highlighted").toBool());
    const QColor selectedColor = QQmlProperty(first, QStringLiteral("palette.highlightedText")).read().value<QColor>();
    QVERIFY(selectedColor.isValid());
    QTRY_COMPARE(grip->property("color").value<QColor>(), selectedColor);
    QVERIFY(root->setProperty("selectedRuleId", QString()));
    QTRY_VERIFY(!first->property("highlighted").toBool());
    const QColor normalColor = QQmlProperty(first, QStringLiteral("palette.text")).read().value<QColor>();
    QVERIFY(normalColor.isValid());
    QTRY_COMPARE(grip->property("color").value<QColor>(), normalColor);

    const QPointF from = first->mapToItem(root, QPointF(12, first->height() / 2));
    const QPointF to   = multiple ? third->mapToItem(root, QPointF(12, third->height() / 2))
                                  : from + QPointF(0, first->height());
    QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, from.toPoint());
    for (int step = 1; step <= 8; ++step)
        QTest::mouseMove(&view, (from + (to - from) * (qreal(step) / 8)).toPoint(), 15);

    QTRY_VERIFY(root->property("dragging").toBool());
    QTRY_COMPARE(root->property("previewCount").toInt(), 1);
    QQuickItem *preview = nullptr;
    QTRY_VERIFY(preview = quickItemByName(root, QStringLiteral("ruleDragPreviewItem-0")));
    QVERIFY(preview->isVisible());
    QVERIFY(preview->width() > 0 && preview->height() > 0);
    auto *previewBranch = TestSupport::quickChildBranch(root, preview);
    auto *listBranch = TestSupport::quickChildBranch(root, first);
    QVERIFY(previewBranch && listBranch && previewBranch != listBranch);
    QVERIFY(previewBranch->z() > listBranch->z());
    if (multiple)
        QTRY_VERIFY(second->property("reorderOffset").toReal() < -1);

    QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, to.toPoint());
    QTRY_VERIFY(!root->property("dragging").toBool());
    QTRY_COMPARE(root->property("previewCount").toInt(), 0);
    if (multiple)
        QVERIFY(environment.rules.rules().constFirst().id != QUuid(firstId));
    else {
        QCOMPARE(environment.rules.rules().size(), 1);
        QCOMPARE(environment.rules.rules().constFirst().id, QUuid(firstId));
        QCOMPARE(first->opacity(), 1.0);
    }
}

QTEST_MAIN(RulesPageTest)
#include "rulespage_test.moc"
