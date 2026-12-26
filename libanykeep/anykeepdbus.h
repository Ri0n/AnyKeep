/*
    SPDX-License-Identifier: GPL-3.0-only
*/

#ifndef ANYKEEP_DBUS_H
#define ANYKEEP_DBUS_H

#include "anykeep_export.h"

#include <QDBusContext>
#include <QHash>
#include <QObject>
#include <QPair>
#include <QSet>
#include <QString>

class QDBusServiceWatcher;

namespace AnyKeep {

class Main;

class ANYKEEP_EXPORT AnyKeepDBus : public QObject, protected QDBusContext {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "com.github.ri0n.AnyKeep")

public:
    explicit AnyKeepDBus(Main *anykeep, QObject *parent = nullptr);
    ~AnyKeepDBus() override;

signals:
    Q_SCRIPTABLE void notesChanged();
    Q_SCRIPTABLE void noteBodySearchCompleted(const QString &searchId);
    Q_SCRIPTABLE void storageConnectivityChanged();
    Q_SCRIPTABLE void stickyNotesChanged();
    Q_SCRIPTABLE void globalShortcutsChanged();

    void createNoteRequested();
    void globalShortcutActivated(const QString &id);
    void noteManagerRequested();
    void optionsRequested();
    void aboutRequested();
    void quitRequested();
    void openNoteRequested(const QString &storageId, const QString &noteId);

public slots:
    Q_SCRIPTABLE QString notesJson(int offset, int limit, const QString &query) const;
    Q_SCRIPTABLE QString bodySearchNotesJson(int offset, int limit, const QString &query, const QString &searchId);
    Q_SCRIPTABLE void    cancelNoteBodySearch(const QString &searchId);
    Q_SCRIPTABLE QString storageConnectivityJson() const;
    Q_SCRIPTABLE QString globalShortcutsJson() const;
    Q_SCRIPTABLE QString stickyNotesJson() const;
    Q_SCRIPTABLE QString stickyNoteJson(const QString &stickyId) const;
    Q_SCRIPTABLE QString stickyNoteForPresentationJson(const QString &presentationId) const;
    // Note window state by window id, for the KDE companion KWin script.
    Q_SCRIPTABLE QString windowGeometries() const;
    Q_SCRIPTABLE QString windowGeometry(const QString &key) const;
    // GNOME and Cinnamon: the state of the next note window being shown.
    Q_SCRIPTABLE QString claimWindowGeometry();
    Q_SCRIPTABLE void    storeWindowGeometry(const QString &key, int x, int y, int width, int height);
    Q_SCRIPTABLE void    windowGeometryScriptReady();
    Q_SCRIPTABLE void    setXdgActivationToken(const QString &token);
    Q_SCRIPTABLE void    openNote(const QString &storageId, const QString &noteId);
    Q_SCRIPTABLE void    createNote();
    Q_SCRIPTABLE void    openStickyNote(const QString &stickyId);
    Q_SCRIPTABLE void    unpinStickyNote(const QString &stickyId);
    Q_SCRIPTABLE void    unpinStickyNoteForPresentation(const QString &presentationId);
    Q_SCRIPTABLE void    activateGlobalShortcut(const QString &id);
    Q_SCRIPTABLE void    showNoteManager();
    Q_SCRIPTABLE void    showOptions();
    Q_SCRIPTABLE void    showAbout();
    Q_SCRIPTABLE void    quit();

private:
    using SearchKey = QPair<QString, QString>;
    struct BodySearch;
    QString notesJsonImpl(int offset, int limit, const QString &query, const QSet<QPair<QString, QString>> *bodyMatches,
                          bool searching) const;
    void removeBodySearch(const SearchKey &key);

    QHash<SearchKey, BodySearch *> m_bodySearches;
    QDBusServiceWatcher           *m_searchOwnerWatcher;
    Main                         *m_anykeep;
    bool                          m_registeredService = false;
};

} // namespace AnyKeep

#endif // ANYKEEP_DBUS_H
