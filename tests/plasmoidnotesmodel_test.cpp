#include "plasmoid.h"

#include <QDBusConnection>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPersistentModelIndex>
#include <QSet>
#include <QSignalSpy>
#include <QtTest>

class FakeNotesBackend : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.github.ri0n.AnyKeep")
public:
    QStringList ids;
    QList<int> offsets;
    QString revision = QStringLiteral("initial");
    QStringList titleQueries;
    QStringList bodyQueries;
    QStringList searchIds;
    QStringList cancelled;
    QList<int> bodyOffsets;
    QSet<QString> completed;

    void reset()
    {
        ids.clear();
        offsets.clear();
        titleQueries.clear();
        bodyQueries.clear();
        searchIds.clear();
        cancelled.clear();
        bodyOffsets.clear();
        completed.clear();
        revision = QStringLiteral("initial");
        for (int i = 0; i < 120; ++i)
            ids.append(QString::number(i));
    }

    void complete(const QString &searchId)
    {
        completed.insert(searchId);
        emit noteBodySearchCompleted(searchId);
    }

private:
    QString page(int offset, int limit, const QStringList &matches, const QString &rev, bool searching = false) const
    {
        QJsonArray rows;
        const auto end = qMin(qsizetype(offset) + limit, matches.size());
        for (qsizetype i = offset; i < end; ++i)
            rows.append(QJsonObject {
                { "id", matches.at(i) }, { "storageId", "storage" }, { "title", matches.at(i) }
            });
        return QString::fromUtf8(QJsonDocument(QJsonObject {
            { "notes", rows }, { "revision", rev }, { "hasMore", end < matches.size() },
            { "searchingBody", searching }
        }).toJson(QJsonDocument::Compact));
    }

public slots:
    QString notesJson(int offset, int limit, const QString &query)
    {
        offsets.append(offset);
        titleQueries.append(query);
        return page(offset, limit, query.isEmpty() ? ids : QStringList { QStringLiteral("1") }, revision);
    }

    QString bodySearchNotesJson(int offset, int limit, const QString &query, const QString &searchId)
    {
        bodyOffsets.append(offset);
        bodyQueries.append(query);
        searchIds.append(searchId);
        const bool done = completed.contains(searchId);
        return page(offset, limit, done ? ids : QStringList { QStringLiteral("1") },
                    done ? QStringLiteral("body matches") : QStringLiteral("title matches"), !done);
    }

    void cancelNoteBodySearch(const QString &searchId) { cancelled.append(searchId); }

    QString storageConnectivityJson() const { return QStringLiteral("{}"); }

signals:
    void notesChanged();
    void noteBodySearchCompleted(const QString &searchId);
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
        auto bus = QDBusConnection::sessionBus();
        QVERIFY(bus.isConnected());
        QVERIFY(bus.registerService(QStringLiteral("com.github.ri0n.AnyKeep")));
        QVERIFY(bus.registerObject(QStringLiteral("/AnyKeep"), &backend,
                                   QDBusConnection::ExportAllSlots | QDBusConnection::ExportAllSignals));
    }

    void init() { backend.reset(); }

    void bodySearchPreservesRowsAndReusesSearchForPages()
    {
        NotesModel model;
        QTRY_COMPARE(model.rowCount(), 50);
        model.setQuery(QStringLiteral(" query "));
        QTRY_COMPARE(model.rowCount(), 1);
        QCOMPARE(backend.titleQueries.last(), QStringLiteral("query"));
        QVERIFY(backend.bodyQueries.isEmpty());
        QPersistentModelIndex retained(model.index(0));
        QSignalSpy reset(&model, &QAbstractItemModel::modelReset);

        model.setSearchInBody(true);
        QTRY_VERIFY(model.searchingBody() && !model.loading());
        const QString searchId = backend.searchIds.last();
        QVERIFY(!searchId.isEmpty());
        QCOMPARE(backend.bodyQueries.last(), QStringLiteral("query"));
        QCOMPARE(model.rowCount(), 1);
        backend.complete(searchId);
        QTRY_COMPARE(model.rowCount(), 50);
        QVERIFY(!model.searchingBody());
        QVERIFY(retained.isValid());
        QCOMPARE(retained.data(NotesModel::NoteIdRole).toString(), QStringLiteral("1"));

        model.loadMore();
        QTRY_COMPARE(model.rowCount(), 100);
        QCOMPARE(backend.bodyOffsets, (QList<int> { 0, 0, 50 }));
        QCOMPARE(backend.searchIds, (QStringList { searchId, searchId, searchId }));
        QCOMPARE(reset.count(), 0);

        model.setSearchInBody(false);
        QTRY_COMPARE(model.rowCount(), 1);
        QTRY_VERIFY(backend.cancelled.contains(searchId));
        QVERIFY(!model.searchingBody());
        QVERIFY(retained.isValid());
    }

    void bodySearchCancelsOldQueryAndIgnoresItsCompletion()
    {
        NotesModel model;
        QTRY_COMPARE(model.rowCount(), 50);
        model.setQuery(QStringLiteral("first"));
        model.setSearchInBody(true);
        QTRY_VERIFY(model.searchingBody());
        const QString first = backend.searchIds.last();

        model.setQuery(QStringLiteral("second"));
        QTRY_VERIFY(model.searchingBody() && !model.loading());
        const QString second = backend.searchIds.last();
        QVERIFY(first != second);
        QTRY_VERIFY(backend.cancelled.contains(first));
        QCOMPARE(backend.bodyQueries.last(), QStringLiteral("second"));

        // An old completion cannot refresh the newer query.
        backend.complete(first);
        backend.complete(second);
        QTRY_COMPARE(model.rowCount(), 50);
        QCOMPARE(backend.bodyQueries, (QStringList { QStringLiteral("first"), QStringLiteral("second"),
                                                     QStringLiteral("second") }));

        model.setBodySearchActive(false);
        QTRY_VERIFY(backend.cancelled.contains(second));
        emit backend.notesChanged();
        QTRY_COMPARE(model.rowCount(), 1);
        QCOMPARE(backend.bodyQueries.size(), 3);

        model.setBodySearchActive(true);
        model.refresh();
        QTRY_VERIFY(model.searchingBody());
        const QString third = backend.searchIds.last();
        QVERIFY(third != second);
        model.setQuery(QStringLiteral("   "));
        QTRY_VERIFY(!model.loading() && !model.searchingBody());
        QCOMPARE(model.query(), QString());
        QCOMPARE(backend.bodyQueries.size(), 4);
        QTRY_VERIFY(backend.cancelled.contains(third));
        QCOMPARE(backend.titleQueries.last(), QString());
    }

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
