#include "notesmanagerwindow.h"

#include "backupcontroller.h"

#include "desktopeditorplatformbackend.h"
#include "desktopnoteactions.h"
#include "editorcursorcontroller.h"
#include "localmediaimageprovider.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notestorage.h"
#include "notesworkspacecontroller.h"
#include "settingswindow.h"
#include "speechrecognitioncontroller.h"
#include "storageiconimageprovider.h"
#include "themediconimageprovider.h"
#include "updatecontroller.h"
#include "windowgeometryutils.h"

#include <QDebug>
#include <QFileDialog>
#include <QJSValue>
#include <QStandardPaths>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QSettings>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QtGlobal>

namespace AnyKeep {

NotesManagerWindow::NotesManagerWindow(QObject *parent) : NotesManagerWindow(nullptr, parent) {}

NotesManagerWindow::NotesManagerWindow(UpdateController *updates, QObject *parent) : QObject(parent), updates_(updates)
{
    workspace_        = new NotesWorkspaceController(this);
    platformBackend_  = new DesktopEditorPlatformBackend(workspace_->editor(), this);
    desktopActions_   = new DesktopNoteActions(this);
    speechController_ = new SpeechRecognitionController(this);
    desktopActions_->setEditor(workspace_->editor());
    speechController_->setEditor(workspace_->editor());
    // Register this before QML bindings observe currentEditorChanged. New
    // delegates must attach their text documents to the backend for the same
    // editor rather than being cleared by a late backend switch.
    connect(workspace_, &NotesWorkspaceController::currentEditorChanged, this, [this] {
        platformBackend_->setEditor(workspace_->editor());
        desktopActions_->setEditor(workspace_->editor());
        speechController_->setEditor(workspace_->editor());
    });
    connect(platformBackend_, &EditorPlatformBackend::operationFailed, this, &NotesManagerWindow::operationFailed);
    connect(desktopActions_, &DesktopNoteActions::operationFailed, this, &NotesManagerWindow::operationFailed);
    connect(speechController_, &SpeechRecognitionController::operationFailed, this,
            &NotesManagerWindow::operationFailed);
    connect(workspace_, &NotesWorkspaceController::openStandaloneRequested, this,
            &NotesManagerWindow::openNoteRequested);
    connect(workspace_, &NotesWorkspaceController::storageSettingsRequested, this, [this](const QString &storageId) {
        const auto storage = NoteManager::instance()->storage(storageId);
        if (!storage)
            return;
        auto *controller = storage->createSettingsController(nullptr);
        if (!controller)
            return;
        QUrl component = storage->settingsComponent();
        if (component.isEmpty())
            component = QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml"));
        // Storage settings are independent top-level windows. Closing the
        // manager must not discard edits in an open settings window.
        auto *settings
            = new SettingsWindow(controller, component, storage->name() + QStringLiteral(": ") + tr("Settings"),
                                 this->parent());
        settings->show();
    });

    engine_ = new QQmlApplicationEngine(this);
    installLocalMediaImageProvider(engine_);
    installStorageIconImageProvider(engine_);
    installThemedIconImageProvider(engine_);
    installEditorCursorController(engine_->rootContext());
    engine_->rootContext()->setContextProperty(QStringLiteral("notesWorkspace"), workspace_);
    engine_->rootContext()->setContextProperty(QStringLiteral("notesBackup"), new BackupController(this));
    engine_->rootContext()->setContextProperty(QStringLiteral("notesManagerHost"), this);
    engine_->rootContext()->setContextProperty(QStringLiteral("desktopEditorPlatform"), platformBackend_);
    engine_->rootContext()->setContextProperty(QStringLiteral("desktopNoteActions"), desktopActions_);
    engine_->rootContext()->setContextProperty(QStringLiteral("desktopSpeech"), speechController_);
    engine_->rootContext()->setContextProperty(QStringLiteral("anykeepUpdates"), updates_);
    engine_->load(QUrl(QStringLiteral("qrc:/qml/NotesManagerWindow.qml")));

    if (!engine_->rootObjects().isEmpty())
        window_ = qobject_cast<QQuickWindow *>(engine_->rootObjects().constFirst());
    if (!window_)
        qWarning() << "Failed to create the QML note manager window";
    else {
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
        // ApplicationWindow padding was introduced in Qt 6.9. Keep the
        // desktop manager flush with the top edge on newer Qt versions
        // without making the shared QML fail to load on Qt 6.4.
        window_->setProperty("topPadding", 0.0);
#endif
        window_->installEventFilter(this);
        restoreWindowState();
    }

    platformBackend_->setDragSource(window_.data());
}

NotesManagerWindow::~NotesManagerWindow()
{
    if (!closeAccepted_) {
        saveWindowState();
        requestWorkspaceClose();
    }

    // workspace_, platformBackend_, and engine_ are QObject children of this
    // object. QObject child deletion order must not be allowed to destroy the
    // workspace while live QML bindings still reference its context property.
    // Tear down the engine (and therefore the root window/bindings) explicitly
    // before QObject starts deleting the remaining children.
    platformBackend_->setDragSource(nullptr);
    delete engine_;
    engine_ = nullptr;
    window_.clear();
}

void NotesManagerWindow::setSpeechRecognitionProvider(SpeechRecognitionProviderInterface *provider)
{
    speechController_->setProvider(provider);
}

bool NotesManagerWindow::isReady() const { return !window_.isNull(); }
bool NotesManagerWindow::isVisible() const { return window_ && window_->isVisible(); }
bool NotesManagerWindow::hasOpenNote() const { return workspace_ && workspace_->currentEditor(); }

QString NotesManagerWindow::currentStorageId() const { return workspace_ ? workspace_->currentStorageId() : QString(); }

QString NotesManagerWindow::currentNoteId() const { return workspace_ ? workspace_->currentNoteId() : QString(); }

QUuid NotesManagerWindow::currentDraftId() const
{
    return workspace_ && workspace_->editor() ? workspace_->editor()->draftId() : QUuid();
}

QRect NotesManagerWindow::windowGeometry() const { return window_ ? window_->geometry() : QRect(); }

void NotesManagerWindow::setWindowGeometry(const QRect &geometry)
{
    if (window_ && geometry.isValid())
        window_->setGeometry(WindowGeometryUtils::constrainToCurrentScreens(geometry, window_->minimumSize()));
}

bool NotesManagerWindow::openNote(const QString &storageId, const QString &noteId)
{
    return workspace_ && workspace_->openNote(storageId, noteId);
}

bool NotesManagerWindow::openNote(const Note &note, const QUuid &draftId)
{
    return workspace_ && workspace_->openNote(note, draftId);
}

bool NotesManagerWindow::checkpoint()
{
    flushEditorChanges();
    return !workspace_ || !workspace_->currentEditor() || workspace_->editor()->save();
}

void NotesManagerWindow::show()
{
    if (!window_ || closeAccepted_)
        return;

#ifdef Q_OS_WIN
    if (!window_->isVisible() && !initialRevealDone_ && !initialRevealPending_) {
        // Match standalone notes and reveal this native window only after its
        // first scene-graph frame has actually reached the swap chain.
        initialRevealPending_ = true;
        initialFrameTimer_.start();
        window_->setOpacity(0.0);
        connect(window_.data(), &QQuickWindow::frameSwapped, this, &NotesManagerWindow::revealAfterInitialFrame,
                Qt::SingleShotConnection);
        window_->show();
        window_->raise();
        window_->requestActivate();
        QTimer::singleShot(1000, this, &NotesManagerWindow::revealAfterInitialFrame);
        return;
    }
#endif
    window_->show();
    window_->raise();
    window_->requestActivate();
}

void NotesManagerWindow::revealAfterInitialFrame()
{
    if (!initialRevealPending_)
        return;

    initialRevealPending_ = false;
    initialRevealDone_    = true;
    qDebug() << "Note manager first frame ready in" << initialFrameTimer_.elapsed() << "ms";
    if (window_ && window_->isVisible())
        window_->setOpacity(1.0);
}

bool NotesManagerWindow::close()
{
    // The window's closing handler owns the backup veto and final editor
    // close. Do not release the editor before it has accepted the request,
    // and propagate the actual outcome to the application quit path.
    return closeAccepted_ || (window_ ? window_->close() : requestWorkspaceClose());
}

bool NotesManagerWindow::canCloseWorkspace()
{
    if (!workspace_->busy())
        return true;
    emit operationFailed(tr("Wait for the current note manager operation to finish before closing the window."));
    return false;
}

bool NotesManagerWindow::acceptClose()
{
    if (closeAccepted_)
        return true;
    // Closing the editor may start publication or folder/reorder follow-up.
    // Do not destroy the workspace while it still owns that work.
    if (workspace_->hasPendingCloseWork()) {
        emit operationFailed(tr("Wait for the current note manager operation to finish before closing the window."));
        return false;
    }
    saveWindowState();
    closeAccepted_ = true;
    emit closeAccepted();
    return true;
}

bool NotesManagerWindow::requestWorkspaceClose()
{
    if (!workspace_ || !workspace_->currentEditor())
        return true;
    if (window_) {
        QVariant result;
        if (QMetaObject::invokeMethod(window_.data(), "closeWorkspace", Q_RETURN_ARG(QVariant, result)))
            return result.toBool();
    }
    return workspace_->closeCurrentNote();
}

QUrl NotesManagerWindow::chooseBackupDirectory(bool destination)
{
    return QFileDialog::getExistingDirectoryUrl(
        nullptr, destination ? tr("Choose backup destination folder") : tr("Choose backup directory"),
        QUrl::fromLocalFile(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)),
        QFileDialog::ShowDirsOnly, { QStringLiteral("file") });
}

