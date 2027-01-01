#include "models.h"
#include "speechpcm.h"
#include <QtTest>

#ifdef LOCAL_WHISPER_PATH
#include "anykeepplugininterface.h"
#include "settingscontroller.h"
#include "settingsproviderinterface.h"
#include "speechrecognitionprovider.h"
#include <QFile>
#include <QFileInfo>
#include <QPluginLoader>
#include <QPointer>
#include <QScopedPointer>
#include <QScopeGuard>
using namespace AnyKeep;
#endif

using namespace AnyKeep::LocalSpeech;

class LocalWhisperTest : public QObject {
    Q_OBJECT

    static QAudioBuffer stereo(int rate, int frames)
    {
        QAudioFormat format;
        format.setSampleRate(rate);
        format.setSampleFormat(QAudioFormat::Int16);
        format.setChannelCount(2);
        QAudioBuffer buffer(frames, format);
        auto *data = buffer.data<qint16>();
        for (int i = 0; i < frames; ++i) {
            *data++ = 16384;
            *data++ = 0;
        }
        return buffer;
    }

private slots:
#ifdef LOCAL_WHISPER_PATH
    void plugin()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("AnyKeepTests"));
        QPluginLoader loader(QString::fromUtf8(LOCAL_WHISPER_PATH));
        auto *instance = loader.instance();
        QVERIFY2(instance, qPrintable(loader.errorString()));
        QVERIFY(qobject_cast<OnDeviceSpeechInterface *>(instance));
        auto *regular = qobject_cast<RegularPluginInterface *>(instance);
        auto *provider = qobject_cast<SpeechRecognitionProviderInterface *>(instance);
        QVERIFY(regular && provider);
        QVERIFY(!provider->isSpeechRecognitionReady());
        QVERIFY(regular->initialize());
        const auto shutdown = qScopeGuard([regular] { regular->shutdown(); });
        QVERIFY(provider->isSpeechRecognitionReady());

        auto *settings = qobject_cast<SettingsProviderInterface *>(instance);
        QVERIFY(settings);
        QScopedPointer<SettingsController> form(settings->createSettingsController(nullptr));
        QVERIFY(form);
        const auto action = [&] {
            return form->index(0).data(SettingsController::FieldActionRole).toMap();
        };
        const auto initial = form->value(QStringLiteral("model")).toString();
        const auto &target = models().at(initial == models().first().label ? 1 : 0);
        QVERIFY(form->setValue(0, target.label));
        const auto idle = action();
        QVERIFY(!idle.value(QStringLiteral("text")).toString().isEmpty());
        QVERIFY(idle.value(QStringLiteral("enabled")).toBool());
        if (!QFileInfo(target.path()).isFile()) {
            // Cancel before the queued start so no network request is made.
            form->fieldActionRequested(0);
            const auto fraction = [&] { return form->index(0).data(SettingsController::FieldProgressRole); };
            QCOMPARE(fraction().toDouble(), -1.0);
            const auto cancel = action();
            QVERIFY(cancel != idle);
            QPointer<SpeechRecognitionJob> transfer = instance->findChild<SpeechRecognitionJob *>();
            QVERIFY(transfer);
            form.reset();
            QVERIFY(transfer);
            const auto progress = target.label + QStringLiteral(" 42%");
            transfer->statusChanged(progress);
            form.reset(settings->createSettingsController(nullptr));
            QVERIFY(form);
            QCOMPARE(form->value(QStringLiteral("model")).toString(), initial);
            QVERIFY(!form->dirty());
            QCOMPARE(action(), cancel);
            QCOMPARE(fraction().toDouble(), -1.0);
            QCOMPARE(form->index(0).data(SettingsController::DescriptionRole).toString(), progress);
            QCOMPARE(instance->findChildren<SpeechRecognitionJob *>().size(), 1);
            transfer->statusChanged(QStringLiteral("57%"));
            QCOMPARE(form->index(0).data(SettingsController::DescriptionRole).toString(), QStringLiteral("57%"));
            QVERIFY(form->setValue(0, target.label));
            form->fieldActionRequested(0);
            QCoreApplication::processEvents();
            QCOMPARE(action(), idle);
            QVERIFY(!fraction().isValid());
            QVERIFY(!QFileInfo(target.path()).exists());

            // Simulate another job completing while the form still shows Download.
            const auto installed = [&] {
                return form->index(2).data(SettingsController::FieldValueRole).toString();
            };
            const auto before = installed();
            QVERIFY(QDir().mkpath(QFileInfo(target.path()).absolutePath()));
            QFile fixture(target.path());
            QVERIFY(fixture.open(QIODevice::WriteOnly | QIODevice::NewOnly));
            const auto cleanup = qScopeGuard([&] { fixture.remove(); });
            fixture.close();
            form->fieldActionRequested(0);
            QVERIFY(fixture.exists());
            QVERIFY(installed().contains(target.label));
            QCOMPARE(action().value(QStringLiteral("text")).toString(), QStringLiteral("Delete"));
            form->fieldActionRequested(0);
            QVERIFY(!fixture.exists());
            QCOMPARE(installed(), before);
            QCOMPARE(action(), idle);
        }
        QVERIFY(form->dirty());
        form->reset();
        QCOMPARE(form->value(QStringLiteral("model")).toString(), initial);
        QVERIFY(!form->dirty());

        const auto promptKey = QStringLiteral("prompt");
        const auto context = QStringLiteral("Пишем на C++ и QML.\nAnyKeep, GitHub Actions, XMPP.");
        QCOMPARE(form->index(3).data(SettingsController::FieldTypeRole).toInt(), int(SettingsController::Multiline));
        QVERIFY(form->setValue(3, context));
        QVERIFY(form->apply());
        form.reset(settings->createSettingsController(nullptr));
        QVERIFY(form);
        QCOMPARE(form->value(promptKey).toString(), context);
        QVERIFY(form->setValue(3, QString()));
        form->reset();
        QCOMPARE(form->value(promptKey).toString(), context);
        QVERIFY(form->setValue(3, QString()));
        QVERIFY(form->apply());
        form.reset(settings->createSettingsController(nullptr));
        QVERIFY(form);
        QVERIFY(form->value(promptKey).toString().isEmpty());

        SpeechRecognitionAudio audio;
        audio.sampleRate = 16000;
        audio.channels = 1;
        audio.bitsPerSample = 16;
        audio.format = QStringLiteral("audio/l16");
        audio.data = QByteArray(32000, 0);
        auto *job = provider->recognizeSpeech(audio, {});
        QVERIFY(job);
        QSignalSpy status(job, &SpeechRecognitionJob::statusChanged);
        QSignalSpy failed(job, &SpeechRecognitionJob::failed);
        QSignalSpy finished(job, &SpeechRecognitionJob::finished);
        job->cancel();
        QCoreApplication::processEvents();
        QVERIFY(status.isEmpty() && failed.isEmpty() && finished.isEmpty());
        delete job;

        audio.durationMs = SpeechPcm::MaxSeconds * 1000 + 1;
        job = provider->recognizeSpeech(audio, {});
        QVERIFY(job);
        QSignalSpy rejected(job, &SpeechRecognitionJob::failed);
        QTRY_COMPARE(rejected.size(), 1);
        delete job;

        // Optional end-to-end check with whisper.cpp samples/jfk.wav.
        // Ordinary test runs never fetch model weights.
        const auto path = qEnvironmentVariable("ANYKEEP_WHISPER_JFK_WAV");
        if (path.isEmpty())
            return;
        QFile sample(path);
        QVERIFY(sample.open(QIODevice::ReadOnly));
        audio.format = QStringLiteral("encoded");
        audio.durationMs = 0;
        audio.data = sample.readAll();
        for (int attempt = 0; attempt < 2; ++attempt) {
            job = provider->recognizeSpeech(audio, {});
            QVERIFY(job);
            QSignalSpy result(job, &SpeechRecognitionJob::finished);
            QSignalSpy error(job, &SpeechRecognitionJob::failed);
            QSignalSpy progress(job, &SpeechRecognitionJob::statusChanged);
            QTRY_VERIFY_WITH_TIMEOUT(!result.isEmpty() || !error.isEmpty(), 150000);
            if (!error.isEmpty())
                QFAIL(qPrintable(error.first().first().toString()));
            QVERIFY(result.first().first().toString().contains(QStringLiteral("country"), Qt::CaseInsensitive));
            if (attempt)
                QCOMPARE(progress.size(), 1);
            delete job;
        }
    }
