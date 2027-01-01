#include "bundledplugininterface.h"
#include "rupunct.h"
#include "speechrecognitioncontroller.h"
#include "speechrecognitionprovider.h"

#include <QPluginLoader>
#include <QTest>
#include <QSignalSpy>

using namespace AnyKeep;

class FakeJob final : public SpeechRecognitionJob {
public:
    using SpeechRecognitionJob::SpeechRecognitionJob;
    bool cancelled = false;
    void cancel() override { cancelled = true; }
};

class FakeProvider final : public QObject, public PunctuationProviderInterface {
    Q_OBJECT
    Q_INTERFACES(AnyKeep::PunctuationProviderInterface)
public:
    FakeJob *job = nullptr;
    SpeechRecognitionJob *restorePunctuation(const QString &text) override
    {
        if (!RuPunct::applicable(text))
            return nullptr;
        job = new FakeJob(this);
        return job;
    }
};

class PunctuationTest final : public QObject {
    Q_OBJECT
private slots:
    void tokenize()
    {
        const QJsonObject vocab { { "[UNK]", 0 }, { "[CLS]", 1 }, { "[SEP]", 2 },
                                  { "рус", 3 }, { "##ский", 4 }, { "qml", 5 } };
        const RuPunct::Tokenizer tokenizer(QJsonObject { { "model", QJsonObject { { "vocab", vocab } } } });
        QVERIFY(tokenizer.valid());
        const auto words = tokenizer.encode(QStringLiteral(" Русский\n QML русX"));
        QCOMPARE(words.size(), 3);
        QCOMPARE(words[0].ids, QVector<qint64>({ 3, 4 }));
        QCOMPARE(words[1].start, 10);
        QCOMPARE(words[1].ids, QVector<qint64>({ 5 }));
        QCOMPARE(words[2].ids, QVector<qint64>({ 0 }));
    }

    void render()
    {
        QCOMPARE(RuPunct::render("привет", "UPPER_COMMA"), QStringLiteral("Привет,"));
        QCOMPARE(RuPunct::render("мир!", "LOWER_PERIOD"), QStringLiteral("мир!"));
        QCOMPARE(RuPunct::render("C++", "UPPER_QUESTION"), QStringLiteral("C++?"));
        QCOMPARE(RuPunct::render("QML", "LOWER_PERIOD"), QStringLiteral("QML."));
        QCOMPARE(RuPunct::render("QtQuick", "UPPER_NONE"), QStringLiteral("QtQuick"));
        QCOMPARE(RuPunct::render("https://example.org", "LOWER_PERIOD"), QStringLiteral("https://example.org"));
    }

    void dictation()
    {
        FakeProvider provider;
        SpeechRecognitionController controller;
        QSignalSpy output(&controller, &SpeechRecognitionController::recognizedText);
        const QString raw = QStringLiteral("привет Qt");
        controller.processDictation(raw);
        QCOMPARE(output.takeFirst().first().toString(), raw);
        controller.setPunctuationProvider(&provider);
        controller.processDictation(QStringLiteral("English"));
        QCOMPARE(output.takeFirst().first().toString(), QStringLiteral("English"));
        controller.processDictation(raw);
        QVERIFY(controller.busy());
        QVERIFY(output.isEmpty());
        emit provider.job->failed(QStringLiteral("download failed"));
        QCOMPARE(output.takeFirst().first().toString(), raw);
        QVERIFY(!controller.busy());
        controller.processDictation(raw);
        const auto restored = QStringLiteral("Привет, Qt!");
        emit provider.job->finished(restored);
        QCOMPARE(output.takeFirst().first().toString(), restored);
        controller.processDictation(raw);
        controller.cancel();
        QVERIFY(provider.job->cancelled);
        emit provider.job->finished(restored);
        QVERIFY(output.isEmpty());
        QVERIFY(!controller.busy());
    }

#ifdef PUNCTUATION_PATH
    void loadPlugin()
    {
        QPluginLoader loader(QString::fromUtf8(PUNCTUATION_PATH));
        auto *plugin = loader.instance();
        QVERIFY2(plugin, qPrintable(loader.errorString()));
        auto *provider = qobject_cast<PunctuationProviderInterface *>(plugin);
        QVERIFY(provider);
        auto *lifecycle = qobject_cast<BundledPluginInterface *>(plugin);
        QVERIFY(lifecycle && lifecycle->initialize());
        QVERIFY(!provider->restorePunctuation(QStringLiteral("English only")));
        auto *job = provider->restorePunctuation(QStringLiteral("привет"));
        QVERIFY(job);
        job->cancel();
        delete job;
        if (qEnvironmentVariableIsSet("ANYKEEP_TEST_RUPUNCT")) {
            job = provider->restorePunctuation(QStringLiteral("привет как дела сегодня я изучаю QML"));
            QVERIFY(job);
            QSignalSpy success(job, &SpeechRecognitionJob::finished);
            QSignalSpy failure(job, &SpeechRecognitionJob::failed);
            QTRY_VERIFY_WITH_TIMEOUT(!success.isEmpty() || !failure.isEmpty(), 180000);
            QVERIFY(failure.isEmpty());
            const auto text = success.first().first().toString();
            QVERIFY(text.contains(QStringLiteral("QML")));
            QVERIFY(text.contains(QRegularExpression(QStringLiteral("[.,?!]"))));
            delete job;
        }
        lifecycle->shutdown();
    }
#endif
};

QTEST_MAIN(PunctuationTest)
#include "punctuation_test.moc"
