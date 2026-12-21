#ifndef ANYKEEP_NOTESPELLCHECKPREFERENCES_H
#define ANYKEEP_NOTESPELLCHECKPREFERENCES_H

#include "draftstore.h"
#include "note.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>

#include <optional>

namespace AnyKeep::NoteSpellCheckPreferences {

// This is a local editor preference, not note content or provider metadata.
// Hash the complete storage/note pair: note IDs are scoped to their storage
// and may contain characters that QSettings would interpret as key separators.
inline QString noteKey(const QString &storageId, const QString &noteId)
{
    if (storageId.isEmpty() || noteId.isEmpty())
        return {};
    const auto identity = QJsonDocument(QJsonArray { storageId, noteId }).toJson(QJsonDocument::Compact);
    const auto hash     = QCryptographicHash::hash(identity, QCryptographicHash::Sha256);
    return QStringLiteral("editor/noteSpellCheck/notes/") + QString::fromLatin1(hash.toHex());
}

inline QString draftKey(const QUuid &draftId)
{
    if (draftId.isNull())
        return {};
    return QStringLiteral("editor/noteSpellCheck/drafts/") + draftId.toString(QUuid::WithoutBraces);
}

inline std::optional<bool> read(QSettings &settings, const QString &key)
{
    const auto value = key.isEmpty() ? QVariant() : settings.value(key);
    return value.isValid() ? std::optional<bool>(value.toBool()) : std::nullopt;
}

inline void writeNote(QSettings &settings, const QString &key, bool enabled)
{
    if (key.isEmpty())
        return;
    // Keep only non-default settings for published notes.
    if (enabled)
        settings.remove(key);
    else
        settings.setValue(key, false);
}

inline bool enabled(const Note &note, const QUuid &draftId, const DraftRecord *draft = nullptr)
{
    QSettings settings;
    if (const auto choice = read(settings, draftKey(draftId)))
        return *choice;
    // A pending cross-storage move still identifies its original note.
    if (draft && !draft->removeSourceStorageId.isEmpty() && !draft->removeSourceNoteId.isEmpty())
        return read(settings, noteKey(draft->removeSourceStorageId, draft->removeSourceNoteId)).value_or(true);
    const auto key = noteKey(note.storageId(), note.id());
    if (!key.isEmpty())
        return read(settings, key).value_or(true);
    if (draft)
        return read(settings, noteKey(draft->storageId, draft->remoteNoteId)).value_or(true);
    return true;
}

inline void setEnabled(const Note &note, const QUuid &draftId, bool enabled)
{
    QSettings settings;
    writeNote(settings, noteKey(note.storageId(), note.id()), enabled);
    // Retain an explicit override until the draft's final identity is known,
    // including an explicit re-enable during a cross-storage move.
    if (const auto key = draftKey(draftId); !key.isEmpty())
        settings.setValue(key, enabled);
}

inline void preserveDraft(const QUuid &draftId, bool enabled)
{
    if (const auto key = draftKey(draftId); !key.isEmpty())
        QSettings().setValue(key, enabled);
}

inline void forgetDraft(const QUuid &draftId)
{
    QSettings settings;
    if (const auto key = draftKey(draftId); !key.isEmpty() && settings.contains(key))
        settings.remove(key);
}

inline void publishDraft(const DraftRecord &draft, const Note &note)
{
    QSettings settings;
    const auto key = draftKey(draft.id);
    auto choice = read(settings, key);
    if (!choice)
        choice = read(settings, noteKey(draft.removeSourceStorageId, draft.removeSourceNoteId));
    if (choice)
        writeNote(settings, noteKey(note.storageId(), note.id()), *choice);
    if (!key.isEmpty() && settings.contains(key))
        settings.remove(key);
}

} // namespace AnyKeep::NoteSpellCheckPreferences

#endif // ANYKEEP_NOTESPELLCHECKPREFERENCES_H
