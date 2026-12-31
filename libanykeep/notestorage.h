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

#ifndef NOTESTORAGE_H
#define NOTESTORAGE_H

#include <functional>
#include <QDateTime>
#include <QIcon>
#include <QObject> // just for compatibility with qt<4.6
#include <QPointer>
#include <QUrl>
#include <QSettings>

#include "anykeep_export.h"
#include "foldercatalog.h"
#include "note.h"
#include "storagejob.h"

namespace AnyKeep {

class NoteStorage;
class NoteFinder;
class SettingsController;

} // namespace AnyKeep

namespace AnyKeep {

// The provider's original storage keeps its historical id and settings.
struct ANYKEEP_EXPORT StorageInstance {
    QString type;
    QString id;
    QString label;
    QString directory;
    bool connected = true;

    static QList<StorageInstance> configured(bool includeDisconnected = false);
    static bool save(const QList<StorageInstance> &instances);
    void selectSettings(QSettings &settings) const;
    QString systemName(const QString &fallback) const { return id.isEmpty() ? fallback : id; }
    QString name(const QString &fallback) const { return label.isEmpty() ? fallback : label; }
};

class ANYKEEP_EXPORT NoteStorage : public QObject {
    Q_OBJECT
public:
    using Ptr = QPointer<NoteStorage>;

    using QObject::QObject;

    // Independent of isAccessible(): a disconnected remote storage may still
    // expose readable local cache and accept durable offline draft writes.
    enum class ConnectivityState { NotApplicable, Offline, Connecting, Online, Error };
    Q_ENUM(ConnectivityState)
    virtual ConnectivityState connectivityState() const { return ConnectivityState::NotApplicable; }

    virtual bool          init()               = 0;
    virtual const QString systemName() const   = 0;
    virtual const QString name() const         = 0;
    virtual QIcon         storageIcon() const  = 0;
    virtual QIcon         noteIcon() const     = 0;
    virtual bool          isAccessible() const = 0;

    // Whether a new or existing draft may be routed to this storage. Remote
    // storages can accept durable writes while their connection is still being
    // established, even though they are not yet readable.
    virtual bool canAcceptWrites() const { return isAccessible(); }

    // A provider returning true can safely retry an existing-note save from a
    // durable DraftRecord without first loading the remote body. The draft's
    // backendData must carry the provider's base concurrency token, and
    // saveNoteAsync() must validate that token before replacing remote state.
    virtual bool supportsDraftSnapshotSave() const { return false; }

    virtual QList<Note::Format> availableFormats() const = 0;
    virtual bool                supportsMedia() const { return false; }
    virtual bool                supportsFavorite() const { return false; }
    virtual bool                supportsNoteReordering() const { return requestedModificationTimeResolutionMs() > 0; }
    // Native folder support means the provider can persist a note's folder
    // assignment independently from its body.  Providers without it use the
    // encrypted application-local overlay instead.
    virtual bool supportsNativeFolders() const { return false; }
    // This opt-in is deliberately narrower than generic rule execution on a
    // loaded note. A provider returning true permits only the local,
    // folder-assignment overlay import pass; it never permits a rule to save,
    // move, or otherwise modify provider data while it is being read.
    virtual bool supportsFolderRuleOverlayImport() const { return false; }
    // Some providers can also transport stable UUID folder-tree records. The
    // returned snapshot is the provider's contribution to the global merge.
    virtual bool                  supportsNativeFolderCatalog() const { return false; }
    virtual FolderCatalogSnapshot nativeFolderCatalog() const { return {}; }
    // A provider with a damaged local index must not look like a valid empty
    // contribution: the global catalog manager uses this state to avoid
    // overwriting recoverable native data during import/synchronization.
    virtual bool    nativeFolderCatalogAvailable() const { return supportsNativeFolderCatalog(); }
    virtual QString nativeFolderCatalogErrorString() const { return {}; }
    // Smallest modification-time step that can survive a save and a reload.
    // Zero means that an explicit modification time is unsupported.
    virtual qint64 requestedModificationTimeResolutionMs() const { return 0; }

