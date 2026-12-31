/*
AnyKeep - Simple note-taking application
Copyright (C) 2010 Sergei Ilinykh

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.

Contacts:
E-Mail: rion4ik@gmail.com XMPP: rion@jabber.ru
*/

#include "desktopoptionswindow.h"

#include "anykeep.h"
#include "desktopeditorplatformbackend.h"
#include "mediagarbagecollector.h"
#include "mediachunkscheduler.h"
#include "notemanager.h"
#include "notestorage.h"
#include "notesworkspacecontroller.h"
#include "pluginiconimageprovider.h"
#include "pluginlistmodel.h"
#include "pluginmanager.h"
#include "rulescontroller.h"
#include "settingswindow.h"
#include "shortcutsmanager.h"
#include "storageiconimageprovider.h"
#include "storageprioritymodel.h"
#include "themediconimageprovider.h"
#include "utils.h"
#ifdef Q_OS_WIN
#include "updatecontroller.h"
#endif

#include <QCoreApplication>
#include <QDebug>
#include <QFontDatabase>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSettings>
#include <QtMath>

namespace AnyKeep {

ShortcutSetting::ShortcutSetting(ShortcutsManager *manager, const QString &option, const QString &name,
                                 const QKeySequence &sequence, QObject *parent) :
    QObject(parent), manager_(manager), option_(option), name_(name), sequence_(sequence)
{
}

bool ShortcutSetting::recordKey(int key, int modifiers)
{
    switch (key) {
    case Qt::Key_Control:
    case Qt::Key_Shift:
    case Qt::Key_Alt:
    case Qt::Key_Meta:
    case Qt::Key_AltGr:
        return true;
    case Qt::Key_unknown:
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        return false;
    case Qt::Key_Backspace:
    case Qt::Key_Delete:
        sequence_ = QKeySequence();
        break;
    default:
        sequence_ = QKeySequence(QKeyCombination(
            Qt::KeyboardModifiers::fromInt(modifiers) & (Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier
                                                | Qt::MetaModifier),
            Qt::Key(key)));
        break;
    }
    error_.clear();
    emit changed();
    return true;
}

void ShortcutSetting::setCapturing(bool capturing)
{
    if (capturing_ == capturing)
        return;
    capturing_ = capturing;
    manager_->setShortcutEnable(option_, !capturing);
}

bool ShortcutSetting::apply()
{
    // Re-enable the old binding before updating it; the backend restores the
    // old registration itself if the new key cannot be registered.
    setCapturing(false);
    if (manager_->key(option_) == sequence_ || manager_->setKey(option_, sequence_)) {
        error_.clear();
        emit changed();
        return true;
    }
    error_ = manager_->lastError();
    if (error_.isEmpty())
        error_ = QCoreApplication::translate("AnyKeep::OptionsDlg", "Failed to update shortcut for \"%1\"").arg(name_);
    emit changed();
    return false;
}

DesktopOptionsWindow::DesktopOptionsWindow(Main *main, const QString &recoveryMessage) :
    QObject(main), main_(main), recoveryMessage_(recoveryMessage)
{
    pluginModel_ = new PluginListModel(main_->pluginManager(), this);

    if (recoveryMessage_.isEmpty()) {
        const QSettings settings;
        askOnDelete_ = settings.value("ui.ask-on-delete", true).toBool();
        menuNotesAmount_ = qBound(0, settings.value("ui.menu-notes-amount", 15).toInt(), 99);
        originalFont_ = editorFont_ = main_->editorFont();
        originalTitleColor_ = titleColor_ = main_->titleHighlightColor();
        if (showAutostart())
            autostart_ = Utils::isAutostartEnabled();

#ifdef Q_OS_WIN
        auto *updates = main_->updateController();
        updates_ = updates;
        if (updates)
            automaticUpdates_ = updates->automaticChecksEnabled();
#endif

        priorityModel_ = new StoragePriorityModel(this);
        rulesModel_ = new RulesController(nullptr, nullptr, nullptr, this);
        mediaCleanup_ = MediaGarbageCollector::instance();
        mediaScheduler_ = MediaChunkScheduler::instance();
        mediaWorkspace_ = new NotesWorkspaceController(this);
        auto *fileActions = new DesktopEditorPlatformBackend(this);
        mediaFileActions_ = fileActions;
        connect(fileActions, &EditorPlatformBackend::operationFailed, this, &DesktopOptionsWindow::operationFailed);

        auto *manager = main_->shortcutsManager();
        for (const auto &info : manager->all())
            shortcuts_.append(new ShortcutSetting(manager, info.option, info.name, info.key, this));
    }

    engine_ = new QQmlApplicationEngine(this);
    installPluginIconImageProvider(engine_);
    installStorageIconImageProvider(engine_);
    installThemedIconImageProvider(engine_);
    engine_->setInitialProperties({ { QStringLiteral("controller"), QVariant::fromValue(static_cast<QObject *>(this)) } });
    engine_->load(QUrl(QStringLiteral("qrc:/qml/DesktopOptionsWindow.qml")));
    if (!engine_->rootObjects().isEmpty())
        window_ = qobject_cast<QQuickWindow *>(engine_->rootObjects().constFirst());
    if (!window_) {
        qWarning("Failed to create the desktop options window");
        return;
    }

    connect(window_.data(), &QQuickWindow::visibleChanged, this, [this](bool visible) {
        if (visible) {
            shown_ = true;
        } else if (shown_) {
            cancel();
            emit closed();
        }
    });
}

DesktopOptionsWindow::~DesktopOptionsWindow()
{
    cancel();
    // Release QML bindings while their controller and models still exist.
    if (window_)
        disconnect(window_.data(), nullptr, this, nullptr);
    delete engine_;
}

bool DesktopOptionsWindow::isReady() const { return !window_.isNull(); }
bool DesktopOptionsWindow::isVisible() const { return window_ && window_->isVisible(); }
QRect DesktopOptionsWindow::geometry() const { return window_ ? window_->geometry() : QRect(); }
QSize DesktopOptionsWindow::minimumSize() const { return window_ ? window_->minimumSize() : QSize(); }
void DesktopOptionsWindow::setGeometry(const QRect &geometry)
{
    if (window_)
        window_->setGeometry(geometry);
}

QWindow *DesktopOptionsWindow::window() const { return window_.data(); }

void DesktopOptionsWindow::show()
{
    if (!window_)
        return;
    window_->show();
    window_->raise();
    window_->requestActivate();
}

void DesktopOptionsWindow::close()
{
    if (window_)
        window_->close();
}

QObject *DesktopOptionsWindow::priorityModel() const { return priorityModel_; }

bool DesktopOptionsWindow::showUpdates() const
{
#ifdef Q_OS_WIN
    return true;
#else
    return false;
#endif
}

bool DesktopOptionsWindow::showAutostart() const
{
#if defined(Q_OS_LINUX) || defined(Q_OS_WIN) || defined(Q_OS_MACOS) || defined(Q_OS_MAC)
    return true;
#else
    return false;
#endif
}

QStringList DesktopOptionsWindow::fontFamilies() const { return QFontDatabase::families(); }

QVariantList DesktopOptionsWindow::shortcuts() const
{
    QVariantList result;
    for (auto *entry : shortcuts_)
        result.append(QVariant::fromValue(static_cast<QObject *>(entry)));
    return result;
}

void DesktopOptionsWindow::setEditorFont(const QFont &font)
{
    if (finished_ || editorFont_ == font)
        return;
    editorFont_ = font;
    main_->setEditorFontPreview(editorFont_);
    emit editorFontChanged();
}

void DesktopOptionsWindow::setFontFamily(const QString &family)
{
    auto font = editorFont_;
    font.setFamily(family);
    setEditorFont(font);
}

void DesktopOptionsWindow::setFontSize(qreal size)
{
    auto font = editorFont_;
    if (font.pixelSize() > 0)
        font.setPixelSize(qMax(1, qRound(size)));
    else
        font.setPointSizeF(qMax(1.0, size));
    setEditorFont(font);
}

void DesktopOptionsWindow::setTitleColor(const QColor &color)
{
    if (finished_ || titleColor_ == color)
        return;
    titleColor_ = color;
    main_->setTitleHighlightColorPreview(color);
    emit titleColorChanged();
}

void DesktopOptionsWindow::openSettings(SettingsController *controller, const QUrl &component, const QString &name)
{
    if (!controller)
        return;
    auto *settings = new SettingsWindow(controller,
                                        component.isEmpty() ? QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")) : component,
                                        name + QStringLiteral(": ") + tr("Settings"), this);
    if (!settings->isReady()) {
        delete settings;
        emit operationFailed(tr("Could not open settings for %1").arg(name));
        return;
    }
    connect(settings, &SettingsWindow::applied, main_, &Main::settingsUpdated);
    settings->show();
}

void DesktopOptionsWindow::configurePlugin(const QString &id)
{
    auto *manager = main_->pluginManager();
    if (auto *controller = manager->createSettingsController(id, nullptr))
        openSettings(controller, manager->settingsComponent(id), manager->metadata(id).name);
}

void DesktopOptionsWindow::configureStorage(const QString &id)
{
    const auto storage = NoteManager::instance()->storage(id);
    if (!storage)
        return;
    if (auto *controller = storage->createSettingsController(nullptr))
        openSettings(controller, storage->settingsComponent(), storage->name());
}

void DesktopOptionsWindow::checkForUpdates()
{
#ifdef Q_OS_WIN
    if (auto *updates = main_->updateController())
        updates->checkNow();
#endif
}

void DesktopOptionsWindow::openOwnerNote(const QString &storageId, const QString &noteId)
{
    main_->openNoteDialog(storageId, noteId);
}

QString DesktopOptionsWindow::apply()
{
    if (finished_ || !recoveryMessage_.isEmpty())
        return {};
    for (auto *entry : shortcuts_) {
        if (!entry->apply())
            return entry->option();
    }

    if (const auto error = priorityModel_->applyInstances(); !error.isEmpty()) {
        emit operationFailed(error);
        return QStringLiteral("storage-priority");
    }
    NoteManager::instance()->setPriorities(priorityModel_->priorityList());

    QSettings settings;
    settings.setValue("ui.ask-on-delete", askOnDelete_);
    settings.setValue("ui.menu-notes-amount", menuNotesAmount_);
    settings.setValue("ui.title-color", titleColor_);
    settings.setValue("ui.default-font", editorFont_.toString());
#ifdef Q_OS_WIN
    if (auto *updates = main_->updateController())
        updates->setAutomaticChecksEnabled(automaticUpdates_);
#endif
    if (showAutostart())
        Utils::setAutostartEnabled(autostart_);
    finished_ = true;
    emit main_->settingsUpdated();
    return {};
}

void DesktopOptionsWindow::cancel()
{
    for (auto *entry : shortcuts_)
        entry->setCapturing(false);
    if (finished_ || !recoveryMessage_.isEmpty())
        return;
    finished_ = true;
    main_->setEditorFontPreview(originalFont_);
    main_->setTitleHighlightColorPreview(originalTitleColor_);
}

} // namespace AnyKeep
