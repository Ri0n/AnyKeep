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

// #include "note.h"
#include "draftmanager.h"
#include "localmediastore.h"
#include "notedata.h"
#include "notemanager.h"
#include "notetitleresolver.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextImageFormat>
#include <QUrl>

namespace AnyKeep {

Note::Note() = default;

Note::~Note() = default;

Note::Note(NoteData *data) : d(data) {}

Note::Note(const Note &note) = default;

Note::Note(Note &&note) = default;

Note &Note::operator=(const Note &note) = default;

bool Note::isNull() const { return !d; }

bool Note::isEmpty() const { return isNull() || (d->title_.isEmpty() && d->text_.isEmpty()); }

bool Note::isLoaded() const { return !isNull() && d->loaded_; }

bool Note::save()
{
    auto storage = NoteManager::instance()->storage(d->storageId());
    if (storage) {
        return storage->saveNote(*this);
    }
    qWarning("failed to save note. storage not found");
    return false;
}

bool Note::load()
{
    auto storage = this->storage();
    return storage && storage->loadNote(*this);
}

void Note::remove()
{
    auto storage = this->storage();
    if (storage)
        DraftManager::instance()->queueRemoval(storage->systemName(), id());
}

void Note::setTitle(const QString &title)
{
    if (!d)
        return;
    d->title_ = title;
}

void Note::setText(const QString &text, Format format)
{
    if (!d)
        return;
    d->setText(text, format);
}

void Note::setId(const QString &id)
{
    if (!d)
        return;
    d->setId(id);
}

void Note::setFormat(Format format)
{
    if (!d)
        return;
    d->format_ = format;
}

void Note::setTags(const QStringList &tags)
{
    if (!d)
        return;
    d->setTags(tags);
}

void Note::setFolderId(const QUuid &folderId)
{
    if (!d)
        return;
    d->folderId_ = folderId;
}

void Note::setFavorite(bool favorite)
{
    if (!d)
        return;
    d->setBackendValue(QString::fromLatin1(FavoriteBackendKey), favorite);
}

void Note::unload()
{
    if (!d)
        return;
    d->unload();
}

void Note::setLastChangeUTC(const QDateTime &lastChange)
{
    if (!d)
        return;
    d->lastChange_ = lastChange;
}

void Note::setBackendValue(const QString &key, const QVariant &value)
{
    if (!d)
        return;
    d->setBackendValue(key, value);
}

void Note::removeBackendValue(const QString &key)
{
    if (!d)
        return;
    d->removeBackendValue(key);
}

NoteStorage *Note::storage() const { return d ? d->storage_.data() : nullptr; }

QString Note::storageId() const { return d ? d->storageId() : QString(); }

QString Note::id() const { return d ? d->id_ : QString(); }

QString Note::text() const { return d ? d->text_ : QString(); }

QString Note::title() const { return d ? d->title_ : QString(); }

QString Note::displayTitle() const
{
    if (!d)
        return {};
    const QString resolved = NoteTitleResolver::displayTitle(d->title_, d->loaded_ ? d->text_ : QString(), d->format_);
    return !resolved.isEmpty()
        ? resolved
        : d->backendValue(QString::fromLatin1(NoteTitleResolver::CachedDisplayTitleBackendKey)).toString();
}

QStringList Note::tags() const { return d ? d->tags() : QStringList(); }

QUuid Note::folderId() const { return d ? d->folderId_ : QUuid {}; }

bool Note::isFavorite() const { return d && d->backendValue(QString::fromLatin1(FavoriteBackendKey)).toBool(); }

Note::Format Note::format() const { return d ? d->format_ : PlainText; }

QDateTime Note::lastChangeUTC() const { return d ? d->lastChange_ : QDateTime(); }

QVariant Note::backendValue(const QString &key) const { return d ? d->backendValue(key) : QVariant(); }

QVariantMap Note::backendData() const { return d ? d->backendData_ : QVariantMap {}; }

void Note::setBackendData(const QVariantMap &values)
{
    if (!d)
        return;
    d->backendData_ = values;
}

QList<MediaReference> Note::media() const { return d ? d->media_ : QList<MediaReference> {}; }

void Note::setMedia(const QList<MediaReference> &media)
{
    if (!d)
        return;
    d->media_ = media;
    for (auto &reference : d->media_)
        LocalMediaStore::retain(reference, QStringLiteral("note"));
}

bool Note::isUpdated() const
{
    if (isNull() || id().isEmpty() || !storage()) {
        return true;
    }

    auto freshNote = storage()->note(id());
    return freshNote.isNull() || freshNote.lastChangeUTC() <= lastChangeUTC();
}

} // namespace AnyKeep
