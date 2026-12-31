#include "draftmanager.h"
#include "editortestsupport.h"
#include "mediaplaybackcontroller.h"
#include "mediaplaybacksession.h"
#include "mediaviewer.h"
#include "mediarangeservice.h"
#include "localmediastore.h"
#include "mediasource.h"
#include "noteeditor.h"
#include "secureenvelope.h"
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QWheelEvent>

#include <QDataStream>
#include <QBuffer>
#include <QImage>
#include <QtTest>
#if defined(ANYKEEP_MULTIMEDIA_AVAILABLE) && QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
#include <QVideoFrame>
#include <QVideoFrameFormat>
#include <QVideoSink>
#endif

using namespace AnyKeep;

class MediaPlaybackSuspendTest : public QObject {
    Q_OBJECT
    static QByteArray silentWav()
    {
        QByteArray  wav;
        QDataStream data(&wav, QIODevice::WriteOnly);
        data.setByteOrder(QDataStream::LittleEndian);
        constexpr quint32 payloadSize = 16000 * 2 * 8;
        data.writeRawData("RIFF", 4);
        data << quint32(payloadSize + 36);
        data.writeRawData("WAVEfmt ", 8);
        data << quint32(16) << quint16(1) << quint16(1) << quint32(16000) << quint32(32000) << quint16(2)
             << quint16(16);
        data.writeRawData("data", 4);
        data << payloadSize;
        wav.append(QByteArray(payloadSize, '\0'));
        return wav;
    }

private slots:
    void videoFrameAvailabilityTracksTheAttachedSink()
    {
#if defined(ANYKEEP_MULTIMEDIA_AVAILABLE) && QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
        MediaReference reference;
        reference.id           = QUuid::createUuid();
        reference.portableName = QStringLiteral("frames.mp4");
        reference.mediaType    = QStringLiteral("video/mp4");
        QObject    borrower;
        auto      *session  = MediaPlaybackSession::acquire(reference, &borrower);
        auto      &playback = *session;
        QVideoSink sink;
        playback.attachVideoOutput(&sink);
        QVERIFY(!playback.hasVideoFrame());
        QVideoFrame frame(QVideoFrameFormat(QSize(2, 2), QVideoFrameFormat::Format_RGBA8888));
        sink.setVideoFrame(frame);
        QVERIFY(playback.hasVideoFrame());
        sink.setVideoFrame({});
        QVERIFY(!playback.hasVideoFrame());
        sink.setVideoFrame(frame);
        QVERIFY(playback.hasVideoFrame());
        {
            QVideoSink separateWindow;
            playback.attachVideoOutput(&separateWindow);
            QVERIFY(playback.hasVideoFrame());
            QVERIFY(separateWindow.videoFrame().isValid());
            QVideoFrame laterFrame(frame.surfaceFormat());
            laterFrame.setStartTime(42000);
            separateWindow.setVideoFrame(laterFrame);
            playback.detachVideoOutput(&separateWindow);
            QCOMPARE(sink.videoFrame().startTime(), qint64(42000));
        }
        // Returning the separate presentation restores the surviving output.
        QVERIFY(playback.hasVideoFrame());
        sink.setVideoFrame({});
        QVERIFY(!playback.hasVideoFrame());
        playback.detachVideoOutput(&sink);
        QVERIFY(!playback.hasVideoFrame());
#else
        QSKIP("Qt Multimedia is unavailable");
#endif
    }

