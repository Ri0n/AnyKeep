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

#ifndef DESKTOPOPTIONSWINDOW_H
#define DESKTOPOPTIONSWINDOW_H

#include <QColor>
#include <QFont>
#include <QKeySequence>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QStringList>
#include <QVariant>

class QQmlApplicationEngine;
class QQuickWindow;
class QWindow;
class QUrl;

namespace AnyKeep {

class Main;
class ShortcutsManager;
class StoragePriorityModel;
class SettingsController;

// A stable QObject per shortcut. Editing does not modify the registered
// shortcut until the options window is accepted.
class ShortcutSetting final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString option READ option CONSTANT)
    Q_PROPERTY(QString name READ name CONSTANT)
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)

public:
    ShortcutSetting(ShortcutsManager *manager, const QString &option, const QString &name,
                    const QKeySequence &sequence, QObject *parent);
    QString option() const { return option_; }
    QString name() const { return name_; }
    QString text() const { return sequence_.toString(QKeySequence::NativeText); }
    QString error() const { return error_; }

    Q_INVOKABLE bool recordKey(int key, int modifiers);
    Q_INVOKABLE void setCapturing(bool capturing);
    bool             apply();

signals:
    void changed();

private:
    ShortcutsManager *manager_;
    QString           option_;
    QString           name_;
    QKeySequence      sequence_;
    QString           error_;
    bool              capturing_ = false;
};

// Owns the Qt Quick window and its settings session. In recovery mode only
// plugin settings exist: the normal application has not initialized yet.
class DesktopOptionsWindow final : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString recoveryMessage READ recoveryMessage CONSTANT)
    Q_PROPERTY(QObject *pluginModel READ pluginModel CONSTANT)
    Q_PROPERTY(QObject *priorityModel READ priorityModel CONSTANT)
    Q_PROPERTY(QObject *rulesModel READ rulesModel CONSTANT)
    Q_PROPERTY(QObject *mediaCleanup READ mediaCleanup CONSTANT)
    Q_PROPERTY(QObject *mediaScheduler READ mediaScheduler CONSTANT)
    Q_PROPERTY(QObject *mediaWorkspace READ mediaWorkspace CONSTANT)
    Q_PROPERTY(QObject *mediaFileActions READ mediaFileActions CONSTANT)
    Q_PROPERTY(QObject *updates READ updates CONSTANT)
    Q_PROPERTY(bool showUpdates READ showUpdates CONSTANT)
    Q_PROPERTY(bool showAutostart READ showAutostart CONSTANT)
    Q_PROPERTY(bool askOnDelete MEMBER askOnDelete_ NOTIFY preferencesChanged)
    Q_PROPERTY(int menuNotesAmount MEMBER menuNotesAmount_ NOTIFY preferencesChanged)
    Q_PROPERTY(bool autostart MEMBER autostart_ NOTIFY preferencesChanged)
    Q_PROPERTY(bool automaticUpdates MEMBER automaticUpdates_ NOTIFY preferencesChanged)
    Q_PROPERTY(QFont editorFont READ editorFont WRITE setEditorFont NOTIFY editorFontChanged)
    Q_PROPERTY(QColor titleColor READ titleColor WRITE setTitleColor NOTIFY titleColorChanged)
    Q_PROPERTY(QStringList fontFamilies READ fontFamilies CONSTANT)
    Q_PROPERTY(QVariantList shortcuts READ shortcuts CONSTANT)

public:
    explicit DesktopOptionsWindow(Main *main, const QString &recoveryMessage = {});
    ~DesktopOptionsWindow() override;

    bool     isReady() const;
    bool     isVisible() const;
    QRect    geometry() const;
    QSize    minimumSize() const;
    void     setGeometry(const QRect &geometry);
    QWindow *window() const;
    void     show();
    void     close();

    QString      recoveryMessage() const { return recoveryMessage_; }
    QObject     *pluginModel() const { return pluginModel_; }
    QObject     *priorityModel() const;
    QObject     *rulesModel() const { return rulesModel_; }
    QObject     *mediaCleanup() const { return mediaCleanup_; }
    QObject     *mediaScheduler() const { return mediaScheduler_; }
    QObject     *mediaWorkspace() const { return mediaWorkspace_; }
    QObject     *mediaFileActions() const { return mediaFileActions_; }
    QObject     *updates() const { return updates_; }
    bool         showUpdates() const;
    bool         showAutostart() const;
    QFont        editorFont() const { return editorFont_; }
    QColor       titleColor() const { return titleColor_; }
    QStringList  fontFamilies() const;
    QVariantList shortcuts() const;

    void setEditorFont(const QFont &font);
    void setTitleColor(const QColor &color);

    Q_INVOKABLE void setFontFamily(const QString &family);
    Q_INVOKABLE void setFontSize(qreal size);
    Q_INVOKABLE void configurePlugin(const QString &id);
    Q_INVOKABLE void configureStorage(const QString &id);
    Q_INVOKABLE void checkForUpdates();
    Q_INVOKABLE void openOwnerNote(const QString &storageId, const QString &noteId);
    // Empty result means success; otherwise the ID of the failed shortcut.
    Q_INVOKABLE QString apply();
    Q_INVOKABLE void    cancel();

signals:
    void preferencesChanged();
    void editorFontChanged();
    void titleColorChanged();
    void operationFailed(const QString &message);
    void closed();

private:
    void openSettings(SettingsController *controller, const QUrl &component, const QString &name);

    Main                  *main_;
    QString                recoveryMessage_;
    QQmlApplicationEngine *engine_ = nullptr;
    QPointer<QQuickWindow> window_;
    QObject               *pluginModel_ = nullptr;
    StoragePriorityModel  *priorityModel_ = nullptr;
    QObject               *rulesModel_ = nullptr;
    QObject               *mediaCleanup_ = nullptr;
    QObject               *mediaScheduler_ = nullptr;
    QObject               *mediaWorkspace_ = nullptr;
    QObject               *mediaFileActions_ = nullptr;
    QObject               *updates_ = nullptr;
    QList<ShortcutSetting *> shortcuts_;
    bool   askOnDelete_ = true;
    int    menuNotesAmount_ = 15;
    bool   autostart_ = false;
    bool   automaticUpdates_ = true;
    QFont  editorFont_;
    QFont  originalFont_;
    QColor titleColor_;
    QColor originalTitleColor_;
    bool   finished_ = false;
    bool   shown_ = false;
};

} // namespace AnyKeep

#endif // DESKTOPOPTIONSWINDOW_H
