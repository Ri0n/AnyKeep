#include "notedialog.h"
#include "notewindowgeometrystore.h"

#include "anykeep.h"
#include "deintegrationinterface.h"
#include "desktopeditorplatformbackend.h"
#include "desktopnoteactions.h"
#include "draftmanager.h"
#include "editorcursorcontroller.h"
#include "foldercatalogmanager.h"
#include "folderoperationscontroller.h"
#include "localmediaimageprovider.h"
#include "noteblockmodel.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notestorage.h"
#include "pluginmanager.h"
#include "speechrecognitioncontroller.h"
#include "stickynotesmanager.h"
#include "storageiconimageprovider.h"
#include "textdroputils.h"
#include "themediconimageprovider.h"
#include "utils.h"
#include "windowgeometryutils.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDebug>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGuiApplication>
#include <QMimeData>
#include <QPalette>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QVariantMap>

namespace AnyKeep {

namespace {
    // Unlike openDialogs(), this also includes closed views awaiting deleteLater().
    QSet<NoteDialog *> &liveStandaloneNoteViews()
    {
        static QSet<NoteDialog *> views;
        return views;
    }

    QPointer<QQmlEngine> &sharedStandaloneNoteEngineStorage()
    {
        static QPointer<QQmlEngine> sharedEngine;
        return sharedEngine;
    }

    QQmlEngine *sharedStandaloneNoteEngine()
    {
        auto &sharedEngine = sharedStandaloneNoteEngineStorage();
        if (sharedEngine)
            return sharedEngine;

        sharedEngine = new QQmlEngine;
        installLocalMediaImageProvider(sharedEngine);
        installStorageIconImageProvider(sharedEngine);
        installThemedIconImageProvider(sharedEngine);
        installEditorCursorController(sharedEngine->rootContext());
        return sharedEngine;
    }

    void destroySharedStandaloneNoteEngine()
    {
        auto &sharedEngine = sharedStandaloneNoteEngineStorage();
        if (!sharedEngine)
            return;

        QList<QPointer<NoteDialog>> pendingViews;
        for (auto *view : liveStandaloneNoteViews())
            pendingViews.append(view);
        for (const auto &view : pendingViews) {
            if (view)
                QCoreApplication::sendPostedEvents(view, QEvent::DeferredDelete);
        }
        // Never invalidate the engine (including Fluent's Config singleton)
        // while a view can still evaluate its QML bindings.
        if (!liveStandaloneNoteViews().isEmpty())
            return;

        qInfo() << "Shared standalone note QML engine destruction started";
        sharedEngine->collectGarbage();
        delete sharedEngine.data();
        sharedEngine = nullptr;
        qInfo() << "Shared standalone note QML engine destruction finished";
    }

    void scheduleStandaloneNoteGarbageCollection()
    {
        static QPointer<QTimer> timer;
        if (!timer) {
            timer = new QTimer(QCoreApplication::instance());
            timer->setSingleShot(true);
            QObject::connect(timer, &QTimer::timeout, sharedStandaloneNoteEngine(), [] {
                if (!NoteDialog::openDialogs().isEmpty())
                    return;

                sharedStandaloneNoteEngine()->collectGarbage();
                qDebug() << "Collected shared standalone note QML garbage";
            });
        }

        timer->start(1500);
    }