    void videoOutputAttachmentDoesNotInvalidateCurrentSource()
    {
#if defined(ANYKEEP_MULTIMEDIA_AVAILABLE) && QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
        NoteEditor              editor;
        MediaPlaybackController playback(&editor);
        MediaReference          reference;
        reference.id           = QUuid::createUuid();
        reference.portableName = QStringLiteral("binding-loop.wav");
        reference.mediaType    = QStringLiteral("audio/wav");
        const auto wav         = silentWav();
        reference.size         = wav.size();
        editor.setMedia({ reference });
        MediaRangeService::registerResolver(
            &editor, [reference](const MediaReference &r) { return r.id == reference.id; },
            [wav](MediaReference, qint64 offset, qint64 count, MediaRangeService::Completion done) {
                done(wav.mid(offset, count), {});
            });
        QVideoSink sink;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("playback"), &playback);
        engine.rootContext()->setContextProperty(QStringLiteral("testSink"), &sink);
        engine.rootContext()->setContextProperty(QStringLiteral("testUri"), reference.uri());
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            Item {
                id: root
                property bool current: playback.currentSourceUri === testUri
                Loader {
                    active: root.current
                    sourceComponent: Item {
                        Component.onCompleted: playback.attachVideoOutput(testSink)
                        Component.onDestruction: playback.detachVideoOutput(testSink)
                    }
                }
            }
        )",
                          QUrl());
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QTest::failOnWarning(QRegularExpression(QStringLiteral(".*Binding loop.*")));
        std::unique_ptr<QObject> view(component.create());
        QVERIFY(view);
        QSignalSpy sourceChanges(&playback, &MediaPlaybackController::currentSourceUriChanged);
        QVERIFY(playback.play(reference.uri()));
        QTRY_COMPARE_WITH_TIMEOUT(playback.duration(), qint64(8000), 10000);
        playback.pause();
        QVERIFY(view->property("current").toBool());
        QCOMPARE(sourceChanges.count(), 1);
        sink.setVideoFrame(QVideoFrame(QVideoFrameFormat(QSize(2, 2), QVideoFrameFormat::Format_RGBA8888)));
        playback.suspend();
        QCOMPARE(sourceChanges.count(), 1);
        playback.stop();
        QCOMPARE(sourceChanges.count(), 2);
        QVERIFY(!view->property("current").toBool());
#else
        QSKIP("Qt Multimedia is unavailable");
