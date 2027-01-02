#include "mobileapplication.h"

#include "androidplatformservices.h"
#include "backupcontroller.h"
#include "backupstaging.h"
#include "corestorageregistry.h"
#include "dialogservice.h"
#include "draftmanager.h"
#include "foldercatalogmanager.h"
#include "localdatakeystore.h"
#include "localmediastore.h"
#include "mediachunkscheduler.h"
#include "mediagarbagecollector.h"
#include "mediaplaybackcontroller.h"
#include "mobilebundledplugins.h"
#include "mobileeditorplatformbackend.h"
#include "mobilemediaimporter.h"
#include "noteblockmodel.h"
#include "noteeditor.h"
#include "notemanager.h"
#include "notesmodel.h"
#include "notesworkspacecontroller.h"
#include "notetitleresolver.h"
#include "pluginhost.h"
#include "settingscontroller.h"
#include "speechrecognitioncontroller.h"
#include "speechrecognitionprovider.h"

#include <QGuiApplication>
#include <QLocale>
#include <QLoggingCategory>
#include <QPalette>
#include <QStyleHints>
#if (defined(Q_OS_ANDROID) || defined(Q_OS_IOS)) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QPermissions>
#endif
#include <QRegularExpression>
#include <QSettings>
#include <QUrlQuery>
#include <QVariantMap>

#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#endif

#include <algorithm>
#include <utility>

namespace AnyKeep {

Q_LOGGING_CATEGORY(logMobilePersistence, "anykeep.persistence.mobile")

namespace {
#ifdef Q_OS_ANDROID
    void applyAndroidNavigationBar(const QColor &background, bool darkBackground)
    {
        const jint color     = jint(background.rgba());
        const bool darkIcons = !darkBackground;
        QNativeInterface::QAndroidApplication::runOnAndroidMainThread([color, darkIcons] {
            const QJniObject activity = QNativeInterface::QAndroidApplication::context();
            if (!activity.isValid())
                return;
            const QJniObject window = activity.callObjectMethod("getWindow", "()Landroid/view/Window;");
            if (!window.isValid())
                return;

            window.callMethod<void>("setNavigationBarColor", "(I)V", color);
            const int sdk = QNativeInterface::QAndroidApplication::sdkVersion();
            if (sdk >= 28)
                window.callMethod<void>("setNavigationBarDividerColor", "(I)V", color);
            if (sdk >= 29)
                window.callMethod<void>("setNavigationBarContrastEnforced", "(Z)V", jboolean(false));

            constexpr jint LightNavigationBars = 0x10;
            if (sdk >= 30) {
                const QJniObject controller
                    = window.callObjectMethod("getInsetsController", "()Landroid/view/WindowInsetsController;");
                if (controller.isValid())
                    controller.callMethod<void>("setSystemBarsAppearance", "(II)V", darkIcons ? LightNavigationBars : 0,
                                                LightNavigationBars);
            } else {
                const QJniObject decor = window.callObjectMethod("getDecorView", "()Landroid/view/View;");
                if (decor.isValid()) {
                    jint flags = decor.callMethod<jint>("getSystemUiVisibility", "()I");
                    flags      = darkIcons ? flags | LightNavigationBars : flags & ~LightNavigationBars;
                    decor.callMethod<void>("setSystemUiVisibility", "(I)V", flags);
                }
            }
        });
    }
#endif