QUrl NotesManagerWindow::chooseBackupArchive()
{
    return QFileDialog::getOpenFileUrl(
        nullptr, tr("Choose backup archive"),
        QUrl::fromLocalFile(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)),
        tr("Backup archives (*.zip *.akbackup);;All files (*)"), nullptr, {}, { QStringLiteral("file") });
}

void NotesManagerWindow::flushEditorChanges()
{
    if (window_)
        QMetaObject::invokeMethod(window_.data(), "flushEditorChanges");
}

int NotesManagerWindow::insertionRowAt(const QPointF &position) const
{
    if (!window_)
        return -1;
    QVariant result;
    if (!QMetaObject::invokeMethod(window_.data(), "insertionRowAtPoint", Q_RETURN_ARG(QVariant, result),
                                   Q_ARG(QVariant, position.x()), Q_ARG(QVariant, position.y()))) {
        return -1;
    }
    return result.toInt();
}

void NotesManagerWindow::restoreWindowState()
{
    if (!window_)
        return;

    QSettings settings;
    settings.beginGroup(QStringLiteral("note-manager-window"));

    const int width  = settings.value(QStringLiteral("width"), window_->width()).toInt();
    const int height = settings.value(QStringLiteral("height"), window_->height()).toInt();
    window_->resize(qMax(width, window_->minimumWidth()), qMax(height, window_->minimumHeight()));

    if (settings.contains(QStringLiteral("x")) && settings.contains(QStringLiteral("y"))) {
        window_->setPosition(settings.value(QStringLiteral("x")).toInt(), settings.value(QStringLiteral("y")).toInt());
    }

    if (settings.contains(QStringLiteral("navigationWidth"))) {
        window_->setProperty("navigationWidth", settings.value(QStringLiteral("navigationWidth")).toReal());
    }
    if (settings.contains(QStringLiteral("viewMode"))) {
        const int mode = settings.value(QStringLiteral("viewMode")).toInt();
        if (mode >= 0 && mode <= 2)
            window_->setProperty("viewMode", mode);
    }
    window_->setProperty("collapsedStorageIds", settings.value(QStringLiteral("collapsedStorageIds")).toStringList());
}

