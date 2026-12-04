#include "plasmoid.h"

#include <QDBusConnection>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPersistentModelIndex>
#include <QSignalSpy>
#include <QtTest>

class FakeNotesBackend : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.github.ri0n.AnyKeep")
public:
    QStringList ids;
    QList<int> offsets;
    QString revision = QStringLiteral("initial");

    void reset()
    {
        ids.clear();
        offsets.clear();
        revision = QStringLiteral("initial");
        for (int i = 0; i < 120; ++i)
            ids.append(QString::number(i));
    }

public slots:
    QString notesJson(int offset, int limit, const QString &)
    {
        offsets.append(offset);
        QJsonArray rows;
        const auto end = qMin(qsizetype(offset) + limit, ids.size());
        for (qsizetype i = offset; i < end; ++i)
            rows.append(QJsonObject {
                { "id", ids.at(i) }, { "storageId", "storage" }, { "title", ids.at(i) }
            });
        return QString::fromUtf8(QJsonDocument(QJsonObject {
            { "notes", rows }, { "revision", revision }, { "hasMore", end < ids.size() }
        }).toJson(QJsonDocument::Compact));
    }

    QString storageConnectivityJson() const { return QStringLiteral("{}"); }

signals:
    void notesChanged();
};

class PlasmoidNotesModelTest : public QObject {
    Q_OBJECT
private:
    FakeNotesBackend backend;

    QStringList ids(const NotesModel &model)
    {
        QStringList result;
        for (int i = 0; i < model.rowCount(); ++i)
            result.append(model.index(i).data(NotesModel::NoteIdRole).toString());
        return result;
    }

private slots:
    void initTestCase()
    {
        const auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        QVERIFY(bus.registerService(QStringLiteral("com.github.ri0n.AnyKeep")));
        QVERIFY(bus.registerObject(QStringLiteral("/AnyKeep"), &backend,
                                   QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals));
    }

    void init() { backend.reset(); }

    void reentrantPagination()
    {
        NotesModel model;
        const auto request = [&] { model.loadMore(); };
        connect(&model, &NotesModel::loadingChanged, this, request);
        connect(&model, &NotesModel::loadingMoreChanged, this, request);
        connect(&model, &NotesModel::hasMoreChanged, this, request);
        connect(&model, &QAbstractItemModel::rowsInserted, this, request);
        QTRY_COMPARE(model.rowCount(), 120);
        QTRY_VERIFY(!model.loading() && !model.loadingMore() && !model.hasMore());
        QCOMPARE(ids(model), backend.ids);
        QCOMPARE(backend.offsets, (QList<int> { 0, 50, 100 }));
    }

    void changedSnapshot()
    {
        NotesModel model;
        QTRY_COMPARE(model.rowCount(), 50);
        QPersistentModelIndex retained(model.index(1));
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
        // Insert before the current page; offset 50 now overlaps the first page.
        backend.ids.prepend(QStringLiteral("new"));
        backend.revision = QStringLiteral("changed");
        model.loadMore();
        QTRY_VERIFY(!model.loading() && !model.loadingMore());
        QCOMPARE(ids(model), backend.ids.mid(0, 50));
        QVERIFY(retained.isValid());
        QCOMPARE(retained.data(NotesModel::NoteIdRole).toString(), QStringLiteral("1"));
        QCOMPARE(reset.count(), 0);
        model.loadMore();
        QTRY_COMPARE(model.rowCount(), 100);
        model.loadMore();
        QTRY_COMPARE(model.rowCount(), 121);
        QCOMPARE(ids(model), backend.ids);
        QCOMPARE(backend.offsets, (QList<int> { 0, 50, 0, 50, 100 }));
    }

    void changedSnapshotWithoutOverlap()
    {
        NotesModel model;
        QTRY_COMPARE(model.rowCount(), 50);
        // Deleting an earlier row shifts the next page, silently skipping a
        // note unless the client validates the snapshot revision.
        backend.ids.removeFirst();
        backend.revision = QStringLiteral("removed");
        model.loadMore();
        QTRY_VERIFY(!model.loading() && !model.loadingMore());
        QCOMPARE(ids(model), backend.ids.mid(0, 50));
        model.loadMore();
        QTRY_COMPARE(model.rowCount(), 100);
        model.loadMore();
        QTRY_COMPARE(model.rowCount(), 119);
        QCOMPARE(ids(model), backend.ids);
    }
};

QTEST_MAIN(PlasmoidNotesModelTest)
#include "plasmoidnotesmodel_test.moc"
