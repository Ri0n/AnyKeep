#include "mobilemediaimporter.h"

#include "dialogservice.h"
#include "localmediastore.h"

#include <QFutureWatcher>
#include <QIODevice>
#include <QPromise>
#include <QRunnable>
#include <QThreadPool>
#include <utility>

namespace AnyKeep {
namespace {
    struct DescriptionResult {
        QList<SharedInputFile> files;
        QString error;
    };

    struct ImportResult {
        QList<MediaReference> files;
        QString error;
    };

    template<class Result, class Worker, class Completion>
    void runWorker(QObject *context, Worker worker, Completion completion,
                   std::function<void(const QString &)> progress = {})
    {
        auto promise = std::make_shared<QPromise<Result>>();
        promise->start();
        auto *watcher = new QFutureWatcher<Result>(context);
        QObject::connect(watcher, &QFutureWatcher<Result>::finished, context,
                         [watcher, completion = std::move(completion)] {
            auto result = watcher->result();
            watcher->deleteLater();
            completion(std::move(result));
        });
        if (progress)
            QObject::connect(watcher, &QFutureWatcher<Result>::progressTextChanged, context, std::move(progress));
        watcher->setFuture(promise->future());
        QThreadPool::globalInstance()->start(QRunnable::create([promise, worker = std::move(worker)]() mutable {
            promise->addResult(worker(*promise));
            promise->finish();
        }));
    }
}

MobileMediaImporter::MobileMediaImporter(DialogService *dialogs, QObject *parent) :
    QObject(parent), dialogs_(dialogs)
{
    connect(dialogs_, &DialogService::choiceCompleted, this, [this](quint64 id, int choice) {
        if (!choiceId_ || id != choiceId_)
            return;
        choiceId_ = 0;
        if (!choice || cancelled_->load())
            finish({}, {}, true);
        else
            importFiles(choice == 2 ? EditorPlatformBackend::MediaFileImportMode::KeepInPlace
                                    : EditorPlatformBackend::MediaFileImportMode::CopyIntoStore);
    });
}

MobileMediaImporter::~MobileMediaImporter()
{
    if (cancelled_)
        cancelled_->store(true);
}

bool MobileMediaImporter::start(QList<SharedInputFile> files, Completion completion)
{
    if (busy() || files.isEmpty() || !completion)
        return false;
    cancelled_ = std::make_shared<std::atomic_bool>(false);
    completion_ = std::move(completion);
    progressText_ = tr("Reading file information…");
    emit changed();
    auto cancelled = cancelled_;
    runWorker<DescriptionResult>(this, [files = std::move(files), cancelled](QPromise<DescriptionResult> &) mutable {
        for (auto &file : files) {
            if (cancelled->load())
                return DescriptionResult {};
            QString error;
            if (!AndroidPlatformServices::describeInputFile(&file, &error))
                return DescriptionResult { {}, error };
        }
        return DescriptionResult { std::move(files), {} };
    }, [this](DescriptionResult result) {
        if (cancelled_->load())
            finish({}, {}, true);
        else if (!result.error.isEmpty())
            finish({}, std::move(result.error));
        else
            described(std::move(result.files));
    });
    return true;
}

void MobileMediaImporter::described(QList<SharedInputFile> files)
{
    files_ = std::move(files);
    int local = 0;
    for (const auto &file : std::as_const(files_))
        local += !file.localPath.isEmpty();
    if (!local) {
        importFiles(EditorPlatformBackend::MediaFileImportMode::CopyIntoStore);
        return;
    }
    // The same decision and wording as the desktop file-import dialog.
    const auto choice = EditorPlatformBackend::fileImportChoice(files_.size() == 1 ? files_.first().name : QString());
    QString message = choice.question.toHtmlEscaped() + QStringLiteral("<br/><br/>")
                      + choice.explanation.toHtmlEscaped();
    if (local != files_.size())
        message += QStringLiteral("<br/><br/>")
            + tr("Files without a directly accessible original will be copied into encrypted storage.").toHtmlEscaped();
    progressText_ = tr("Choose how to store the files.");
    emit changed();
    choiceId_ = dialogs_->choose(choice.title, message, choice.copy, choice.keep, choice.cancel);
}

void MobileMediaImporter::importFiles(EditorPlatformBackend::MediaFileImportMode mode)
{
    auto *store = LocalMediaStore::instance();
    store->initializeAsync(this, [this, store, mode](QString error) {
        if (cancelled_->load()) {
            finish({}, {}, true);
            return;
        }
        if (!error.isEmpty()) {
            finish({}, std::move(error));
            return;
        }
        auto cancelled = cancelled_;
        auto files = std::move(files_);
        runWorker<ImportResult>(this, [store, mode, files = std::move(files), cancelled](QPromise<ImportResult> &promise) {
            ImportResult result;
            promise.setProgressRange(0, int(files.size()) * 1000);
            for (int index = 0; index < files.size(); ++index) {
                if (cancelled->load())
                    return ImportResult {};
                const auto &file = files.at(index);
                const auto label = tr("Importing %1 of %2: %3").arg(index + 1).arg(files.size()).arg(file.name);
                promise.setProgressValueAndText(index * 1000, label);
                long double bytes = 0;
                const auto progress = [&](qint64 delta) {
                    bytes += delta;
                    if (file.size > 0) {
                        const int value = int(qMin<long double>(999, bytes / (2.L * file.size) * 1000));
                        promise.setProgressValueAndText(index * 1000 + value,
                            tr("%1 (%2%)").arg(label).arg(value / 10));
                    } else if (delta > 0) {
                        const auto mib = qint64(bytes / (1024 * 1024));
                        promise.setProgressValueAndText(index * 1000, tr("%1 (%2 MiB processed)").arg(label).arg(mib));
                    }
                    return !cancelled->load();
                };
                const bool keep = mode == EditorPlatformBackend::MediaFileImportMode::KeepInPlace
                    && !file.localPath.isEmpty();
                if (keep) {
                    auto current = file;
                    QString error;
                    if (!AndroidPlatformServices::describeInputFile(&current, &error)
                        || current.localPath != file.localPath || current.size != file.size)
                        return ImportResult { {}, tr("The original file %1 is no longer directly accessible.").arg(file.name) };
                }
                const auto imported = keep ? store->referenceFile(file.localPath)
                    : store->importSource([&file] { return AndroidPlatformServices::openInputFile(file); },
                                          file.name, file.mediaType, file.size, {}, progress);
                if (!imported)
                    return ImportResult { {}, tr("Could not import %1: %2").arg(file.name, imported.error) };
                result.files.append(imported.value);
                promise.setProgressValue(index * 1000 + 1000);
            }
            return result;
        }, [this](ImportResult result) {
            if (cancelled_->load())
                finish({}, {}, true);
            else
                finish(std::move(result.files), std::move(result.error));
        }, [this](const QString &text) {
            progressText_ = text;
            emit changed();
        });
    });
}

void MobileMediaImporter::cancel()
{
    if (!cancelled_)
        return;
    cancelled_->store(true);
    if (choiceId_)
        dialogs_->cancel(choiceId_);
}

void MobileMediaImporter::finish(QList<MediaReference> files, QString error, bool cancelled)
{
    auto completion = std::move(completion_);
    cancelled_.reset();
    choiceId_ = 0;
    files_.clear();
    progressText_.clear();
    // Install the result into its target before notifying navigation that
    // another queued share may take ownership of the editor.
    completion(std::move(files), std::move(error), cancelled);
    emit changed();
}

} // namespace AnyKeep
