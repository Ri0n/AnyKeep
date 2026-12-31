#include "mobileeditorplatformbackend.h"

#include "androidplatformservices.h"
#include "localmediastore.h"
#include "mobilemediaimporter.h"
#include "medialistmodel.h"
#include "noteeditor.h"

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QUrl>

#include <algorithm>
#include <utility>

namespace AnyKeep {

MobileEditorPlatformBackend::MobileEditorPlatformBackend(AndroidPlatformServices *services, MobileMediaImporter *importer, QObject *parent) :
    EditorPlatformBackend(parent), services_(services), importer_(importer)
{
    Q_ASSERT(services_);
    connect(services_, &AndroidPlatformServices::imageSelected, this,
            [this](const QByteArray &data, const QString &name, const QString &mediaType) {
                const int row = std::exchange(pendingPhotoRow_, -1);
                const QPointer<NoteEditor> requestedEditor
                    = std::exchange(pendingPhotoEditor_, QPointer<NoteEditor> {});
                if (!requestedEditor || requestedEditor != editor())
                    return;
                if (!insertMediaData(data, name, mediaType, row))
                    emit operationFailed(tr("Could not insert the captured photo."));
            });
    connect(services_, &AndroidPlatformServices::fileSelected, this, [this](const SharedInputFile &file) {
        const bool inlineMedia = bool(pendingMediaEditor_);
        const int row = inlineMedia ? std::exchange(pendingMediaRow_, -1)
                                    : std::exchange(pendingAttachmentRow_, -1);
        const auto target = inlineMedia ? std::exchange(pendingMediaEditor_, QPointer<NoteEditor> {})
                                        : std::exchange(pendingAttachmentEditor_, QPointer<NoteEditor> {});
        if (!target || target != editor())
            return;
        const QPointer<MobileEditorPlatformBackend> guard(this);
        if (!importer_->start({ file }, [guard, target, row, inlineMedia](QList<MediaReference> files,
                                                                      QString error, bool cancelled) {
            if (!guard || cancelled)
                return;
            if (!error.isEmpty()) {
                emit guard->operationFailed(error);
                return;
            }
            if (!target || target != guard->editor() || files.size() != 1)
                return;
            const auto &reference = files.first();
            if (inlineMedia ? !target->insertMedia(reference, 0, 0, 0, row) : !target->insertAttachment(reference, row))
                emit guard->operationFailed(tr("Could not insert the selected file."));
            else if (!inlineMedia)
                emit guard->mediaInserted(files);
        })) {
            emit operationFailed(tr("Another file import is in progress."));
        }
    });
}

bool MobileEditorPlatformBackend::insertMedia(int row)
{
    if (!canInsertMedia() || !services_ || importer_->busy())
        return false;
    pendingAttachmentEditor_.clear();
    pendingAttachmentRow_ = -1;
    pendingMediaEditor_ = editor();
    pendingMediaRow_    = row;
    if (services_->requestFile())
        return true;
    pendingMediaEditor_.clear();
    pendingMediaRow_ = -1;
    emit operationFailed(tr("Could not open the system media picker."));
    return false;
}

bool MobileEditorPlatformBackend::insertPhoto(int row)
{
    if (!canInsertMedia() || !services_ || importer_->busy())
        return false;
    pendingPhotoEditor_ = editor();
    pendingPhotoRow_    = row;
    if (services_->requestPhoto())
        return true;
    pendingPhotoEditor_.clear();
    pendingPhotoRow_ = -1;
    emit operationFailed(tr("Could not open the system camera."));
    return false;
}

bool MobileEditorPlatformBackend::insertAttachment(int row)
{
    if (!canInsertAttachments() || !services_ || importer_->busy())
        return false;
    pendingMediaEditor_.clear();
    pendingMediaRow_ = -1;
    pendingAttachmentEditor_ = editor();
    pendingAttachmentRow_    = row;
    if (services_->requestFile())
        return true;
    pendingAttachmentEditor_.clear();
    pendingAttachmentRow_ = -1;
    emit operationFailed(tr("Could not open the system file picker."));
    return false;
}

void MobileEditorPlatformBackend::openAttachment(const QString &url)
{
    if (!editor())
        return;
    const auto media     = editor()->media();
    const auto reference = std::find_if(media.cbegin(), media.cend(), [&url](const MediaReference &item) {
        return item.isValid() && item.uri() == url;
    });
    if (reference == media.cend()) {
        emit operationFailed(tr("The attached file is not available locally."));
        return;
    }
    openAttachmentReference(*reference);
}

void MobileEditorPlatformBackend::openAttachmentReference(const MediaReference &reference, MediaSourceFactory offlineSource)
{
    if (!reference.isValid()) {
        emit operationFailed(tr("The attached file is not available locally."));
        return;
    }
    auto source = offlineSource ? offlineSource() : createLocalMediaSource(reference);
    if (!source) {
        emit operationFailed(tr("The attached file is not available locally."));
        return;
    }
    if (!attachmentOpenDirectory_)
        attachmentOpenDirectory_
            = std::make_unique<QTemporaryDir>(QDir::tempPath() + QStringLiteral("/anykeep-attachment-open-XXXXXX"));
    if (!attachmentOpenDirectory_->isValid()) {
        emit operationFailed(tr("Could not create a temporary directory for the attached file."));
        return;
    }

    QString name
        = QFileInfo(reference.originalName.isEmpty() ? reference.portableName : reference.originalName).fileName();
    if (name.isEmpty())
        name = QStringLiteral("attachment");
    const QString directory
        = QDir(attachmentOpenDirectory_->path()).filePath(reference.id.toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(directory)) {
        emit operationFailed(tr("Could not prepare the attached file for opening."));
        return;
    }
    const QString path = QDir(directory).filePath(name);
    if (const auto error = exportMediaSource(*source, reference, path); !error.isEmpty()) {
        emit operationFailed(tr("Could not prepare the attached file: %1").arg(error));
        return;
    }
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
        emit operationFailed(tr("No application could open the attached file."));
}

void MobileEditorPlatformBackend::saveAttachmentAs(const QString &url)
{
    if (!editor() || !services_)
        return;
    const auto media     = editor()->media();
    const auto reference = std::find_if(media.cbegin(), media.cend(), [&url](const MediaReference &item) {
        return item.isValid() && item.uri() == url;
    });
    if (reference == media.cend()) {
        emit operationFailed(tr("The attached file is not available locally."));
        return;
    }
    auto held = *reference;
    LocalMediaStore::retain(held, QStringLiteral("export"));
    requestMediaExport(held, [held] { return MediaListModel::localSource(held); });
}

void MobileEditorPlatformBackend::saveMediaAs(QObject *modelObject, const QString &token)
{
    auto *model = qobject_cast<MediaListModel *>(modelObject);
    if (!model)
        return;
    const auto row = model->indexOf(token);
    requestMediaExport(model->entry(row).reference, model->sourceFactory(row));
}

void MobileEditorPlatformBackend::requestMediaExport(MediaReference reference, MediaSourceFactory factory)
{
    if (!services_ || mediaExportBusy() || !reference.isValid() || !factory)
        return;
    const auto mime = reference.mediaType.isEmpty() ? QStringLiteral("application/octet-stream") : reference.mediaType;
    const QPointer<MobileEditorPlatformBackend> guard(this);
    if (!services_->requestMediaExport(MediaListModel::fileName(reference), mime,
            [guard, reference, factory = std::move(factory)](QUrl destination) {
                if (guard)
                    guard->exportMediaCopy(reference, factory, destination);
            })) {
        emit operationFailed(tr("Could not open the system file export picker."));
    }
}

} // namespace AnyKeep