#endif
    }

    void independentWindowKeepsPlaybackAfterTheNoteIsDestroyed()
    {
        using namespace AnyKeep::TestSupport;
        DraftManager drafts(std::make_unique<MemoryDraftStore>());
        auto         editor     = std::make_unique<NoteEditor>(plainNote(), drafts);
        auto        *controller = qobject_cast<MediaPlaybackController *>(editor->mediaPlayback());
        if (!controller->available())
            QSKIP("Qt Multimedia is unavailable");
        MediaReference reference;
        reference.id           = QUuid::createUuid();
        reference.portableName = QStringLiteral("window.wav");
        reference.mediaType    = QStringLiteral("video/mp4");
        const auto wav         = silentWav();
        reference.size         = wav.size();
        editor->setMedia({ reference });
        QObject provider;
        MediaRangeService::registerResolver(
            &provider, [reference](const auto &item) { return item.id == reference.id; },
            [&wav](MediaReference, qint64 offset, qint64 length, MediaRangeService::Completion done) {
                done(wav.mid(offset, length), {});
            });
        QVERIFY(controller->play(reference.uri()));
        QTRY_COMPARE_WITH_TIMEOUT(controller->duration(), qint64(8000), 10000);
        QObject                        probe;
        QPointer<MediaPlaybackSession> session = MediaPlaybackSession::acquire(reference, &probe);
        QCOMPARE(session->leaseCount(), 2);
        QVERIFY(controller->openWindow(reference.uri(), QStringLiteral("Independent video"), QString(),
                                       QUrl(QStringLiteral("qrc:/qml/editor/blocks/MediaPlayerWindow.qml"))));
        QCOMPARE(session->leaseCount(), 3);
        session->release(&probe);
        QQuickWindow *window = nullptr;
        for (auto *candidate : QGuiApplication::allWindows()) {
            if (candidate->objectName() == QLatin1String("detachedMediaWindow"))
                window = qobject_cast<QQuickWindow *>(candidate);
        }
        QVERIFY(window);
        QVERIFY(window->isVisible());
        QVERIFY(editor->close());
        QCOMPARE(session->leaseCount(), 1);
        QVERIFY(controller->currentSourceUri().isEmpty());
        editor.reset();
        QVERIFY(session);
        QCOMPARE(session->leaseCount(), 1);
        QVERIFY(session->playing());
        QVERIFY(window->close());
        QTRY_VERIFY(session.isNull());

        // The gallery consumes an independent ordered snapshot. Switch
        // between remote audio and an image without recreating the window.
        reference.mediaType = QStringLiteral("audio/wav");
        const auto audio = reference;
        QImage image(8, 8, QImage::Format_RGB32);
        image.fill(Qt::red);
        QByteArray png;
        QBuffer buffer(&png);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(image.save(&buffer, "PNG"));
        reference.id = QUuid::createUuid();
        reference.portableName = QStringLiteral("independent.png");
        reference.mediaType = QStringLiteral("image/png");
        reference.size = png.size();
        QObject imageProvider;
        MediaRangeService::registerResolver(&imageProvider, [reference](const auto &item) { return item.id == reference.id; },
            [&png](MediaReference, qint64 offset, qint64 length, MediaRangeService::Completion done) {
                done(png.mid(offset, length), {});
            });
        MediaListModel model;
        model.replace({{QStringLiteral("audio"), audio, false}, {QStringLiteral("image"), reference, false}});
        QCOMPARE(model.indexOf(QStringLiteral("image")), 1);
        session = MediaPlaybackSession::acquire(audio, &probe);
        QVERIFY(MediaViewer::open(model, 0, QUrl(QStringLiteral("qrc:/qml/editor/blocks/MediaPlayerWindow.qml"))));
        QTRY_COMPARE_WITH_TIMEOUT(session->duration(), qint64(8000), 10000);
        QCOMPARE(session->leaseCount(), 2);
        session->release(&probe);
        window = nullptr;
        for (auto *candidate : QGuiApplication::allWindows()) {
            if (candidate->objectName() == QLatin1String("detachedMediaWindow") && candidate->isVisible())
                window = qobject_cast<QQuickWindow *>(candidate);
        }
        QVERIFY(window && window->property("audio").toBool());
        auto *viewer = qobject_cast<MediaViewer *>(window->property("viewer").value<QObject *>());
        QVERIFY(viewer);
        QCOMPARE(viewer->model()->count(), 2);
        // Refreshing the source does not change the opened gallery snapshot.
        model.replace({});
        const auto wheel = [&](int delta, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
            const QPoint local(window->width() / 2, window->height() / 3);
            QWheelEvent event(local, window->mapToGlobal(local), {}, QPoint(0, delta),
                              Qt::NoButton, modifiers, Qt::NoScrollPhase, false);
            QCoreApplication::sendEvent(window, &event);
        };
        wheel(-60);
        QCOMPARE(viewer->currentIndex(), 0);
        wheel(-60);
        QTRY_COMPARE(viewer->currentIndex(), 1);
        QTRY_VERIFY(session.isNull());
        QVERIFY(window->isVisible());
        QVERIFY(window->property("image").toBool());
        auto *preview = window->findChild<QObject *>(QStringLiteral("detachedMediaPreview"));
        QVERIFY(preview);
        QTRY_COMPARE(preview->property("status").toInt(), 1); // Image.Ready
        wheel(120, Qt::ControlModifier);
        QCOMPARE(viewer->currentIndex(), 1);
        QVERIFY(window->property("imageZoom").toDouble() > 1.0);
        wheel(120);
        QTRY_COMPARE(viewer->currentIndex(), 0);
        QCOMPARE(window->property("imageZoom").toDouble(), 1.0);
        QVERIFY(window->property("audio").toBool());
        QVERIFY(!viewer->select(-1));
        QVERIFY(!viewer->select(2));
        QVERIFY(window->close());
    }

    void sessionBorrowersShareAndReturnTheirOwnLeases()
    {
        MediaReference first;
        first.id           = QUuid::createUuid();
        first.portableName = QStringLiteral("clip.mp4");
        first.mediaType    = QStringLiteral("video/mp4");
        QObject                        note;
        auto                           window  = std::make_unique<QObject>();
        QPointer<MediaPlaybackSession> session = MediaPlaybackSession::acquire(first, &note);
        QCOMPARE(MediaPlaybackSession::acquire(first, window.get()), session.data());
        QCOMPARE(MediaPlaybackSession::acquire(first, &note), session.data());
        QCOMPARE(session->leaseCount(), 2);
        auto replaced     = first;
        replaced.checksum = QByteArray(32, 'x');
        auto *other       = MediaPlaybackSession::acquire(replaced, &note);
        QVERIFY(other != session);
        other->release(&note);
        session->release(&note);
        QCOMPARE(session->leaseCount(), 1);
        window.reset();
        QTRY_VERIFY(session.isNull());
    }

    void inlinePlaybackUsesCompleteCacheBeforeRemoteResolver()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        LocalMediaStore store(directory.path(), SecureEnvelope::generateMasterKey());
        int lookups = 0;
        NoteEditor editor;
        MediaPlaybackController playback(&editor);
        if (!playback.available())
            QSKIP("Qt Multimedia is unavailable");

        const auto imported = store.importData(silentWav(), QStringLiteral("voice.wav"), QStringLiteral("audio/wav"));
        QVERIFY(imported);
        auto reference = imported.value;
        reference.blobId.clear();
        reference.remoteData.insert(QStringLiteral("test.cache"), true);
        LocalMediaStore::registerCachedMediaFactory(
            QStringLiteral("test.playback"), &editor,
            [full = imported.value, &store](const MediaReference &candidate) -> std::unique_ptr<MediaSource> {
                if (candidate.id != full.id)
                    return {};
                return createLocalMediaSource(full, &store);
            });
        MediaRangeService::registerResolver(
            &editor,
            [id = reference.id, &lookups](const MediaReference &candidate) {
                if (candidate.id != id)
                    return false;
                ++lookups;
                return true;
            },
            [](MediaReference, qint64, qint64, MediaRangeService::Completion done) {
                done({}, QStringLiteral("Unexpected remote read"));
            });
        editor.setMedia({ reference });
        QVERIFY(playback.play(reference.uri()));
        QCOMPARE(lookups, 0);
        QTRY_COMPARE_WITH_TIMEOUT(playback.duration(), qint64(8000), 10000);
        QCOMPARE(lookups, 0);
        playback.stop();
    }

    void remotePlaybackReopensAtSavedPosition()
    {
        NoteEditor              editor;
        MediaPlaybackController playback(&editor);
        if (!playback.available())
            QSKIP("Qt Multimedia is unavailable");

        const auto wav = silentWav();

        MediaReference reference;
        reference.id           = QUuid::createUuid();
        reference.portableName = QStringLiteral("suspend.wav");
        reference.mediaType    = QStringLiteral("audio/wav");
        reference.size         = wav.size();
        editor.setMedia({ reference });
        int reads = 0;
        MediaRangeService::registerResolver(
            &editor, [reference](const MediaReference &r) { return r.id == reference.id; },
            [&wav, &reads](MediaReference, qint64 offset, qint64 length, MediaRangeService::Completion done) {
                ++reads;
                done(wav.mid(offset, length), {});
            });

        QVERIFY(playback.play(reference.uri()));
        QTRY_COMPARE_WITH_TIMEOUT(playback.duration(), qint64(8000), 10000);
        playback.pause();
        QVERIFY(playback.seek(reference.uri(), 1200));
        QTRY_COMPARE(playback.position(), qint64(1200));
        playback.suspend();
        QCOMPARE(playback.position(), qint64(1200));
        QCOMPARE(playback.currentSourceUri(), reference.uri());
        QVERIFY(!playback.playing());
        playback.suspend();
        QCOMPARE(playback.position(), qint64(1200));
        QVERIFY(playback.seek(reference.uri(), 2400));
        QCOMPARE(playback.position(), qint64(2400));
        const int previousReads = reads;
        QVERIFY(playback.toggle(reference.uri()));
        QTRY_VERIFY_WITH_TIMEOUT(reads > previousReads, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(playback.playing(), 10000);
        playback.pause();
        // Qt Multimedia 6.4/GStreamer applies the restored seek asynchronously.
        // Pause before checking so ordinary playback from zero cannot satisfy
        // this assertion just by advancing for 2.4 seconds.
        QTRY_VERIFY_WITH_TIMEOUT(playback.position() >= 2400, 10000);
        playback.stop();
        QVERIFY(playback.currentSourceUri().isEmpty());
        QCOMPARE(playback.position(), qint64(0));
    }

    void seekWaitsForNewFrameAndClearsOnStop()
    {
#if defined(ANYKEEP_MULTIMEDIA_AVAILABLE) && QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
        NoteEditor              editor;
        MediaPlaybackController playback(&editor);
        const auto              wav = silentWav();
        MediaReference          reference;
        reference.id           = QUuid::createUuid();
        reference.portableName = QStringLiteral("seek.wav");
        reference.mediaType    = QStringLiteral("audio/wav");
        reference.size         = wav.size();
        editor.setMedia({ reference });
        MediaRangeService::registerResolver(
            &editor, [reference](const MediaReference &r) { return r.id == reference.id; },
            [&wav](MediaReference, qint64 offset, qint64 length, MediaRangeService::Completion done) {
                done(wav.mid(offset, length), {});
            });
        QVERIFY(playback.play(reference.uri()));
        QTRY_COMPARE_WITH_TIMEOUT(playback.duration(), qint64(8000), 10000);
        playback.pause();

        // Control frame delivery independently of the decoder to reproduce the
        // interval between the updated playhead and the first frame after seek.
        QVideoSink sink;
        playback.attachVideoOutput(&sink);
        QVERIFY(playback.seek(reference.uri(), 4000));
        QTRY_COMPARE(playback.position(), qint64(4000));
        QVERIFY(playback.seeking());
        QVideoFrame oldFrame(QVideoFrameFormat(QSize(2, 2), QVideoFrameFormat::Format_RGBA8888));
        oldFrame.setStartTime(0);
        sink.setVideoFrame(oldFrame);
        QVERIFY(playback.seeking());
        QVideoFrame newFrame(QVideoFrameFormat(QSize(2, 2), QVideoFrameFormat::Format_RGBA8888));
        newFrame.setStartTime(4000000);
        sink.setVideoFrame(newFrame);
        QVERIFY(!playback.seeking());

        QVERIFY(playback.seek(reference.uri(), 4500));
        QVERIFY(playback.seeking());
        QVERIFY(playback.play(reference.uri()));
        QTRY_VERIFY_WITH_TIMEOUT(playback.position() > 5500, 4000);
        QVERIFY(!playback.seeking());
        playback.pause();

        QVERIFY(playback.seek(reference.uri(), 6000));
        QVERIFY(playback.seeking());
        playback.stop();
        QVERIFY(!playback.seeking());
        playback.detachVideoOutput(&sink);
#else
        QSKIP("Qt Multimedia is unavailable");
#endif
    }

    void seekBeforePlayAndRetryFailedSource()
    {
#if defined(ANYKEEP_MULTIMEDIA_AVAILABLE) && QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
        NoteEditor              editor;
        MediaPlaybackController playback(&editor);
        const auto              wav = silentWav();
        MediaReference          reference;
        reference.id           = QUuid::createUuid();
        reference.portableName = QStringLiteral("retry.wav");
        reference.mediaType    = QStringLiteral("audio/wav");
        reference.size         = wav.size();
        editor.setMedia({ reference });
        bool failRead = true;
        MediaRangeService::registerResolver(
            &editor, [reference](const MediaReference &r) { return r.id == reference.id; },
            [&wav, &failRead](MediaReference, qint64 offset, qint64 length, MediaRangeService::Completion done) {
                if (failRead)
                    done({}, QStringLiteral("Missing remote range"));
                else
                    done(wav.mid(offset, length), {});
            });

        QVERIFY(playback.seek(reference.uri(), 4000));
        QTRY_VERIFY_WITH_TIMEOUT(!playback.errorString().isEmpty(), 10000);
        QVERIFY(!playback.loading());
        QVERIFY(!playback.seeking());
        QVERIFY(!playback.playing());
        QCOMPARE(playback.position(), qint64(4000));
        failRead = false;
        QVERIFY(playback.toggle(reference.uri()));
        QTRY_VERIFY_WITH_TIMEOUT(playback.playing() && playback.position() >= 4000, 10000);
        QVERIFY(playback.errorString().isEmpty());
        playback.stop();

        QVERIFY(playback.seek(reference.uri(), 4000));
        QTRY_COMPARE_WITH_TIMEOUT(playback.duration(), qint64(8000), 10000);
        QVERIFY(!playback.playing());
        QVERIFY(playback.play(reference.uri()));
        QTRY_VERIFY_WITH_TIMEOUT(playback.playing() && playback.position() > 4100, 3000);
        playback.stop();
#else
        QSKIP("Qt Multimedia is unavailable");
#endif
    }
};

QTEST_MAIN(MediaPlaybackSuspendTest)
#include "mediaplaybacksuspend_test.moc"