    /* 0 - not limit */
    virtual QList<Note> noteList(int limit = 0) = 0;

    /* should return null note (d=0) if not is not found */
    virtual Note note(const QString &id) = 0;

    virtual Note createNote() = 0;
    virtual bool loadNote(Note &note);
    // Optional background work for a live editor. Never delays loading a
    // cached snapshot; the subscriber owns the observation's lifetime.
    virtual void observeNote(const Note &note, QObject *subscriber)
    {
        Q_UNUSED(note)
        Q_UNUSED(subscriber)
    }
    virtual bool saveNote(const Note &note)        = 0;
    virtual void removeNote(const QString &noteId) = 0;

    // A new account is validated without mutating the provider's existing
    // account. Persist only when the storage list itself is committed.
    struct InstanceSetup {
        SettingsController *controller = nullptr;
        std::function<void(const StorageInstance &)> save;
    };
    virtual InstanceSetup createInstanceSetup(QObject *) { return {}; }

    virtual bool                isConfigurable() const { return false; }
    virtual QUrl                settingsComponent() const { return {}; }
    virtual SettingsController *createSettingsController(QObject *parent = nullptr)
    {
        Q_UNUSED(parent)
        return nullptr;
    }

    virtual QString tooltip() { return QString(); }

    // All consumers should use these methods. The synchronous API above is
    // retained temporarily while storage implementations are being migrated.
    // Async methods return a non-null job parented to owner (or the storage
    // if no owner is given), including on immediate failure. A job may already
    // be terminal when returned.
    virtual StorageInitJob      *initAsync(QObject *owner = nullptr);
    virtual NoteListJob         *refreshNotesAsync(int limit = 0, QObject *owner = nullptr);
    virtual NoteLoadJob         *loadNoteAsync(const QString &id, QObject *owner = nullptr);
    virtual NoteSaveJob         *saveNoteAsync(const Note &note, QObject *owner = nullptr);
    virtual NoteFolderChangeJob *changeNoteFolderAsync(const Note &note, QObject *owner = nullptr);
    virtual FolderCatalogJob    *replaceNativeFolderCatalogAsync(const FolderCatalogSnapshot &snapshot,
                                                                 QObject                     *owner = nullptr);
    virtual NoteRemoveJob       *removeNoteAsync(const QString &id, QObject *owner = nullptr);
    virtual NoteReorderJob      *reorderNoteAsync(const QString &noteId, const QString &afterNoteId,
                                                  QObject *owner = nullptr);
    virtual NoteReorderJob      *reorderNotesAsync(const QStringList &noteIds, const QString &afterNoteId,
                                                   QObject *owner = nullptr);
    NoteReorderJob *reorderNotesBetweenAsync(const QStringList &noteIds, const QDateTime &newer, const QDateTime &older,
                                             QObject *owner = nullptr);

    // Stops accepting work and synchronously drains implementation-owned workers.
    // Called before the storage object or its plugin code can be unloaded.
    virtual void shutdown() {}

    // Reversible background-idle policy. Keep the storage object and local
    // cache registered; prevent remote activity until the next foreground.
    void setBackgroundSuspended(bool suspended) { emit backgroundSuspensionRequested(suspended); }

protected:
    struct NoteReorderChange {
        Note      note;
        QDateTime modified;
    };

    QList<NoteReorderChange> noteReorderChanges(const QStringList &noteIds, const QString &afterNoteId,
                                                StorageError *error = nullptr);
    virtual void             applyNoteReorderChanges(QList<NoteReorderChange> changes, NoteReorderJob *job);

signals:
    void noteAdded(const Note &);
    void noteModified(const Note &);
    // A freshly fetched complete snapshot. Editors may adopt it only before
    // any local edit; ordinary index notifications are not body refreshes.
    void noteRefreshed(const Note &);
    void noteRemoved(const Note &);
    void noteIdChanged(const Note &note, const QString &oldNoteId);
    void invalidated();
    void storageErorr(const QString &);
    void backgroundSuspensionRequested(bool suspended);
};

} // namespace AnyKeep

#endif // NOTESTORAGE_H
