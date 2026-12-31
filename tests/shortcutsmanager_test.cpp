#include <QAction>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "globalshortcutsinterface.h"
#include "shortcutsmanager.h"

using namespace AnyKeep;

namespace {
class Backend final : public GlobalShortcutsInterface {
public:
    QHash<QString, QKeySequence> bindings;

    bool registerGlobalShortcut(const QString &id, const QKeySequence &key, QAction *) override
    {
        bindings.insert(id, key);
        return true;
    }

    bool updateGlobalShortcut(const QString &id, const QKeySequence &key) override
    {
        if (!bindings.contains(id))
            return false;
        bindings[id] = key;
        return true;
    }

    void setGlobalShortcutEnabled(const QString &, bool) override {}
};
} // namespace

class ShortcutsManagerTest : public QObject {
    Q_OBJECT
private slots:
    void assignAndRestore()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QCoreApplication::setOrganizationName(QStringLiteral("AnyKeepTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());

        Backend backend;
        ShortcutsManager manager(&backend);
        QAction create, show;
        QSignalSpy created(&create, &QAction::triggered);
        QSignalSpy shown(&show, &QAction::triggered);
        const auto note = QStringLiteral("new-note");
        const auto list = QStringLiteral("note-manager");
        QVERIFY(!manager.friendlyName(note).isEmpty());
        QVERIFY(!manager.friendlyName(list).isEmpty());
        QCOMPARE(manager.key(ShortcutsManager::SKNoteFromSelection), QKeySequence("Ctrl+Alt+M"));
        manager.registerGlobal(ShortcutsManager::SKNewNote, &create);
        manager.registerGlobal(ShortcutsManager::SKNoteManager, &show);
        QVERIFY(backend.bindings.isEmpty());
        QVERIFY(manager.globalShortcutIds().contains(note));
        QVERIFY(manager.globalShortcutIds().contains(list));

        QVERIFY(manager.setKey(note, QKeySequence("Ctrl+Alt+N")));
        QVERIFY(manager.setKey(list, QKeySequence("Ctrl+Alt+L")));
        QCOMPARE(backend.bindings.value(note), QKeySequence("Ctrl+Alt+N"));
        QCOMPARE(backend.bindings.value(list), QKeySequence("Ctrl+Alt+L"));
        manager.triggerGlobal(note);
        QCOMPARE(created.count(), 1);
        QCOMPARE(shown.count(), 0);
        manager.triggerGlobal(list);
        QCOMPARE(shown.count(), 1);
        QCOMPARE(created.count(), 1);

        QVERIFY(manager.setKey(note, {}));
        Backend restored;
        ShortcutsManager next(&restored);
        next.registerGlobal(ShortcutsManager::SKNewNote, &create);
        next.registerGlobal(ShortcutsManager::SKNoteManager, &show);
        QVERIFY(!restored.bindings.contains(note));
        QCOMPARE(restored.bindings.value(list), QKeySequence("Ctrl+Alt+L"));
    }
};

QTEST_MAIN(ShortcutsManagerTest)
#include "shortcutsmanager_test.moc"
