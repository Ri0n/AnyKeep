#include "models.h"
#include "speechpcm.h"
#include <QtTest>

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
