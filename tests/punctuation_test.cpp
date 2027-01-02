#include "bundledplugininterface.h"
#include "rupunct.h"
#include "settingscontroller.h"
#include "settingsproviderinterface.h"
#include "speechrecognitioncontroller.h"
#include "speechrecognitionprovider.h"

#include <QPluginLoader>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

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
        QTemporaryDir config;
        QVERIFY(config.isValid());
        QStandardPaths::setTestModeEnabled(true);
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
        QCoreApplication::setOrganizationName(QStringLiteral("AnyKeepTests"));
        QPluginLoader loader(QString::fromUtf8(PUNCTUATION_PATH));
        auto *plugin = loader.instance();
        QVERIFY2(plugin, qPrintable(loader.errorString()));
        auto *provider = qobject_cast<PunctuationProviderInterface *>(plugin);
        QVERIFY(provider);
        auto *lifecycle = qobject_cast<BundledPluginInterface *>(plugin);
        QVERIFY(lifecycle && lifecycle->initialize());
        const auto formatted = QStringLiteral("Аниме - хороший стресс-тест. Музыка, фоновые звуки. Любопытно, что выдаст Small");
        QVERIFY(!provider->restorePunctuation(formatted));
        QVERIFY(!provider->restorePunctuation(QStringLiteral("Он спросил: «Как дела?»")));
        QVERIFY(!provider->restorePunctuation(QStringLiteral("Привет, мир")));
        QVERIFY(!provider->restorePunctuation(QStringLiteral("Готово.")));
        QVERIFY(!provider->restorePunctuation(QStringLiteral("English only")));
        auto *job = provider->restorePunctuation(QStringLiteral("стресс-тест Qt 6.8.2 на example.org занял 1,5 секунды"));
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
        auto *settings = qobject_cast<SettingsProviderInterface *>(plugin);
        QVERIFY(settings);
        std::unique_ptr<SettingsController> form(settings->createSettingsController(nullptr));
        QVERIFY(form);
        const auto options = form->data(form->index(0), SettingsController::OptionsRole).toList();
        QVERIFY(!options.isEmpty());
        QCOMPARE(form->value(QStringLiteral("model")), options.first());
        const auto modes = form->index(1).data(SettingsController::OptionsRole).toList();
        QCOMPARE(modes.size(), 2);
        const auto mode = QStringLiteral("mode");
        QCOMPARE(form->value(mode), modes.first());
        QVERIFY(form->setValue(1, modes.last()));
        QVERIFY(!provider->restorePunctuation(formatted));
        QVERIFY(form->apply());
        form.reset(settings->createSettingsController(nullptr));
        QCOMPARE(form->value(mode), modes.last());
        job = provider->restorePunctuation(formatted);
        QVERIFY(job);
        job->cancel();
        delete job;
        QVERIFY(!provider->restorePunctuation(QStringLiteral("English only.")));
        QVERIFY(form->setValue(1, modes.first()));
        QVERIFY(form->apply());
        QVERIFY(!provider->restorePunctuation(formatted));
        if (options.size() > 1) {
            QVERIFY(form->setValue(0, options.at(1)));
            form->reset();
            QCOMPARE(form->value(QStringLiteral("model")), options.first());
            QVERIFY(form->setValue(0, options.at(1)));
            QVERIFY(!provider->restorePunctuation(QStringLiteral("English only")));
            QVERIFY(form->apply());
            form.reset(settings->createSettingsController(nullptr));
            QCOMPARE(form->value(QStringLiteral("model")), options.at(1));
            QVERIFY(!provider->restorePunctuation(QStringLiteral("Hello! How are you")));
            QVERIFY(!provider->restorePunctuation(QStringLiteral("你好。再见")));
            job = provider->restorePunctuation(QStringLiteral("hello how are you today"));
            QVERIFY(job);
            job->cancel();
            delete job;
            if (qEnvironmentVariableIsSet("ANYKEEP_TEST_PCS")) {
                const auto input = QStringLiteral("hello how are you today I use Qt and QML with C++  ").repeated(16);
                job = provider->restorePunctuation(input);
                QVERIFY(job);
                QSignalSpy success(job, &SpeechRecognitionJob::finished);
                QSignalSpy failure(job, &SpeechRecognitionJob::failed);
                QVERIFY(form->setValue(0, options.first()));
                QVERIFY(form->apply());
                QTRY_VERIFY_WITH_TIMEOUT(!success.isEmpty() || !failure.isEmpty(), 300000);
                QVERIFY(failure.isEmpty());
                auto output = success.first().first().toString();
                QVERIFY(output.contains(QRegularExpression(QStringLiteral("[.,?!]"))));
                QCOMPARE(output.count(QStringLiteral("QML")), 16);
                QCOMPARE(output.count(QStringLiteral("C++")), 16);
                output.remove(QRegularExpression(QStringLiteral("[.,?!;]")));
                QCOMPARE(output.toLower(), input.toLower());
                delete job;
            }
        } else {
            QVERIFY2(!qEnvironmentVariableIsSet("ANYKEEP_TEST_PCS"), "PCS needs SentencePiece");
        }
        lifecycle->shutdown();
    }
#endif
};

QTEST_MAIN(PunctuationTest)
#include "punctuation_test.moc"
