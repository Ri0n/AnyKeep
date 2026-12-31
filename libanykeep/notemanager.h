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

#ifndef NOTEMANAGER_H
#define NOTEMANAGER_H

#include "anykeep_export.h"
#include "notestorage.h"

#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <functional>
#include <map>
#include <memory>

#include <list>

namespace AnyKeep {

class ANYKEEP_EXPORT GlobalNoteFinder : public QObject {
    Q_OBJECT

    QHash<NoteFinder *, QPointer<NoteFinder>> searchers;

public:
    GlobalNoteFinder(QObject *parent = 0);

    void start(const QString &text);
    void abort();

signals:
    void found(const QString &storageId, const QString &noteId);
    void completed();

private slots:
    void noteFound(const QString &noteId);
    void searcherFinished();
};

class NotesIndex;

class ANYKEEP_EXPORT NoteManager : public QObject {
    Q_OBJECT
public:
    static NoteManager      *instance();
    static GlobalNoteFinder *search() { return new GlobalNoteFinder(instance()); }

    NotesIndex *notesIndex() const { return _notesIndex; }

    using StorageFactory = std::function<std::unique_ptr<NoteStorage>(const StorageInstance &)>;
    bool registerStorageType(const QString &type, StorageFactory factory);
    void unregisterStorageType(const QString &type);
    QStringList storageTypes() const { return factories_.keys(); }
    QString storageType(const QString &id) const { return instanceTypes_.value(id, id); }
    void registerConfiguredStorages(const QString &type);

    void registerStorage(std::unique_ptr<NoteStorage> storage);
    void unregisterStorage(NoteStorage *storage);
    bool loadAll();
    void setBackgroundSuspended(bool suspended);

    virtual QList<Note> noteList(int count = -1) const; // virtual for plugins
    QList<Note>         noteList(int offset, int limit, const QString &titleFilter) const;
    NoteListJob        *refreshNotesAsync(int count = -1, QObject *owner = nullptr);
    NoteLoadJob        *loadNoteAsync(const QString &storageId, const QString &noteId, QObject *owner = nullptr);

    Note note(const QString &storageId, const QString &noteId);

    const QMap<QString, NoteStorage::Ptr> storages(bool withInvalid = false) const;
    const std::list<NoteStorage::Ptr>     prioritizedStorages(bool withInvalid = false) const;

    virtual NoteStorage::Ptr storage(const QString &storageId) const; // virtual for plugins
    NoteStorage::Ptr         defaultStorage() const;

    /*
     * Accepts storages identifiers. the first one is in higher priority.
     * Pass empty list for defaults
     */
    void setPriorities(const QStringList &storageCodes);

signals:
    void storageAdded(NoteStorage::Ptr);
    void storageAboutToBeRemoved(NoteStorage::Ptr);
    void storageRemoved(NoteStorage::Ptr);
    void storageChanged(NoteStorage::Ptr);
    void storageReady(NoteStorage::Ptr);
    void storageOrderChanged();

private slots:
    void handleStorageChanged();

private:
    NoteManager(QObject *parent);

    static NoteManager                             *_instance;
    QStringList                                     _priorities;
    QMap<QString, StorageFactory>                    factories_;
    QMap<QString, QString>                           instanceTypes_;
    QMap<QString, NoteStorage::Ptr>                 _storages;
    mutable std::list<NoteStorage::Ptr>             _prioCache;
    std::map<QString, std::unique_ptr<NoteStorage>> _ownedStorages;
    NotesIndex                                     *_notesIndex;
    bool                                            backgroundSuspended_ { false };
};

}

#endif // NOTEMANAGER_H
