#include "modelmanager.h"

#include <QCryptographicHash>
#include <QFile>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

using namespace AnyKeep;

class ModelManagerTest final : public QObject {
    Q_OBJECT
private slots:
    void sharedDownload()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        int requests = 0;
        bool corrupt = true;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            auto *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                if (!socket->canReadLine())
                    return;
                const auto request = socket->readLine();
                socket->readAll();
                ++requests;
                const QByteArray body = request.startsWith("GET /config ") ? "meta" : corrupt ? "oops" : "data";
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\n" + body);
                socket->disconnectFromHost();
            });
        });
        const auto digest = [](const QByteArray &bytes) {
            return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        };
        const QUrl url(QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort()));
        ModelManager manager(QStringLiteral("test/model"), {
            { QStringLiteral("one"), QStringLiteral("One"), directory.path(), url,
              { { QStringLiteral("config"), digest("meta"), 4 }, { QStringLiteral("weights"), digest("data"), 4 } } }
        });
        auto *model = manager.current();
        QStringList results;
        auto done = [&](const QString &error) { results.append(error); };
        {
            ModelSettings settings(&manager, {}, {}, nullptr);
            settings.fieldActionRequested(0);
            QVERIFY(model->downloading());
            model->ensure(&settings, done); // Discard only this waiter on close.
        }
        model->ensure(this, done);
        model->ensure(this, done);
        QTRY_COMPARE(results.size(), 2);
        QCOMPARE(requests, 2);
        QVERIFY(!results.first().isEmpty());
        QCOMPARE(results.first(), results.last());
        QVERIFY(!model->installed());
        QVERIFY(!QFile::exists(directory.filePath(QStringLiteral("weights"))));

        corrupt = false;
        model->ensure(this, done);
        QTRY_COMPARE(results.size(), 3);
        QVERIFY(results.last().isEmpty());
        QCOMPARE(requests, 3); // Reuse the already verified first file.
        QVERIFY(model->installed());
        model->ensure(this, done);
        QCOMPARE(results.size(), 4);
        QCOMPARE(requests, 3);

        auto *worker = QThread::create([] {});
        model->startWorker(worker);
        QVERIFY(model->inUse());
        model->remove();
        QVERIFY(model->installed());
        QTRY_VERIFY(!model->inUse());
        model->remove();
        QVERIFY(!model->installed());
        QVERIFY(!QFile::exists(directory.filePath(QStringLiteral("config"))));
        QVERIFY(!QFile::exists(directory.filePath(QStringLiteral("weights"))));

        model->ensure(this, done);
        model->ensure(this, done);
        model->cancelDownload();
        QCOMPARE(results.size(), 6);
        QVERIFY(!results.last().isEmpty());
        QCoreApplication::processEvents();
        QCOMPARE(requests, 3);
    }
};

QTEST_GUILESS_MAIN(ModelManagerTest)
#include "modelmanager_test.moc"