    const char *applicationStateName(Qt::ApplicationState state)
    {
        switch (state) {
        case Qt::ApplicationSuspended:
            return "suspended";
        case Qt::ApplicationHidden:
            return "hidden";
        case Qt::ApplicationInactive:
            return "inactive";
        case Qt::ApplicationActive:
            return "active";
        }
        return "unknown";
    }
} // namespace

MobileApplication::MobileApplication(QObject *parent) :
    QObject(parent), platformServices_(new AndroidPlatformServices(this)), dialogs_(new DialogService(this)),
    bundledPlugins_(this), plugins_(&bundledPlugins_, this), storages_(this)
{
    BackupStaging::profilePath();
    systemPalette_ = QGuiApplication::palette();
    qCInfo(logMobilePersistence) << "Mobile persistence diagnostics started: pid="
                                 << QCoreApplication::applicationPid();
    // Keep the same folder/recycle projection invariant as the desktop app.
    // NotesWorkspaceController consults FolderCatalogManager for RecycledRole,
    // so constructing the workspace against an uninitialized catalog makes
    // recycled notes look like ordinary notes (most visibly in Recent).
    auto   *folderCatalog = FolderCatalogManager::instance();
    QString folderCatalogError;
    if (!folderCatalog->initialize(&folderCatalogError))
        qCWarning(logMobilePersistence) << "Folder catalog recovery is required:" << folderCatalogError;
    folderCatalog->observeNoteManager(NoteManager::instance());

    workspace_             = new NotesWorkspaceController(this);
    speechController_      = new SpeechRecognitionController(this);
    mediaImporter_          = new MobileMediaImporter(dialogs_, this);
    editorPlatformBackend_ = new MobileEditorPlatformBackend(platformServices_, mediaImporter_, this);
    connect(mediaImporter_, &MobileMediaImporter::changed, this, [this] {
        emit shareBusyChanged();
        if (!mediaImporter_->busy()) {
            QMetaObject::invokeMethod(this, [this] {
                emit externalOperationFinished();
                if (platformServices_->hasPendingShare())
                    emit shareRequestAvailable();
            }, Qt::QueuedConnection);
        }
    });
    pluginHost_            = new PluginHost(this);
    bundledPlugins_.setHost(pluginHost_);
    pluginHost_->attachSpellCheck(editorPlatformBackend_);
    connect(pluginHost_, &PluginHost::rehightlight_requested, editorPlatformBackend_,
            &EditorPlatformBackend::rehighlight);
    connect(pluginHost_, &PluginHost::spellCheckProviderConflict, this,
            [this](const QString &active, const QString &ignored) {
                emit operationFailed(tr("Spell checker %1 is already active; %2 was ignored.").arg(active, ignored));
            });
    editorPlatformBackend_->setEditor(workspace_->editor());
    connect(workspace_, &NotesWorkspaceController::loadingChanged, this, [this] {
        // The workspace completes opens asynchronously. Share uses the
        // operation-specific completion; this only wakes a queued request.
        if (!workspace_->loading() && platformServices_->hasPendingShare())
            QMetaObject::invokeMethod(this, [this] { emit shareRequestAvailable(); }, Qt::QueuedConnection);
    });
    connect(workspace_, &NotesWorkspaceController::currentEditorChanged, this, [this] {
        editorPlatformBackend_->setEditor(workspace_->editor());
        speechController_->setEditor(workspace_->editor());
        const auto *editor = workspace_->editor();
        disconnect(playbackStateConnection_);
        if (editor) {
            playbackStateConnection_
                = connect(qobject_cast<MediaPlaybackController *>(editor->mediaPlayback()),
                          &MediaPlaybackController::stateChanged, this, &MobileApplication::updateVideoScreenOn);
        }
        updateVideoScreenOn();
        qCInfo(logMobilePersistence) << "Current mobile editor changed: present=" << bool(editor)
                                     << "storage=" << (editor ? editor->storageId() : QString())
                                     << "noteIdPresent=" << (editor ? !editor->noteId().isEmpty() : false)
                                     << "draft=" << (editor ? editor->draftIdString() : QString());
        emit currentNoteEditorChanged();
        emit voiceInputStateChanged();
        scheduleBackgroundActivityUpdate();
    });
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        const auto *editor = workspace_->editor();
        if (editor && (state == Qt::ApplicationHidden || state == Qt::ApplicationSuspended))
            qobject_cast<MediaPlaybackController *>(editor->mediaPlayback())->suspend();
        updateVideoScreenOn();
        // Resume before Main.qml handles the activation and starts opening a
        // note/share. Drain after the QML close path has committed its IME.
        if (state == Qt::ApplicationActive)
            updateBackgroundActivity();
        else
            scheduleBackgroundActivityUpdate();
        qCInfo(logMobilePersistence) << "Android application state changed:" << applicationStateName(state)
                                     << "editor=" << bool(editor)
                                     << "storage=" << (editor ? editor->storageId() : QString())
                                     << "noteIdPresent=" << (editor ? !editor->noteId().isEmpty() : false)
                                     << "draft=" << (editor ? editor->draftIdString() : QString())
                                     << "dirty=" << (editor ? editor->isDirty() : false);
    });
    connect(editorPlatformBackend_, &EditorPlatformBackend::operationFailed, this, &MobileApplication::operationFailed);
    connect(platformServices_, &AndroidPlatformServices::speechRecognized, speechController_,
            &SpeechRecognitionController::processDictation);
    connect(speechController_, &SpeechRecognitionController::recognizedText, this, &MobileApplication::speechRecognized);
    connect(platformServices_, &AndroidPlatformServices::operationFailed, this, &MobileApplication::operationFailed);
    connect(platformServices_, &AndroidPlatformServices::backupDocumentSelected, this,
            &MobileApplication::backupDocumentSelected);
    connect(platformServices_, &AndroidPlatformServices::shareIntentAvailable, this,
            &MobileApplication::shareRequestAvailable);
    connect(platformServices_, &AndroidPlatformServices::externalActivityFinished, this, [this] {
        emit externalOperationFinished();
        if (platformServices_->hasPendingShare())
            emit shareRequestAvailable();
    });
    connect(platformServices_, &AndroidPlatformServices::exportCompleted, this,
            [this]() { emit operationCompleted(tr("Note exported.")); });
    connect(speechController_, &SpeechRecognitionController::stateChanged, this,
            &MobileApplication::voiceInputStateChanged);
    connect(speechController_, &SpeechRecognitionController::stateChanged, this,
            &MobileApplication::scheduleBackgroundActivityUpdate);
    connect(speechController_, &SpeechRecognitionController::operationFailed, this,
            &MobileApplication::operationFailed);

    QSettings settings;
    askBeforeDelete_      = settings.value(QStringLiteral("ui.ask-on-delete"), true).toBool();
    notesPerPage_         = settings.value(QStringLiteral("mobile.notes-per-page"), 30).toInt();
    androidSpeechEnabled_ = settings.value(QStringLiteral("mobile.android-speech-enabled"), false).toBool();
    microphoneMode_       = VoiceInputMode(
        qBound(int(AndroidSpeech), settings.value(QStringLiteral("mobile.microphone-mode"), int(AndroidSpeech)).toInt(),
               int(AudioRecording)));
    workspace_->sourceModel()->setPageSize(notesPerPage_);
    editorFontSize_ = settings.value(QStringLiteral("mobile.editor-font-size"), 16.0).toReal();
    colorScheme_    = qBound(0, settings.value(QStringLiteral("mobile.color-scheme"), 0).toInt(), 2);
    applyColorScheme();
    connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (colorScheme_ == 0) {
            applyColorScheme();
            emit colorSchemeChanged();
        }
    });

    if (androidSpeechEnabled_ && !androidSpeechAvailable()) {
        androidSpeechEnabled_ = false;
        settings.setValue(QStringLiteral("mobile.android-speech-enabled"), false);
    }

    auto *drafts = DraftManager::instance();
    connect(drafts, &DraftManager::draftsChanged, this, &MobileApplication::recoverableDraftsChanged);
    connect(drafts, &DraftManager::publishingIdle, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    connect(drafts, &DraftManager::draftsChanged, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    connect(workspace_, &NotesWorkspaceController::busyChanged, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    connect(this, &MobileApplication::externalOperationFinished, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    connect(this, &MobileApplication::sharePendingChanged, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    connect(this, &MobileApplication::shareBusyChanged, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    if (!drafts->initialize(&initializationError_))
        qWarning() << "Failed to initialize encrypted draft store:" << initializationError_;

    // Storage readiness is not permission to restore an editor. In
    // particular, a cold Android share must reach the target picker first.
    connect(dialogs_, &DialogService::completed, this, [this](quint64 request, bool accepted) {
        if (!recoveryRequestId_ || request != recoveryRequestId_)
            return;
        recoveryRequestId_ = 0;
        const auto draftId = std::exchange(recoveryDraftId_, QUuid {});
        if (sharePending_ || platformServices_->hasPendingShare())
            return; // Recovery is still available for later.
        recoveryOffered_ = true;
        if (accepted && !workspace_->editor())
            openDraft(draftId.toString(QUuid::WithoutBraces));
    });
    registerCoreStorages();

    registerMobileBundledPlugins(bundledPlugins_);
    connect(&bundledPlugins_, &BundledPluginRegistry::pluginsReset, this, &MobileApplication::refreshSpeechProvider);
    connect(&bundledPlugins_, &BundledPluginRegistry::pluginChanged, this,
            [this](const QString &) { refreshSpeechProvider(); });
    bundledPlugins_.initializeEnabledPlugins();
    speechController_->setEditor(workspace_->editor());
    refreshSpeechProvider();

    // A restored Android backup may contain a draft encrypted with a key
    // that AndroidKeyStore no longer holds. PTF remains the source of truth:
    // allow editing with a fresh local key and warn only about potentially
    // unsaved previous changes, never about implementation details.
    if (LocalDataKeyStore::takeInaccessiblePreviousContentNotice()) {
        dialogs_->inform(tr("Previous local changes unavailable"),
                         tr("Some unsaved edits or local attachments could not be restored. "
                            "Your saved notes are still available for editing."));
    }
    MediaGarbageCollector::instance()->start();
}

QAbstractItemModel *MobileApplication::notesModel() { return workspace_->recentNotesModel(); }
QAbstractItemModel *MobileApplication::pluginsModel() { return &plugins_; }
QAbstractItemModel *MobileApplication::storagesModel() { return &storages_; }
QObject            *MobileApplication::currentNoteEditor() const { return workspace_->currentEditor(); }
QObject            *MobileApplication::editorPlatformBackend() const { return editorPlatformBackend_; }
QObject            *MobileApplication::speechController() const { return speechController_; }
QObject            *MobileApplication::workspace() { return workspace_; }
QObject            *MobileApplication::dialogs() const { return dialogs_; }
QObject            *MobileApplication::mediaCleanup() const { return MediaGarbageCollector::instance(); }
QObject            *MobileApplication::mediaScheduler() const { return MediaChunkScheduler::instance(); }

bool  MobileApplication::askBeforeDelete() const { return askBeforeDelete_; }
int   MobileApplication::notesPerPage() const { return notesPerPage_; }
qreal MobileApplication::editorFontSize() const { return editorFontSize_; }
int   MobileApplication::colorScheme() const { return colorScheme_; }
bool  MobileApplication::darkColorScheme() const
{
    if (colorScheme_ == 2)
        return true;
    if (colorScheme_ == 1)
        return false;
    const auto scheme = QGuiApplication::styleHints()->colorScheme();
    return scheme == Qt::ColorScheme::Dark
        || (scheme == Qt::ColorScheme::Unknown && systemPalette_.color(QPalette::Window).lightness() < 128);
}
bool MobileApplication::androidSpeechEnabled() const { return androidSpeechEnabled_; }
bool MobileApplication::androidSpeechAvailable() const { return platformServices_->speechRecognitionAvailable(); }
bool MobileApplication::audioRecordingAvailable() const
{
    const auto *editor = workspace_ ? workspace_->editor() : nullptr;
    return editor && speechController_ && speechController_->audioRecordingAvailable();
}
MobileApplication::VoiceInputMode MobileApplication::effectiveVoiceInputMode() const
{
    const bool speech = onDeviceSpeech_ ? speechController_->speechAvailable()
                                        : androidSpeechEnabled_ && androidSpeechAvailable();
    const bool audio  = audioRecordingAvailable();
    if (microphoneMode_ == AudioRecording && audio)
        return AudioRecording;
    if (microphoneMode_ == AndroidSpeech && speech)
        return AndroidSpeech;
    return audio ? AudioRecording : AndroidSpeech;
}
bool MobileApplication::microphoneAvailable() const
{
    if (effectiveVoiceInputMode() == AudioRecording)
        return audioRecordingAvailable();
    return onDeviceSpeech_ ? speechController_->speechAvailable() : androidSpeechEnabled_ && androidSpeechAvailable();
}
bool MobileApplication::microphoneBusy() const
{
    return speechController_ && speechController_->busy() && speechController_->transcribingAudioRow() < 0;
}
bool MobileApplication::microphoneRecording() const { return speechController_ && speechController_->recording(); }
bool MobileApplication::microphoneModeSwitchVisible() const
{
    return audioRecordingAvailable() && (onDeviceSpeech_ ? speechController_->speechAvailable()
                                                          : androidSpeechEnabled_ && androidSpeechAvailable());
}
MobileApplication::VoiceInputMode MobileApplication::microphoneMode() const { return effectiveVoiceInputMode(); }
bool MobileApplication::homeScreenShortcutAvailable() const { return platformServices_->homeScreenShortcutAvailable(); }

QVariantList MobileApplication::sharePendingFiles() const
{
    QVariantList result;
    result.reserve(pendingSharedFiles_.size());
    for (const auto &file : pendingSharedFiles_) {
        result.append(QVariantMap { { QStringLiteral("name"), file.name },
                                    { QStringLiteral("mediaType"), file.mediaType },
                                    { QStringLiteral("size"), file.size } });
    }
    return result;
}

QVariantList MobileApplication::recoverableDrafts() const
{
    auto records = DraftManager::instance()->recoverableDrafts();
    std::sort(records.begin(), records.end(),
              [](const DraftRecord &left, const DraftRecord &right) { return left.updatedAt > right.updatedAt; });

    QVariantList result;
    result.reserve(records.size());
    for (const auto &record : records) {
        QString preview = record.body.simplified();
        if (preview.size() > 180)
            preview = preview.left(177) + QStringLiteral("...");

        QString storageName = tr("Unassigned");
        if (!record.storageId.isEmpty()) {
            const auto storage = NoteManager::instance()->storage(record.storageId);
            storageName        = storage ? storage->name() : record.storageId;
        }

        QString displayTitle = NoteTitleResolver::displayTitle(record.title, record.body, record.format);
        if (displayTitle.isEmpty())
            displayTitle = tr("Untitled note");
        result.append(QVariantMap {
            { QStringLiteral("draftId"), record.id.toString(QUuid::WithoutBraces) },
            { QStringLiteral("title"), displayTitle },
            { QStringLiteral("preview"), preview },
            { QStringLiteral("storageName"), storageName },
            { QStringLiteral("updated"), QLocale().toString(record.updatedAt.toLocalTime(), QLocale::ShortFormat) },
            { QStringLiteral("lastError"), record.lastError },
        });
    }
    return result;
}

void MobileApplication::performLongPressHaptic()
{
    platformServices_->performLongPressHaptic();
}

bool MobileApplication::createNote()
{
    qCInfo(logMobilePersistence) << "Mobile create-note requested";
    if (!DraftManager::instance()->isReady()) {
        qWarning() << "Cannot create note; draft store is unavailable:" << initializationError_;
        return false;
    }
    const bool created = workspace_->createNote();
    qCInfo(logMobilePersistence) << "Mobile create-note result:" << created;
    return created;
}

void MobileApplication::offerRecovery()
{
    if (recoveryOffered_ || recoveryRequestId_ || sharePending_ || platformServices_->hasPendingShare()
        || workspace_->editor() || workspace_->loading() || qGuiApp->applicationState() != Qt::ApplicationActive
        || !DraftManager::instance()->isReady())
        return;
    const auto drafts = DraftManager::instance()->recoverableDrafts();
    if (drafts.isEmpty())
        return;
    const auto latest = std::max_element(drafts.cbegin(), drafts.cend(), [](const DraftRecord &a, const DraftRecord &b) {
        return a.updatedAt < b.updatedAt;
    });
    recoveryDraftId_ = latest->id;
    // These Editing records have no live editor. They may contain a partially
    // entered routing tag or unfinished text, so do not make them Ready here.
    recoveryRequestId_ = dialogs_->confirm(tr("Unfinished note"),
        tr("A note from a previous interrupted editing session has not been published. "
           "Open it to review your changes, or leave it in Drafts for later."),
        tr("Open for editing"), tr("Later"));
}

bool MobileApplication::openDraft(const QString &draftId)
{
    if (sharePending_ || workspace_->editor()) {
        emit operationFailed(tr("Close the current note before opening another draft."));
        return false;
    }
    if (!workspace_->openNote(DraftManager::draftsStorageId(), draftId)) {
        emit operationFailed(workspace_->errorString());
        return false;
    }
    return true;
}

void MobileApplication::scheduleBackgroundActivityUpdate()
{
#ifdef Q_OS_ANDROID
    if (backgroundUpdateQueued_)
        return;
    backgroundUpdateQueued_ = true;
    QMetaObject::invokeMethod(this, [this] {
        backgroundUpdateQueued_ = false;
        updateBackgroundActivity();
    }, Qt::QueuedConnection);
#endif
}

void MobileApplication::updateBackgroundActivity()
{
#ifdef Q_OS_ANDROID
    const auto state = qGuiApp->applicationState();
    auto *drafts = DraftManager::instance();
    if (state == Qt::ApplicationActive) {
        if (std::exchange(backgroundSuspended_, false)) {
            qCInfo(logMobilePersistence) << "Resuming foreground storage activity";
            NoteManager::instance()->setBackgroundSuspended(false);
            MediaGarbageCollector::instance()->setBackgroundSuspended(false);
            drafts->resumePublication();
        }
        return;
    }
    if (backgroundSuspended_
        || (state == Qt::ApplicationInactive && !platformServices_->screenLocked()))
        return;
    // App-owned activities and explicit user operations are not idle.
    if (platformServices_->externalActivityPending() || mediaImporter_->busy()
        || shareBusy_ || workspace_->busy() || (backupController_ && backupController_->busy())
        || (speechController_ && speechController_->busy())
        || (workspace_->editor() && !platformServices_->screenLocked()))
        return;
    // Never disconnect while a durable publication is still being applied.
    // A retryable failure is retained on disk and retried on foreground.
    if (!drafts->suspendPublicationWhenIdle())
        return;
    backgroundSuspended_ = true;
    qCInfo(logMobilePersistence) << "Publication drain idle; suspending background storage activity";
    MediaGarbageCollector::instance()->setBackgroundSuspended(true);
    NoteManager::instance()->setBackgroundSuspended(true);
#endif
}

bool MobileApplication::shouldCloseEditorOnBackground() const
{
    // An Android activity opened by AnyKeep (picker, camera, speech, export)
    // is part of the editor session, not a semantic close. Likewise preserve
    // an in-flight Share/import until its operation completes.
    if (sharePending_ || mediaImporter_->busy() || platformServices_->externalActivityPending()
        || workspace_->loading())
        return false;
    const auto state = qGuiApp->applicationState();
    return state == Qt::ApplicationHidden || state == Qt::ApplicationSuspended
        || (state == Qt::ApplicationInactive && platformServices_->screenLocked());
}

bool MobileApplication::shouldCloseEditorAfterOperation() const
{
    // The picker can report its result just before Qt becomes Active again.
    // Do not treat that transient hidden state as a user closing the editor.
    return qGuiApp->applicationState() != Qt::ApplicationActive && platformServices_->screenLocked()
        && shouldCloseEditorOnBackground();
}

bool MobileApplication::discardDraft(const QString &draftId)
{
    const QUuid id(draftId);
    if (id.isNull()) {
        emit operationFailed(tr("The draft identifier is invalid."));
        return false;
    }
    const auto error = DraftManager::instance()->discard(id);
    if (error) {
        emit operationFailed(error.message);
        return false;
    }
    return true;
}

QObject *MobileApplication::backupController()
{
    if (!backupController_) {
        backupController_ = new BackupController(this);
        connect(backupController_, &BackupController::stateChanged, this, &MobileApplication::scheduleBackgroundActivityUpdate);
    }
    return backupController_;
}

bool MobileApplication::requestBackupDocument(const QString &name, bool directory, bool write)
{
    if (platformServices_->requestBackupDocument(name, directory, write))
        return true;
    emit operationFailed(tr("Could not open the system backup document picker."));
    return false;
}

bool MobileApplication::saveCurrentNote()
{
    const auto *editor = workspace_->editor();
    qCInfo(logMobilePersistence) << "Mobile checkpoint requested: editor=" << bool(editor)
                                 << "storage=" << (editor ? editor->storageId() : QString())
                                 << "noteIdPresent=" << (editor ? !editor->noteId().isEmpty() : false)
                                 << "draft=" << (editor ? editor->draftIdString() : QString())
                                 << "dirty=" << (editor ? editor->isDirty() : false);
    const bool saved = workspace_->saveCurrentNote();
    qCInfo(logMobilePersistence) << "Mobile checkpoint result:" << saved;
    return saved;
}

bool MobileApplication::closeCurrentNote()
{
    const auto *editor = workspace_->editor();
    qCInfo(logMobilePersistence) << "Mobile close-note requested: editor=" << bool(editor)
                                 << "storage=" << (editor ? editor->storageId() : QString())
                                 << "noteIdPresent=" << (editor ? !editor->noteId().isEmpty() : false)
                                 << "draft=" << (editor ? editor->draftIdString() : QString())
                                 << "dirty=" << (editor ? editor->isDirty() : false);
    if (editor && workspace_->loading())
        workspace_->cancelPendingOpen();
    const bool closed = workspace_->closeCurrentNote();
    qCInfo(logMobilePersistence) << "Mobile close-note result:" << closed;
    return closed;
}

QString MobileApplication::currentNoteTitle() const
{
    auto title = workspace_->currentTitle().trimmed();
    return title.isEmpty() ? tr("AnyKeep note") : title;
}

QString MobileApplication::currentNoteFileName(const QString &suffix) const
{
    auto name = currentNoteTitle();
    name.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]")), QStringLiteral("_"));
    name = name.trimmed().left(96);
    if (name.isEmpty())
        name = QStringLiteral("anykeep-note");
    return name + suffix;
}

bool MobileApplication::shareCurrentNote()
{
    const auto *editor = workspace_->editor();
    if (!editor)
        return false;
    if (!platformServices_->shareText(currentNoteTitle(), editor->text())) {
        emit operationFailed(tr("No application is available for sharing this note."));
        return false;
    }
    return true;
}

bool MobileApplication::exportCurrentNote()
{
    const auto *editor = workspace_->editor();
    if (!editor)
        return false;
    const bool markdown = editor->isMarkdown();
    if (!platformServices_->exportData(currentNoteFileName(markdown ? QStringLiteral(".md") : QStringLiteral(".txt")),
                                       QStringLiteral("text/plain"), editor->text().toUtf8())) {
        emit operationFailed(tr("Could not open the system document exporter."));
        return false;
    }
    return true;
}

void MobileApplication::applyAndroidSpeechEnabled(bool enabled)
{
    if (androidSpeechEnabled_ == enabled)
        return;
    androidSpeechEnabled_ = enabled;
    QSettings().setValue(QStringLiteral("mobile.android-speech-enabled"), enabled);
    emit androidSpeechEnabledChanged();
    emit voiceInputStateChanged();
}

void MobileApplication::setAndroidSpeechEnabled(bool value)
{
    if (!value) {
        applyAndroidSpeechEnabled(false);
        return;
    }
    if (!androidSpeechAvailable()) {
        applyAndroidSpeechEnabled(false);
        emit operationFailed(tr("Android speech recognition is not available on this device."));
        return;
    }

#ifdef Q_OS_ANDROID
    QMicrophonePermission permission;
    switch (qApp->checkPermission(permission)) {
    case Qt::PermissionStatus::Granted:
        applyAndroidSpeechEnabled(true);
        return;
    case Qt::PermissionStatus::Denied:
        applyAndroidSpeechEnabled(false);
        emit operationFailed(tr("Microphone permission is required for voice input."));
        return;
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(permission, this, [this](const QPermission &result) {
            if (result.status() == Qt::PermissionStatus::Granted) {
                applyAndroidSpeechEnabled(true);
            } else {
                applyAndroidSpeechEnabled(false);
                emit operationFailed(tr("Microphone permission is required for voice input."));
            }
        });
        return;
    }
#else
    applyAndroidSpeechEnabled(false);
#endif
}

void MobileApplication::setMicrophoneMode(VoiceInputMode mode)
{
    if (mode != AndroidSpeech && mode != AudioRecording)
        return;
    if (microphoneMode_ == mode)
        return;
    if (speechController_)
        speechController_->cancel();
    microphoneMode_ = mode;
    QSettings().setValue(QStringLiteral("mobile.microphone-mode"), int(mode));
    emit voiceInputStateChanged();
}

bool MobileApplication::requestVoiceInput(int insertionRow)
{
    if (microphoneBusy())
        return false;
    const bool dictate = effectiveVoiceInputMode() == AndroidSpeech;
    if (dictate && !onDeviceSpeech_)
        return requestSpeechRecognition();
    if (!speechController_)
        return false;
    speechController_->setMode(dictate ? SpeechRecognitionController::SpeechToText
                                        : SpeechRecognitionController::AudioRecording);
    if (speechController_->recording()) {
        speechController_->finish();
        return true;
    }

    NoteEditor *expectedEditor = workspace_->editor();
#if defined(Q_OS_ANDROID) || (defined(Q_OS_IOS) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0))
    QMicrophonePermission permission;
    switch (qApp->checkPermission(permission)) {
    case Qt::PermissionStatus::Granted:
        return expectedEditor && speechController_->start(insertionRow);
    case Qt::PermissionStatus::Denied:
        emit operationFailed(tr("Microphone permission is required for audio recording."));
        return false;
    case Qt::PermissionStatus::Undetermined:
        qApp->requestPermission(
            permission, this,
            [this, expected = QPointer<NoteEditor>(expectedEditor), insertionRow, dictate](const QPermission &result) {
                if (!expected || expected != workspace_->editor() || (dictate && !onDeviceSpeech_))
                    return;
                if (result.status() == Qt::PermissionStatus::Granted)
                    speechController_->start(insertionRow);
                else
                    emit operationFailed(tr("Microphone permission is required for audio recording."));
            });
        return true;
    }
#else
    return expectedEditor && speechController_->start(insertionRow);
#endif
}

bool MobileApplication::requestSpeechRecognition()
{
    if (!androidSpeechEnabled_) {
        emit operationFailed(tr("Enable Android speech recognition in Settings first."));
        return false;
    }

#ifdef Q_OS_ANDROID
    QMicrophonePermission permission;
    if (qApp->checkPermission(permission) != Qt::PermissionStatus::Granted) {
        setAndroidSpeechEnabled(true);
        return false;
    }
#else
    return false;
#endif

    if (!platformServices_->requestSpeechRecognition(QLocale().name().replace(QLatin1Char('_'), QLatin1Char('-')))) {
        emit operationFailed(tr("Could not start Android speech recognition."));
        return false;
    }
    return true;
}

void MobileApplication::refreshSpeechProvider()
{
    SpeechRecognitionProviderInterface *selected = nullptr;
    onDeviceSpeech_ = false;
    for (const QString &pluginId : bundledPlugins_.pluginIds()) {
        QObject *instance = bundledPlugins_.instance(pluginId);
        auto    *provider = instance ? qobject_cast<SpeechRecognitionProviderInterface *>(instance) : nullptr;
        if (!provider || !provider->isSpeechRecognitionReady())
            continue;
        if (qobject_cast<OnDeviceSpeechInterface *>(instance)) {
            onDeviceSpeech_ = true;
            selected = provider;
            break;
        }
        if (!selected)
            selected = provider;
    }
    speechController_->setProvider(selected);
    QObject *punctuation = nullptr;
    for (const auto &id : bundledPlugins_.pluginIds()) {
        auto *instance = bundledPlugins_.instance(id);
        if (qobject_cast<PunctuationProviderInterface *>(instance)) {
            punctuation = instance;
            break;
        }
    }
    speechController_->setPunctuationProvider(punctuation);
}

bool MobileApplication::addCurrentNoteToHomeScreen()
{
    const auto *editor = workspace_->editor();
    if (!editor || editor->storageId().isEmpty() || editor->noteId().isEmpty()) {
        emit operationFailed(tr("Save the note before adding it to the Home screen."));
        return false;
    }
    if (!platformServices_->addHomeScreenShortcut(editor->storageId(), editor->noteId(), currentNoteTitle())) {
        emit operationFailed(tr("The launcher could not add this note to the Home screen."));
        return false;
    }
    return true;
}

bool MobileApplication::fileImportBusy() const
{
    return !sharePending_ && mediaImporter_->busy();
}

QString MobileApplication::fileImportProgress() const
{
    return fileImportBusy() ? mediaImporter_->progressText() : QString();
}

void MobileApplication::cancelFileImport()
{
    if (fileImportBusy())
        mediaImporter_->cancel();
}

bool MobileApplication::shareCanCancel() const
{
    return !shareBusy_ || mediaImporter_->busy();
}

QString MobileApplication::shareProgress() const
{
    return shareBusy_ ? mediaImporter_->progressText() : QString();
}

bool MobileApplication::canStartPendingShare() const
{
    return qGuiApp->applicationState() == Qt::ApplicationActive
        && !sharePending_ && !shareBusy_ && !mediaImporter_->busy() && !workspace_->loading()
        && !platformServices_->externalActivityPending() && platformServices_->hasPendingShare();
}

bool MobileApplication::processPendingShareIntent()
{
    if (!canStartPendingShare() || workspace_->editor())
        return false;
    if (recoveryRequestId_)
        dialogs_->cancel(recoveryRequestId_);
    // The shell has already closed/checkpointed the previous editor. Do not
    // dequeue another request until the current one is explicitly resolved.
    while (platformServices_->hasPendingShare()) {
        auto request = platformServices_->takePendingShare();
        if (!request.error.isEmpty()) {
            emit operationFailed(request.error);
            continue;
        }
        pendingSharedFiles_ = std::move(request.files);
        pendingSharedText_ = std::move(request.text);
        sharePending_ = true;
        shareImportsReady_ = pendingSharedFiles_.isEmpty();
        emit sharePendingChanged();
        return true;
    }
    return false;
}

bool MobileApplication::applyPendingShare(NoteEditor *editor, const QList<MediaReference> &imports,
                                          const QString &comment, bool newNote)
{
    if (!editor || (!imports.isEmpty() && !editor->canInsertAttachments())
        || std::any_of(imports.cbegin(), imports.cend(), [](const MediaReference &reference) {
            return !reference.isValid();
        }))
        return false;
    const QString trimmed = comment.trimmed();
    const int initialRow = editor->model()->rowCount();
    int row = initialRow;
    bool changedTitle = false;
    editor->beginHistoryTransaction(QStringLiteral("attach-shared-files"));
    if (newNote) {
        QString title;
        QString body;
        if (!trimmed.isEmpty()) {
            const int lineBreak = trimmed.indexOf(QLatin1Char('\n'));
            title               = (lineBreak < 0 ? trimmed : trimmed.left(lineBreak)).trimmed();
            body                = lineBreak < 0 ? QString() : trimmed.mid(lineBreak + 1).trimmed();
        } else if (!imports.isEmpty()) {
            title = imports.constFirst().originalName;
        }
        if (!title.isEmpty()) {
            editor->model()->setBlockText(0, title);
            changedTitle = true;
        }
        if (!body.isEmpty()) {
            editor->model()->insertTextBlock(row);
            editor->model()->setBlockText(row, body);
            ++row;
        }
    } else if (!trimmed.isEmpty()) {
        editor->model()->insertTextBlock(row);
        editor->model()->setBlockText(row, trimmed);
        ++row;
    }
    bool inserted = true;
    for (const auto &reference : imports) {
        if (!editor->insertAttachment(reference, row)) {
            inserted = false;
            break;
        }
        ++row;
    }
    editor->endHistoryTransaction();
    if (!inserted && (row != initialRow || changedTitle))
        editor->undo();
    return inserted;
}

bool MobileApplication::attachPendingShareToNewNote(const QString &comment)
{
    return startShareTarget({}, {}, comment, true);
}

bool MobileApplication::attachPendingShareToExistingNote(const QString &storageId, const QString &noteId,
                                                         const QString &comment)
{
    if (storageId.isEmpty() || noteId.isEmpty())
        return false;
    return startShareTarget(storageId, noteId, comment, false);
}

bool MobileApplication::startShareTarget(const QString &storageId, const QString &noteId, const QString &comment,
                                         bool newNote)
{
    if (shareBusy_ || !sharePending_ || shareCheckpointPending_ || mediaImporter_->busy())
        return false;
    setShareBusy(true);
    if (shareImportsReady_) {
        openShareTarget(storageId, noteId, comment, newNote);
        return true;
    }
    if (!mediaImporter_->start(pendingSharedFiles_,
            [this, storageId, noteId, comment, newNote](QList<MediaReference> imports, QString error, bool cancelled) {
        if (cancelled) {
            clearPendingShare();
            return;
        }
        if (!error.isEmpty() || imports.size() != pendingSharedFiles_.size()) {
            setShareBusy(false);
            emit operationFailed(error.isEmpty() ? tr("Could not import all shared files.") : error);
            return;
        }
        // Hold leases through selection/open/checkpoint failures. Retrying a
        // target never imports the same files or inserts the same blocks twice.
        pendingShareImports_ = std::move(imports);
        shareImportsReady_ = true;
        openShareTarget(storageId, noteId, comment, newNote);
    })) {
        setShareBusy(false);
        return false;
    }
    return true;
}

void MobileApplication::openShareTarget(const QString &storageId, const QString &noteId, const QString &comment,
                                        bool newNote)
{
    if (newNote)
        finishShareTarget(workspace_->createNote(), comment, true);
    else
        workspace_->openNote(storageId, noteId, [this, comment](bool opened) {
            finishShareTarget(opened, comment, false);
        });
}

void MobileApplication::finishShareTarget(bool opened, const QString &comment, bool newNote)
{
    if (!opened || !applyPendingShare(workspace_->editor(), pendingShareImports_, comment, newNote)) {
        setShareBusy(false);
        emit operationFailed(workspace_->errorString().isEmpty() ? tr("Could not attach the shared files.")
                                                                : workspace_->errorString());
        return;
    }
    shareCheckpointPending_ = true;
    retryShareCheckpoint();
}

bool MobileApplication::retryShareCheckpoint()
{
    if (!sharePending_ || !shareCheckpointPending_ || !workspace_->editor())
        return false;
    if (!workspace_->saveCurrentNote()) {
        setShareBusy(false);
        emit shareBusyChanged();
        emit operationFailed(workspace_->errorString().isEmpty() ? tr("Could not save the note.")
                                                                : workspace_->errorString());
        return false;
    }
    clearPendingShare();
    return true;
}

void MobileApplication::cancelPendingShare()
{
    if (shareBusy_) {
        if (mediaImporter_->busy())
            mediaImporter_->cancel();
        return;
    }
    // After insertion a failed checkpoint leaves the canonical editor dirty.
    // Explicitly continuing editing preserves those changes in that editor;
    // it does not pretend the import was saved or discard its media.
    clearPendingShare();
}

void MobileApplication::clearPendingShare()
{
    pendingSharedFiles_.clear();
    pendingSharedText_.clear();
    pendingShareImports_.clear();
    shareImportsReady_ = false;
    shareCheckpointPending_ = false;
    const bool wasPending = sharePending_;
    sharePending_ = false;
    setShareBusy(false);
    emit shareBusyChanged();
    if (wasPending)
        emit sharePendingChanged();
}

void MobileApplication::setShareBusy(bool busy)
{
    if (shareBusy_ == busy)
        return;
    shareBusy_ = busy;
    emit shareBusyChanged();
}

bool MobileApplication::processPendingLaunchIntent()
{
    if (sharePending_ || platformServices_->hasPendingShare())
        return false;
    const auto url = platformServices_->pendingLaunchUrl();
    if (!url.isValid() || url.scheme() != QStringLiteral("anykeep") || url.host() != QStringLiteral("note"))
        return false;
    const auto encoded = url.toString(QUrl::FullyEncoded);
    if (encoded == handledLaunchUrl_)
        return false;

    const QUrlQuery query(url);
    const auto      storageId = query.queryItemValue(QStringLiteral("storage"));
    const auto      noteId    = query.queryItemValue(QStringLiteral("id"));
    if (storageId.isEmpty() || noteId.isEmpty() || !workspace_->openNote(storageId, noteId))
        return false;
    handledLaunchUrl_ = encoded;
    return true;
}

bool MobileApplication::setPluginEnabled(int row, bool enabled) { return plugins_.setEnabled(row, enabled); }

bool MobileApplication::disableXmppStorage()
{
    return bundledPlugins_.setPluginLoadPolicy(QStringLiteral("xmpp_pubsub_storage"), PluginListSource::LP_Disabled);
}

bool MobileApplication::moveStorage(int sourceRow, int destinationRow)
{
    return storages_.moveStorage(sourceRow, destinationRow);
}

QUrl MobileApplication::pluginSettingsComponent(const QString &pluginId) const
{
    auto component = bundledPlugins_.settingsComponent(pluginId);
    return component.isEmpty() ? QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")) : component;
}

QObject *MobileApplication::createPluginSettingsController(const QString &pluginId, QObject *owner)
{
    return bundledPlugins_.createSettingsController(pluginId, owner ? owner : this);
}

QUrl MobileApplication::storageSettingsComponent(const QString &storageId) const
{
    const auto storage = NoteManager::instance()->storage(storageId);
    if (!storage)
        return {};
    const auto component = storage->settingsComponent();
    return component.isEmpty() ? QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")) : component;
}

QObject *MobileApplication::createStorageSettingsController(const QString &storageId, QObject *owner)
{
    const auto storage = NoteManager::instance()->storage(storageId);
    return storage ? storage->createSettingsController(owner ? owner : this) : nullptr;
}

void MobileApplication::setAskBeforeDelete(bool value)
{
    if (askBeforeDelete_ == value)
        return;
    askBeforeDelete_ = value;
    QSettings().setValue(QStringLiteral("ui.ask-on-delete"), value);
    emit askBeforeDeleteChanged();
}

void MobileApplication::setNotesPerPage(int value)
{
    value = qBound(10, value, 200);
    if (notesPerPage_ == value)
        return;
    notesPerPage_ = value;
    QSettings().setValue(QStringLiteral("mobile.notes-per-page"), value);
    workspace_->sourceModel()->setPageSize(value);
    emit notesPerPageChanged();
}

void MobileApplication::setEditorFontSize(qreal value)
{
    value = qBound(10.0, value, 36.0);
    if (qFuzzyCompare(editorFontSize_, value))
        return;
    editorFontSize_ = value;
    QSettings().setValue(QStringLiteral("mobile.editor-font-size"), value);
    emit editorFontSizeChanged();
}

void MobileApplication::setColorScheme(int value)
{
    value = qBound(0, value, 2);
    if (colorScheme_ == value)
        return;
    colorScheme_ = value;
    QSettings().setValue(QStringLiteral("mobile.color-scheme"), value);
    applyColorScheme();
    emit colorSchemeChanged();
}

void MobileApplication::applyColorScheme()
{
    const bool   dark = darkColorScheme();
    QPalette     palette;
    const QColor window   = dark ? QColor(QStringLiteral("#202124")) : QColor(QStringLiteral("#fafafa"));
    const QColor base     = dark ? QColor(QStringLiteral("#303030")) : QColor(Qt::white);
    const QColor text     = dark ? QColor(QStringLiteral("#f5f5f5")) : QColor(QStringLiteral("#202124"));
    const QColor muted    = dark ? QColor(QStringLiteral("#b8bec7")) : QColor(QStringLiteral("#667085"));
    const QColor border   = dark ? QColor(QStringLiteral("#555a63")) : QColor(QStringLiteral("#d0d5dd"));
    const QColor selected = dark ? QColor(QStringLiteral("#5f6368")) : QColor(QStringLiteral("#dfe3e8"));
    for (const auto group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled }) {
        palette.setColor(group, QPalette::Window, window);
        palette.setColor(group, QPalette::Base, base);
        palette.setColor(group, QPalette::AlternateBase, window);
        palette.setColor(group, QPalette::Button, window);
        palette.setColor(group, QPalette::Text, text);
        palette.setColor(group, QPalette::WindowText, text);
        palette.setColor(group, QPalette::ButtonText, text);
        palette.setColor(group, QPalette::PlaceholderText, muted);
        palette.setColor(group, QPalette::Mid, border);
        palette.setColor(group, QPalette::Highlight, selected);
        palette.setColor(group, QPalette::HighlightedText, text);
    }
    QGuiApplication::setPalette(palette);
#ifdef Q_OS_ANDROID
    applyAndroidNavigationBar(window, dark);
#endif
}

void MobileApplication::updateVideoScreenOn()
{
    const auto *editor   = workspace_->editor();
    const auto *playback = editor ? qobject_cast<MediaPlaybackController *>(editor->mediaPlayback()) : nullptr;
    bool        keepOn   = false;
    if (playback && playback->playing() && qGuiApp->applicationState() == Qt::ApplicationActive) {
        const auto media = editor->media();
        keepOn           = std::any_of(media.cbegin(), media.cend(), [playback](const MediaReference &reference) {
            return reference.uri() == playback->currentSourceUri()
                && reference.mediaType.startsWith(QLatin1String("video/"));
        });
    }
    platformServices_->setKeepScreenOn(keepOn);
}

} // namespace AnyKeep