    bool invokeQmlTextDrop(QObject *object, const QString &text, const QPointF &position,
                           const TextDropUtils::CodeDetection &code)
    {
        if (!object || text.isEmpty())
            return false;
        QVariant inserted;
        return QMetaObject::invokeMethod(object, "insertDroppedTextAtPoint", Q_RETURN_ARG(QVariant, inserted),
                                         Q_ARG(QVariant, text), Q_ARG(QVariant, position.x()),
                                         Q_ARG(QVariant, position.y()), Q_ARG(QVariant, code.language),
                                         Q_ARG(QVariant, code.isCode))
            && inserted.toBool();
    }
}

QHash<QPair<QString, QString>, NoteDialog *> NoteDialog::dialogs_;
QSet<NoteDialog *>                           NoteDialog::allDialogs_;

NoteDialog::NoteDialog(const Note &note, Main *main, const QUuid &draftId, Mode mode) :
    QQuickView(sharedStandaloneNoteEngine(), nullptr), main_(main),
    editor_(DraftManager::instance()->acquireEditor(note, draftId)),
    platformBackend_(new DesktopEditorPlatformBackend(editor_, this)), desktopActions_(new DesktopNoteActions(this)),
    speechController_(new SpeechRecognitionController(this)), mode_(mode)
{
    Q_ASSERT(main_);
    allDialogs_.insert(this);
    liveStandaloneNoteViews().insert(this);
    windowId_ = currentWindowId();
    importLegacyWindowState();
    auto *windowStates = NoteWindowGeometryStore::instance();
    windowStates->markShown(windowId_, editor_->draftId());
    const auto windowState = windowStates->entry(windowId_);

    Qt::WindowFlags flags = Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowMinMaxButtonsHint
        | Qt::WindowCloseButtonHint;
    if (windowState && windowState->keepAbove)
        flags |= Qt::WindowStaysOnTopHint;
    setFlags(flags);
    setResizeMode(QQuickView::SizeRootObjectToView);
    setMinimumSize(QSize(320, 240));
    resize(560, 520);
    updateBackgroundColor();

    desktopActions_->setEditor(editor_);
    speechController_->setEditor(editor_);
    speechController_->setProvider(main_->pluginManager()->speechRecognitionProvider());
    speechController_->setPunctuationProvider(main_->pluginManager()->punctuationProvider());
    main_->pluginManager()->attachEditorPlatformBackend(platformBackend_);
    platformBackend_->setDragSource(this);
    platformBackend_->setDialogParent(this);
    platformBackend_->setEditorFont(main_->editorFont());
    platformBackend_->setTitleHighlightColor(main_->titleHighlightColor());
    connect(main_, &Main::editorFontChanged, platformBackend_, &EditorPlatformBackend::setEditorFont);
    connect(main_, &Main::titleHighlightColorChanged, platformBackend_, &EditorPlatformBackend::setTitleHighlightColor);

    connect(main_, &Main::settingsUpdated, this, [this] {
        platformBackend_->reloadVisualSettings();
        speechController_->setProvider(main_->pluginManager()->speechRecognitionProvider());
        speechController_->setPunctuationProvider(main_->pluginManager()->punctuationProvider());
    });
    connect(editor_, &NoteEditor::externalCloseRequested, this, [this] {
        trashRequested_ = true;
        requestDeferredClose();
    });
    connect(editor_, &NoteEditor::identityChanged, this, [this] {
        if (!registryKey_.first.isEmpty() && !registryKey_.second.isEmpty() && dialogs_.value(registryKey_) == this) {
            dialogs_.remove(registryKey_);
        }
        registryKey_ = {};
        if (!editor_->storageId().isEmpty() && !editor_->noteId().isEmpty()) {
            registryKey_ = { editor_->storageId(), editor_->noteId() };
            dialogs_.insert(registryKey_, this);
        }
        // Publication gives a draft its note id: the window state follows.
        const QString windowId = currentWindowId();
        if (!windowId.isEmpty() && windowId != windowId_) {
            NoteWindowGeometryStore::instance()->rename(windowId_, windowId);
            windowId_ = windowId;
            main_->setWindowIdentity(this, windowId_);
        }
    });
    connect(editor_, &NoteEditor::textChanged, this, &NoteDialog::updateWindowTitle);
    connect(platformBackend_, &EditorPlatformBackend::operationFailed, this, &NoteDialog::operationFailed);
    connect(desktopActions_, &DesktopNoteActions::operationFailed, this, &NoteDialog::operationFailed);
    connect(speechController_, &SpeechRecognitionController::operationFailed, this, &NoteDialog::operationFailed);
    connect(this, SIGNAL(operationFailed(QString)), main_, SLOT(notifyError(QString)));

    QVariantMap initialProperties;
    initialProperties.insert(QStringLiteral("noteEditor"), QVariant::fromValue(static_cast<QObject *>(editor_)));
    initialProperties.insert(QStringLiteral("desktopEditorPlatform"),
                             QVariant::fromValue(static_cast<QObject *>(platformBackend_)));
    initialProperties.insert(QStringLiteral("desktopNoteActions"),
                             QVariant::fromValue(static_cast<QObject *>(desktopActions_)));
    initialProperties.insert(QStringLiteral("desktopSpeech"),
                             QVariant::fromValue(static_cast<QObject *>(speechController_)));
    initialProperties.insert(QStringLiteral("standaloneHost"), QVariant::fromValue(static_cast<QObject *>(this)));
    setInitialProperties(initialProperties);

    QElapsedTimer qmlLoadTimer;
    qmlLoadTimer.start();
    setSource(QUrl(QStringLiteral("qrc:/qml/StandaloneNoteWindow.qml")));
    qDebug() << "Standalone note QML instantiated in" << qmlLoadTimer.elapsed() << "ms";
    if (status() == QQuickView::Error)
        qWarning() << "Failed to create standalone note QML window" << errors();
    // NoteBlockEditorImpl registers the actual document view. The window root
    // is a shell and must not participate in cursor/history view selection.
    // The editor starts with already-loaded text, so no textChanged signal is
    // emitted while this view is being constructed. Set the native window
    // decoration title explicitly instead of waiting for the first edit.
    updateWindowTitle();

    if (!editor_->noteId().isEmpty()) {
        Q_ASSERT(!findDialog(editor_->storageId(), editor_->noteId()));
        registryKey_ = { editor_->storageId(), editor_->noteId() };
        dialogs_.insert(registryKey_, this);
    }

    const auto storage = note.storage();
    if (storage)
        setIcon(storage->noteIcon());
    updateWindowTitle();

    // Everything is decided before the window is shown, so that it appears
    // where it was rather than moving there once visible.
    const auto  restore    = main_->restoreWindowGeometry(this, windowId_);
    const QRect stored     = windowState ? windowState->geometry : QRect();
    const QRect safeStored = WindowGeometryUtils::constrainToCurrentScreens(stored, minimumSize());
    if (restore == WindowGeometryRestoreResult::Pending) {
        if (safeStored.isValid())
            resize(safeStored.size());
    } else if (restore == WindowGeometryRestoreResult::Unsupported) {
        if (safeStored.isValid()) {
            setGeometry(safeStored);
        } else if (screen()) {
            const QRect available = screen()->availableGeometry();
            const int   x         = QRandomGenerator::global()->bounded(available.left() + available.width() / 4,
                                                                        available.left() + available.width() / 2);
            const int   y         = QRandomGenerator::global()->bounded(available.top() + available.height() / 4,
                                                                        available.top() + available.height() / 2);
            setPosition(x, y);
        }
    }

    // An integration that restores the geometry itself may apply it only once
    // the native window is shown. Validate twice: once on the next event-loop
    // turn and once after the window manager has had time to process it.
    if (restore == WindowGeometryRestoreResult::Restored) {
        QTimer::singleShot(0, this, &NoteDialog::ensureWindowGeometryVisible);
        QTimer::singleShot(250, this, &NoteDialog::ensureWindowGeometryVisible);
    }
}

NoteDialog::~NoteDialog()
{
    removeFromRegistry();
    platformBackend_->setDragSource(nullptr);
    setSource(QUrl());
    liveStandaloneNoteViews().remove(this);
    if (allDialogs_.isEmpty())
        scheduleStandaloneNoteGarbageCollection();
}

NoteDialog *NoteDialog::findDialog(const QString &storageId, const QString &noteId)
{
    return dialogs_.value({ storageId, noteId });
}

QList<NoteDialog *> NoteDialog::openDialogs() { return allDialogs_.values(); }

void NoteDialog::shutdownQmlEngine()
{
    // A failed checkpoint may have left a window open. Keep its engine valid.
    if (openDialogs().isEmpty())
        destroySharedStandaloneNoteEngine();
}

void NoteDialog::setText(const QString &text)
{
    editor_->setText(text);
    if (rootObject())
        QMetaObject::invokeMethod(rootObject(), "focusInitialEditor", Qt::QueuedConnection);
}

void NoteDialog::show()
{
#ifdef Q_OS_WIN
    if (!isVisible() && !initialRevealDone_ && !initialRevealPending_) {
        // A new native QQuickView can be composed by Windows before its scene
        // graph has submitted a frame. Keep it transparent until that frame
        // is actually swapped instead of relying on an arbitrary delay.
        initialRevealPending_ = true;
        initialFrameTimer_.start();
        setOpacity(0.0);
        connect(this, &QQuickWindow::frameSwapped, this, &NoteDialog::revealAfterInitialFrame,
                Qt::SingleShotConnection);
        QQuickView::show();
        QTimer::singleShot(1000, this, &NoteDialog::revealAfterInitialFrame);
        return;
    }
#endif
    QQuickView::show();
}

void NoteDialog::revealAfterInitialFrame()
{
    if (!initialRevealPending_)
        return;

    initialRevealPending_ = false;
    initialRevealDone_    = true;
    qDebug() << "Standalone note first frame ready in" << initialFrameTimer_.elapsed() << "ms";
    if (isVisible())
        setOpacity(1.0);
}

void NoteDialog::registerWindowGeometry()
{
    const auto restore = main_->restoreWindowGeometry(this, windowId_);
    if (restore == WindowGeometryRestoreResult::Restored) {
        QTimer::singleShot(0, this, &NoteDialog::ensureWindowGeometryVisible);
        QTimer::singleShot(250, this, &NoteDialog::ensureWindowGeometryVisible);
    }
}

bool NoteDialog::alwaysOnTop() const { return flags().testFlag(Qt::WindowStaysOnTopHint); }

void NoteDialog::reportError(const QString &message)
{
    if (!message.isEmpty())
        emit operationFailed(message);
}

bool NoteDialog::pinAvailable() const
{
    // A new note is first stored as a draft and published when this window
    // closes.  pinNote() deliberately follows that same path, so requiring a
    // remote note id here made the most useful case (write a note and pin it
    // immediately) unnecessarily unavailable.
    return !tutorial() && main_->stickyNotesManager()->isAvailable();
}

void NoteDialog::requestClose() { requestDeferredClose(); }

void NoteDialog::requestDeferredClose()
{
    if (closing_ || closeQueued_)
        return;

    closeQueued_ = true;
    QMetaObject::invokeMethod(
        this,
        [this] {
            closeQueued_ = false;
            close();
        },
        Qt::QueuedConnection);
}

bool NoteDialog::trashNote()
{
    if (tutorial()) {
        requestDeferredClose();
        return true;
    }

    flushEditorChanges();

    auto *folderCatalog = FolderCatalogManager::instance();
    if (!folderCatalog->isAvailable()) {
        emit operationFailed(tr("The encrypted folder catalog is unavailable"));
        return false;
    }

    auto      *drafts   = DraftManager::instance();
    const auto prepared = drafts->prepareForRecycle(editor_->storageId(), editor_->noteId(),
                                                    FolderCatalog::recycleBinId(), editor_->draftId());
    if (!prepared) {
        emit operationFailed(prepared.error.message);
        return false;
    }

    const auto recycleStorageId = prepared.value.storageId;
    const auto recycleNoteId    = prepared.value.noteId;
    if (!recycleStorageId.isEmpty() && !recycleNoteId.isEmpty()) {
        const QUuid previousFolderId = folderCatalog->catalog().folderForNote(recycleStorageId, recycleNoteId);
        if (const auto error = folderCatalog->recycleNote(recycleStorageId, recycleNoteId, previousFolderId)) {
            emit operationFailed(error.message);
            return false;
        }

        auto *folderOperations = FolderOperationsController::instance();
        if (!folderOperations->publishRecycledNote(*drafts, recycleStorageId, recycleNoteId,
                                                    prepared.value.draftId)) {
            emit operationFailed(folderOperations->errorString());
            return false;
        }
    } else {
        drafts->publishPending();
    }

    trashRequested_ = true;
    requestDeferredClose();
    return true;
}

void NoteDialog::openLinkedNote(const QString &storageId, const QString &noteId)
{
    if (main_)
        main_->openNoteDialog(storageId, noteId);
}

bool NoteDialog::pinNote()
{
    if (tutorial())
        return false;
    flushEditorChanges();
    if (!editor_->save()) {
        emit operationFailed(editor_->errorString());
        return false;
    }
    pinning_ = true;
    requestDeferredClose();
    return true;
}

void NoteDialog::setAlwaysOnTop(bool enabled)
{
    if (alwaysOnTop() == enabled)
        return;

    const bool wasVisible = isVisible();
    auto       newFlags   = flags();
    newFlags.setFlag(Qt::WindowStaysOnTopHint, enabled);

    // Some window-system backends only recreate the native window after a
    // hide/setFlags/show sequence. Calling setFlag() on the visible QQuickView
    // was therefore a no-op on affected desktop configurations.
    if (wasVisible)
        hide();
    setFlags(newFlags);
    NoteWindowGeometryStore::instance()->setKeepAbove(windowId_, enabled, editor_->draftId());

    // Wayland does not let a client reliably impose stacking by changing a
    // Qt window flag. The recreated surface is identified to the desktop
    // integration again; its compositor helper applies keep-above there.
    if (QGuiApplication::platformName().contains(QLatin1String("wayland"), Qt::CaseInsensitive))
        main_->restoreWindowGeometry(this, windowId_);

    if (wasVisible) {
        show();
        main_->activateWindow(this);
    }
    emit alwaysOnTopChanged();
}

void NoteDialog::closeEvent(QCloseEvent *event)
{
    if (closing_) {
        event->accept();
        return;
    }
    closing_     = true;
    closeQueued_ = false;
    flushEditorChanges();
    const bool closed = tutorial() ? editor_->discardAndClose() : (trashRequested_ || editor_->close());
    if (!closed) {
        closing_ = false;
        emit operationFailed(editor_->errorString());
        event->ignore();
        return;
    }

    const bool  awaitingPublication = !tutorial() && editor_->hasPersistedDraft();
    const QRect preferredGeometry   = frameGeometry();
    saveGeometryState(trashRequested_);
    removeFromRegistry();
    if (pinning_ && !tutorial())
        main_->pinNote(editor_->note(), editor_->draftId(), awaitingPublication, preferredGeometry);

    // Keep the QML object tree alive until deleteLater() runs. Destroying it
    // from closeEvent() is unsafe when close was requested by a QML signal
    // handler (for example, the toolbar delete action).
    event->accept();
    QQuickView::closeEvent(event);
    deleteLater();
}

bool NoteDialog::event(QEvent *event)
{
    if (event->type() == QEvent::ApplicationPaletteChange) {
        // The QML control palette and the QQuickView clear color are updated
        // through separate paths. Re-read the application palette after Qt
        // has finished delivering the theme-change event.
        QTimer::singleShot(0, this, &NoteDialog::updateBackgroundColor);
    } else if (event->type() == QEvent::WindowDeactivate && !tutorial()) {
        flushEditorChanges();
        editor_->save();
    } else if (event->type() == QEvent::WindowActivate && !tutorial()) {
        editor_->reloadNewerDraft();
    } else if (event->type() == QEvent::DragEnter) {
        auto *drag         = static_cast<QDragEnterEvent *>(event);
        fileDragAccepted_  = platformBackend_->canAcceptFileMimeData(drag->mimeData());
        imageDragAccepted_ = !fileDragAccepted_ && platformBackend_->canAcceptImageMimeData(drag->mimeData());
        textDragAccepted_
            = !fileDragAccepted_ && !imageDragAccepted_ && !TextDropUtils::plainText(drag->mimeData()).isEmpty();
        if (fileDragAccepted_ || imageDragAccepted_ || textDragAccepted_) {
            drag->setDropAction(Qt::CopyAction);
            drag->accept();
            return true;
        }
    } else if (event->type() == QEvent::DragMove && (fileDragAccepted_ || imageDragAccepted_ || textDragAccepted_)) {
        auto *drag = static_cast<QDragMoveEvent *>(event);
        drag->setDropAction(Qt::CopyAction);
        drag->accept();
        return true;
    } else if (event->type() == QEvent::DragLeave) {
        fileDragAccepted_  = false;
        imageDragAccepted_ = false;
        textDragAccepted_  = false;
    } else if (event->type() == QEvent::Drop && (fileDragAccepted_ || imageDragAccepted_ || textDragAccepted_)) {
        auto      *drop            = static_cast<QDropEvent *>(event);
        const bool fileDrop        = fileDragAccepted_;
        const bool imageDrop       = imageDragAccepted_;
        fileDragAccepted_          = false;
        imageDragAccepted_         = false;
        textDragAccepted_          = false;
        const QPointF dropPosition = drop->position();
        if (fileDrop || imageDrop)
            flushEditorChanges();
        const bool handled = fileDrop
            ? platformBackend_->insertFileMimeData(drop->mimeData(), insertionRowAt(dropPosition))
            : imageDrop ? platformBackend_->insertImageMimeData(drop->mimeData(), insertionRowAt(dropPosition))
                        : invokeQmlTextDrop(rootObject(), TextDropUtils::plainText(drop->mimeData()), dropPosition,
                                            TextDropUtils::detectCode(drop->mimeData()));
        if (handled) {
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
        } else {
            drop->ignore();
        }
        return true;
    }
    return QQuickView::event(event);
}

QString NoteDialog::currentWindowId() const
{
    if (tutorial())
        return NoteWindowGeometryStore::tutorialWindowId();
    return NoteWindowGeometryStore::windowId(editor_->storageId(), editor_->noteId(), editor_->draftId());
}

void NoteDialog::importLegacyWindowState()
{
    // Earlier versions kept window state in the settings, under keys built
    // from the same ids. Move it once.
    auto *windowStates = NoteWindowGeometryStore::instance();
    if (windowId_.isEmpty() || windowStates->entry(windowId_))
        return;
    QString legacyKey;
    if (tutorial())
        legacyKey = QStringLiteral("geometry.tutorial");
    else if (!editor_->noteId().isEmpty())
        legacyKey = QStringLiteral("geometry.%1.%2").arg(editor_->storageId(), editor_->noteId());
    else
        legacyKey = QStringLiteral("geometry.draft.%1").arg(editor_->draftIdString());
    const QString alwaysOnTopKey = legacyKey + QStringLiteral(".always-on-top");

    QSettings   settings;
    const QRect geometry = settings.value(legacyKey).toRect();
    if (geometry.isValid())
        windowStates->setGeometry(windowId_, geometry);
    if (settings.value(alwaysOnTopKey, false).toBool())
        windowStates->setKeepAbove(windowId_, true);
    settings.remove(legacyKey);
    settings.remove(alwaysOnTopKey);
}

void NoteDialog::updateBackgroundColor() { setColor(QGuiApplication::palette().color(QPalette::Base)); }

void NoteDialog::updateWindowTitle()
{
    const QString displayTitle = editor_->displayTitle().trimmed();
    setTitle(Utils::cuttedDots(displayTitle.isEmpty() ? tr("[No Title]") : displayTitle, 256));
}

void NoteDialog::ensureWindowGeometryVisible()
{
    const QRect current = geometry();
    const QRect safe    = WindowGeometryUtils::constrainToCurrentScreens(current, minimumSize());
    if (safe.isValid() && safe != current)
        setGeometry(safe);
}

void NoteDialog::saveGeometryState(bool remove)
{
    auto *windowStates = NoteWindowGeometryStore::instance();
    if (remove) {
        main_->removeWindowGeometry(windowId_);
        windowStates->remove(windowId_);
        return;
    }
    // A compositor helper saves where the window really is; otherwise the
    // window knows its own geometry.
    if (!main_->saveWindowGeometry(this, windowId_))
        windowStates->setGeometry(windowId_, QRect(position(), size()), editor_->draftId());
}

void NoteDialog::removeFromRegistry()
{
    allDialogs_.remove(this);
    if (!registryKey_.first.isEmpty() && !registryKey_.second.isEmpty() && dialogs_.value(registryKey_) == this)
        dialogs_.remove(registryKey_);
    registryKey_ = {};
}

void NoteDialog::flushEditorChanges()
{
    if (rootObject())
        QMetaObject::invokeMethod(rootObject(), "flushPendingEditorChanges");
}

bool NoteDialog::checkpoint()
{
    if (tutorial())
        return true;
    flushEditorChanges();
    return !editor_ || editor_->save();
}

int NoteDialog::insertionRowAt(const QPointF &position) const
{
    if (!rootObject())
        return editor_->model()->rowCount();
    QVariant result;
    if (!QMetaObject::invokeMethod(rootObject(), "insertionRowAtPoint", Q_RETURN_ARG(QVariant, result),
                                   Q_ARG(QVariant, position.x()), Q_ARG(QVariant, position.y()))) {
        return editor_->model()->rowCount();
    }
    return qBound(0, result.toInt(), editor_->model()->rowCount());
}

} // namespace AnyKeep
