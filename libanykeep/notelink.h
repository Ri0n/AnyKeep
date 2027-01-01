#ifndef ANYKEEP_NOTELINK_H
#define ANYKEEP_NOTELINK_H

#include "notemanager.h"
#include "notesindex.h"

#include <QUrl>
#include <QUrlQuery>
#include <utility>

namespace AnyKeep::NoteLink {

// Use the same storage + note identity as Android home screen shortcuts.
// Storage IDs identify individual configured instances, not plugin types.
inline QString url(const QString &storage, const QString &id)
{
    return QStringLiteral("anykeep://note?storage=") + QString::fromLatin1(QUrl::toPercentEncoding(storage))
        + QStringLiteral("&id=") + QString::fromLatin1(QUrl::toPercentEncoding(id));
}

inline QString markdown(QString title, const QString &href)
{
    title = title.simplified();
    if (title.isEmpty())
        title = QStringLiteral("AnyKeep");
    QString label;
    for (const auto ch : std::as_const(title)) {
        if (QStringLiteral("\\[]*_~<>!&\x60|").contains(ch))
            label += QLatin1Char('\\');
        label += ch;
    }
    return QLatin1Char('[') + label + QStringLiteral("](") + href + QLatin1Char(')');
}

inline Note lookup(const QString &storage, const QString &id)
{
    // Never send arbitrary IDs from imported Markdown to file-backed loaders.
    if (!storage.isEmpty() && !id.isEmpty()) {
        const auto notes = NoteManager::instance()->notesIndex()->notes(storage);
        for (const auto &note : notes)
            if (note.id() == id)
                return note;
    }
    return {};
}

inline QVariantMap resolve(const QString &href)
{
    const QUrl link(href, QUrl::StrictMode);
    if (!link.isValid() || link.scheme() != QLatin1String("anykeep") || link.authority() != QLatin1String("note")
        || !link.path().isEmpty() || link.hasFragment())
        return {};
    const QUrlQuery query(link);
    if (query.queryItems().size() != 2)
        return {};
    const auto storage = query.queryItemValue(QStringLiteral("storage"), QUrl::FullyDecoded);
    const auto id = query.queryItemValue(QStringLiteral("id"), QUrl::FullyDecoded);
    if (lookup(storage, id).isNull())
        return {};
    return { { QStringLiteral("storageId"), storage }, { QStringLiteral("noteId"), id } };
}

} // namespace AnyKeep::NoteLink

#endif
