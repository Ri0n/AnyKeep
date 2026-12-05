#include "mediaplaybackcontroller.h"

#include "localmediastore.h"
#include "mediaviewer.h"
#include "mediaplaybacksession.h"
#include "noteblockmodel.h"
#include "noteeditor.h"

#include <QPointer>

#include <algorithm>
#include <utility>

namespace AnyKeep {
class MediaPlaybackController::Impl {
public:
    Impl(MediaPlaybackController *owner, NoteEditor *editor) : owner(owner), editor(editor)
    {
        if (!editor)
            return;
        QObject::connect(editor, &NoteEditor::allViewsClosed, owner, [this] { release(); });
        QObject::connect(editor, &NoteEditor::mediaChanged, owner, [this](const auto &) {
            if (session && !session->matches(referenceFor(session->currentSourceUri())))
                release();
        });
        QObject::connect(editor->model(), &NoteBlockModel::contentsChanged, owner, [this] {
            if (!session)
                return;
            const auto uri = session->currentSourceUri();
            for (int row = 0; row < this->editor->model()->rowCount(); ++row) {
                if (this->editor->model()->data(this->editor->model()->index(row), NoteBlockModel::UrlRole) == uri)
                    return;
            }
            release();
        });
    }
    ~Impl() { release(); }

    MediaReference referenceFor(const QString &uri) const
    {
        if (editor) {
            for (const auto &reference : editor->media()) {
                if (reference.uri() == uri
                    && (reference.mediaType.startsWith(QLatin1String("audio/"))
                        || reference.mediaType.startsWith(QLatin1String("video/"))))
                    return reference;
            }
        }
        return {};
    }

    bool ensureSession(const QString &uri)
    {
        const auto reference = referenceFor(uri);
        if (!reference.isValid())
            return false;
        if (session && session->matches(reference))
            return true;
        release();
        session = MediaPlaybackSession::acquire(reference, owner);
        if (!session)
            return false;
        QObject::connect(session, &MediaPlaybackSession::stateChanged, owner, &MediaPlaybackController::stateChanged);
        QObject::connect(session, &MediaPlaybackSession::currentSourceUriChanged, owner,
                         &MediaPlaybackController::currentSourceUriChanged);
        if (!session->currentSourceUri().isEmpty())
            emit owner->currentSourceUriChanged();
        for (const auto &output : std::as_const(outputs)) {
            if (output)
                session->attachVideoOutput(output);
        }
        return true;
    }

    void release()
    {
        if (!session)
            return;
        const bool hadSource = !session->currentSourceUri().isEmpty();
        auto      *previous  = session.data();
        session.clear();
        QObject::disconnect(previous, nullptr, owner, nullptr);
        for (const auto &output : std::as_const(outputs)) {
            if (output)
                previous->detachVideoOutput(output);
        }
        previous->release(owner);
        if (hadSource)
            emit owner->currentSourceUriChanged();
        emit owner->stateChanged();
    }

    MediaPlaybackController       *owner;
    QPointer<NoteEditor>           editor;
    QPointer<MediaPlaybackSession> session;
    QList<QPointer<QObject>>       outputs;
};

MediaPlaybackController::MediaPlaybackController(NoteEditor *editor, QObject *parent) :
    QObject(parent), impl_(std::make_unique<Impl>(this, editor))
{
}
MediaPlaybackController::~MediaPlaybackController() = default;

bool MediaPlaybackController::available() const
{
#if defined(ANYKEEP_MULTIMEDIA_AVAILABLE) && QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
    return true;
#else
    return false;
#endif
}
QString MediaPlaybackController::currentSourceUri() const
{
    return impl_->session ? impl_->session->currentSourceUri() : QString();
}
bool    MediaPlaybackController::playing() const { return impl_->session && impl_->session->playing(); }
bool    MediaPlaybackController::loading() const { return impl_->session && impl_->session->loading(); }
bool    MediaPlaybackController::seeking() const { return impl_->session && impl_->session->seeking(); }
bool    MediaPlaybackController::hasVideoFrame() const { return impl_->session && impl_->session->hasVideoFrame(); }
qint64  MediaPlaybackController::position() const { return impl_->session ? impl_->session->position() : 0; }
qint64  MediaPlaybackController::duration() const { return impl_->session ? impl_->session->duration() : 0; }
QString MediaPlaybackController::errorString() const
{
    return impl_->session ? impl_->session->errorString() : QString();
}
bool MediaPlaybackController::play(const QString &uri)
{
    return impl_->ensureSession(uri) && impl_->session->play(uri);
}
bool MediaPlaybackController::toggle(const QString &uri)
{
    return impl_->ensureSession(uri) && impl_->session->toggle(uri);
}
void MediaPlaybackController::pause()
{
    if (impl_->session)
        impl_->session->pause();
}
void MediaPlaybackController::suspend()
{
    if (impl_->session)
        impl_->session->suspend();
}
void MediaPlaybackController::stop() { impl_->release(); }
bool MediaPlaybackController::seek(const QString &uri, qint64 positionMs)
{
    return impl_->ensureSession(uri) && impl_->session->seek(uri, positionMs);
}
void MediaPlaybackController::attachVideoOutput(QObject *output)
{
    if (!output)
        return;
    impl_->outputs.removeIf([output](const auto &item) { return !item || item == output; });
    impl_->outputs.append(output);
    if (impl_->session)
        impl_->session->attachVideoOutput(output);
}
void MediaPlaybackController::detachVideoOutput(QObject *output)
{
    impl_->outputs.removeIf([output](const auto &item) { return !item || item == output; });
    if (impl_->session)
        impl_->session->detachVideoOutput(output);
}

bool MediaPlaybackController::openWindow(const QString &uri, const QString &title, const QString &previewUrl,
                                         const QUrl &componentUrl, QObject *fileActions)
{
    if (!impl_->editor)
        return false;
    MediaListModel model;
    QList<MediaListModel::Entry> entries;
    const auto media = impl_->editor->media();
    QHash<QString, MediaReference> references;
    for (const auto &reference : media)
        references.insert(reference.uri(), reference);
    QSet<QString> seen;
    auto *blocks = impl_->editor->model();
    for (int row = 0; row < blocks->rowCount(); ++row) {
        const auto token = blocks->data(blocks->index(row), NoteBlockModel::UrlRole).toString();
        const auto reference = references.value(token);
        if (!MediaListModel::previewable(reference) || seen.contains(token))
            continue;
        seen.insert(token);
        entries.append({token, reference, LocalMediaStore::instance()->contains(reference),
                        token == uri ? title : QString()});
    }
    // Some callers open a descriptor before it has a document block.
    if (!seen.contains(uri)) {
        const auto reference = references.value(uri);
        if (MediaListModel::previewable(reference))
            entries.append({uri, reference, LocalMediaStore::instance()->contains(reference), title});
    }
    model.replace(std::move(entries));
    return MediaViewer::open(model, model.indexOf(uri), componentUrl, fileActions, QUrl(previewUrl));
}

bool MediaPlaybackController::openReferenceWindow(const MediaReference &reference, const QString &title,
                                                   const QUrl &componentUrl, const QUrl &previewUrl,
                                                   MediaSourceFactory offlineSource)
{
    MediaListModel model;
    MediaListModel::Factories factories;
    if (offlineSource)
        factories.append([offlineSource = std::move(offlineSource)](const MediaReference &) { return offlineSource(); });
    model.replace({{reference.uri(), reference, bool(MediaListModel::localSource(reference, factories)), title}},
                  std::move(factories));
    return MediaViewer::open(model, 0, componentUrl, nullptr, previewUrl);
}
} // namespace AnyKeep