void NotesManagerWindow::saveWindowState() const
{
    if (!window_)
        return;

    QSettings settings;
    settings.beginGroup(QStringLiteral("note-manager-window"));
    settings.setValue(QStringLiteral("width"), window_->width());
    settings.setValue(QStringLiteral("height"), window_->height());
    settings.setValue(QStringLiteral("x"), window_->x());
    settings.setValue(QStringLiteral("y"), window_->y());
    settings.setValue(QStringLiteral("navigationWidth"), window_->property("navigationWidth"));
    settings.setValue(QStringLiteral("viewMode"), window_->property("viewMode"));
    auto collapsed = window_->property("collapsedStorageIds");
    if (collapsed.metaType() == QMetaType::fromType<QJSValue>())
        collapsed = collapsed.value<QJSValue>().toVariant();
    settings.setValue(QStringLiteral("collapsedStorageIds"), collapsed.toStringList());
}

bool NotesManagerWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != window_.data())
        return QObject::eventFilter(watched, event);

    if (event->type() == QEvent::DragEnter) {
        auto *dragEvent    = static_cast<QDragEnterEvent *>(event);
        fileDragAccepted_  = platformBackend_->canAcceptFileMimeData(dragEvent->mimeData());
        imageDragAccepted_ = !fileDragAccepted_ && platformBackend_->canAcceptImageMimeData(dragEvent->mimeData());
        if (fileDragAccepted_ || imageDragAccepted_) {
            dragEvent->setDropAction(Qt::CopyAction);
            dragEvent->accept();
            return true;
        }
    } else if (event->type() == QEvent::DragMove && (fileDragAccepted_ || imageDragAccepted_)) {
        auto *dragEvent = static_cast<QDragMoveEvent *>(event);
        if (insertionRowAt(dragEvent->position()) >= 0) {
            dragEvent->setDropAction(Qt::CopyAction);
            dragEvent->accept();
        } else {
            dragEvent->ignore();
        }
        return true;
    } else if (event->type() == QEvent::Close) {
        // Store/MSIX deployment closes active desktop windows before replacing
        // the package. A normal note-manager close should checkpoint too, and
        // this makes Store-driven updates safe even when they were initiated
        // outside AnyKeep's own UpdateController.
        if (!checkpoint()) {
            event->ignore();
            if (workspace_ && workspace_->currentEditor())
                emit operationFailed(workspace_->editor()->errorString());
            return true;
        }
    } else if (event->type() == QEvent::Hide && !closeAccepted_) {
        // A hidden manager is no longer considered an actively edited note by
        // the automatic-update policy, so checkpoint it before it becomes a
        // tray-only session.
        if (!checkpoint() && workspace_ && workspace_->currentEditor())
            emit operationFailed(workspace_->editor()->errorString());
        saveWindowState();
    } else if (event->type() == QEvent::DragLeave) {
        fileDragAccepted_  = false;
        imageDragAccepted_ = false;
    } else if (event->type() == QEvent::Drop && (fileDragAccepted_ || imageDragAccepted_)) {
        auto *dropEvent    = static_cast<QDropEvent *>(event);
        const bool fileDrop = fileDragAccepted_;
        fileDragAccepted_   = false;
        imageDragAccepted_  = false;
        flushEditorChanges();
        const int row = insertionRowAt(dropEvent->position());
        if (row >= 0 && (fileDrop ? platformBackend_->insertFileMimeData(dropEvent->mimeData(), row)
                                  : platformBackend_->insertImageMimeData(dropEvent->mimeData(), row))) {
            dropEvent->setDropAction(Qt::CopyAction);
            dropEvent->accept();
        } else {
            dropEvent->ignore();
        }
        return true;
    }
    return QObject::eventFilter(watched, event);
}

} // namespace AnyKeep