#endif

    void downmix()
    {
        SpeechPcm pcm;
        QVERIFY(pcm.append(stereo(48000, 480)));
        const auto samples = pcm.take();
        QCOMPARE(samples.size(), 160);
        for (float sample : samples)
            QVERIFY(qAbs(sample - 0.25f) < 0.001f);
    }

    void fractionalFrames()
    {
        SpeechPcm chunked, whole;
        QVERIFY(chunked.append(stereo(44100, 137)));
        QVERIFY(chunked.append(stereo(44100, 304)));
        QVERIFY(whole.append(stereo(44100, 441)));
        const auto samples = chunked.take();
        QCOMPARE(samples.size(), 160);
        QCOMPARE(samples, whole.take());
    }

    void invalidInput()
    {
        SpeechPcm pcm;
        QVERIFY(!pcm.append(QAudioBuffer()));
        QVERIFY(pcm.append(stereo(8000, 100)));
        QVERIFY(!pcm.append(stereo(48000, 100)));
        QCOMPARE(pcm.take().size(), 200);
    }

    void catalog()
    {
        QCOMPARE(byId(QStringLiteral("../invalid")).id, QStringLiteral("tiny"));
        for (const auto &model : models()) {
            QCOMPARE(model.url().scheme(), QStringLiteral("https"));
            QCOMPARE(model.url().fileName(), model.fileName());
            QCOMPARE(byId(model.id).sha256, model.sha256);
            QCOMPARE(QByteArray::fromHex(model.sha256).size(), 32);
            QCOMPARE(QByteArray::fromHex(model.sha256).toHex(), model.sha256);
        }
    }
};

QTEST_GUILESS_MAIN(LocalWhisperTest)
#include "localwhisper_test.moc"
