#include "punctuationplugin.h"
#include "inference.h"
#include "rupunct.h"
#include "settingscontroller.h"

#include <QFile>
#include <exception>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

namespace AnyKeep {
namespace {
struct Asset {
    const char *name;
    const char *sha256;
    qint64 limit;
};

// Upstream manifest: ekhodzitsky/gigastt, PUNCT_FILES.
constexpr Asset assets[] = {
    { "config.json", "6924a8cf41ec2bd3a3aa73a387ae0ccd0aed253ec7cac4d2f53c7d27440891eb", 1024 * 1024 },
    { "tokenizer.json", "7ca617388c2092a3a84272025c52bbf3c6db0aee225c0351186295c0b5d3ddc6", 16 * 1024 * 1024 },
    { "rupunct_small_int8.onnx", "b105da023474d98aa13ba18953ae67b04b17bd0595034bc06030c17536893933", 40 * 1024 * 1024 }
};

QString directory()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/speech-models/rupunct-small-v1");
}

QString path(const Asset &asset) { return directory() + QLatin1Char('/') + QString::fromLatin1(asset.name); }

bool available(const Asset &asset)
{
    const QFileInfo file(path(asset));
    return file.isFile() && file.size() > 0 && file.size() <= asset.limit;
}

bool installed()
{
    for (const auto &asset : assets)
        if (!available(asset))
            return false;
    return true;
}

class Job final : public SpeechRecognitionJob {
public:
    Job(PunctuationPlugin *plugin, const QString &text) : SpeechRecognitionJob(plugin)
    {
        // Multiple editors may wait for the same plugin-owned download.
        QTimer::singleShot(0, this, [this, plugin, text] {
            if (*cancelled_)
                return;
            if (installed()) {
                plugin->run(this, text, cancelled_);
                return;
            }
            connect(plugin, &PunctuationPlugin::downloadFinished, this, [this, plugin, text](bool ok) {
                if (*cancelled_)
                    return;
                if (ok)
                    plugin->run(this, text, cancelled_);
                else
                    emit failed(plugin->status());
            }, Qt::SingleShotConnection);
            emit statusChanged(PunctuationPlugin::tr("Downloading punctuation model…"));
            plugin->ensureModel();
        });
    }
    ~Job() override { cancel(); }
    void cancel() override { *cancelled_ = true; }

private:
    std::shared_ptr<std::atomic_bool> cancelled_ = std::make_shared<std::atomic_bool>(false);
};

class Preferences final : public SettingsController {
public:
    Preferences(PunctuationPlugin *plugin, QObject *parent) : SettingsController(parent), plugin_(plugin)
    {
        addField({ QStringLiteral("model"), QStringLiteral("RUPunct Small · INT8"),
                   PunctuationPlugin::tr("Restores punctuation in Russian speech locally. Downloads on first use."),
                   ReadOnly });
        connect(this, &SettingsController::fieldActionRequested, this, [this](int row) {
            if (!row && plugin_ && !plugin_->inUse())
                plugin_->manageModel();
        });
        connect(plugin, &PunctuationPlugin::modelChanged, this, [this] {
            emit dataChanged(index(0), index(0), { FieldActionRole, FieldValueRole, FieldProgressRole });
        });
        connect(plugin, &PunctuationPlugin::progressChanged, this, [this] {
            emit dataChanged(index(0), index(0), { FieldProgressRole });
        });
    }

    QVariant data(const QModelIndex &idx, int role) const override
    {
        if (idx.row() == 0 && plugin_) {
            if (role == FieldValueRole) {
                if (!plugin_->status().isEmpty())
                    return plugin_->status();
                return installed() ? PunctuationPlugin::tr("Downloaded") : PunctuationPlugin::tr("Not downloaded");
            }
            if (role == FieldProgressRole && plugin_->downloading())
                return plugin_->progress();
            if (role == FieldActionRole) {
                const auto label = plugin_->downloading() ? PunctuationPlugin::tr("Cancel download")
                    : installed() ? PunctuationPlugin::tr("Delete") : PunctuationPlugin::tr("Download");
                return QVariantMap { { QStringLiteral("text"), label }, { QStringLiteral("enabled"), !plugin_->inUse() } };
            }
        }
        return SettingsController::data(idx, role);
    }

private:
    bool applyValues(const QVariantMap &, QString *) override { return true; }
    QPointer<PunctuationPlugin> plugin_;
};
} // namespace

PunctuationPlugin::~PunctuationPlugin() { shutdown(); }

bool PunctuationPlugin::initialize()
{
    active_ = true;
    return true;
}

void PunctuationPlugin::shutdown()
{
    active_ = false;
    if (downloading_)
        complete(false, {});
    const auto jobs = findChildren<SpeechRecognitionJob *>(QString(), Qt::FindDirectChildrenOnly);
    for (auto *job : jobs) {
        job->cancel();
        emit job->failed({});
    }
    for (auto *thread : findChildren<QThread *>(QString(), Qt::FindDirectChildrenOnly))
        thread->wait();
}

QUrl PunctuationPlugin::settingsComponent() const { return QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")); }
SettingsController *PunctuationPlugin::createSettingsController(QObject *parent) { return new Preferences(this, parent); }

SpeechRecognitionJob *PunctuationPlugin::restorePunctuation(const QString &text)
{
    return active_ && RuPunct::applicable(text) ? new Job(this, text) : nullptr;
}

void PunctuationPlugin::manageModel()
{
    if (workers_)
        return;
    if (downloading_)
        return complete(false, {});
    if (installed()) {
        status_.clear();
        for (const auto &asset : assets)
            if (!QFile::remove(path(asset)))
                status_ = tr("Could not remove the punctuation model.");
        emit modelChanged();
        return;
    }
    ensureModel();
}

void PunctuationPlugin::ensureModel()
{
    if (downloading_)
        return;
    downloading_ = true;
    status_ = tr("Downloading punctuation model…");
    emit modelChanged();
    fetchNext();
}

void PunctuationPlugin::fetchNext()
{
    for (const auto &asset : assets) {
        if (available(asset))
            continue;
        const QUrl url(QStringLiteral("https://huggingface.co/ekhodzitsky/rupunct-small-onnx/resolve/main/")
                       + QString::fromLatin1(asset.name));
        progress_ = -1;
        emit progressChanged();
        transfer_.start(network_, url, path(asset), asset.limit, QByteArray(asset.sha256),
                        [this](qint64 received, qint64 total) {
            progress_ = total > 0 ? double(received) / double(total) : -1;
            emit progressChanged();
        }, [this](ModelDownload::Result result) {
            if (result != ModelDownload::Saved)
                return complete(false, tr("Could not download or verify the punctuation model. Try again."));
            fetchNext();
        });
        return;
    }
    complete(true, {});
}

void PunctuationPlugin::complete(bool success, const QString &message)
{
    transfer_.cancel();
    downloading_ = false;
    progress_ = -1;
    status_ = message;
    emit modelChanged();
    emit downloadFinished(success);
}

void PunctuationPlugin::run(SpeechRecognitionJob *job, const QString &text,
                            const std::shared_ptr<std::atomic_bool> &cancelled)
{
    auto result = std::make_shared<QString>();
    auto *thread = QThread::create([result, folder = directory(), text, cancelled] {
        try {
            *result = RuPunct::restore(folder, text, *cancelled);
        } catch (const std::exception &) {
            // Do not log runtime exceptions containing user input or paths.
        }
    });
    thread->setParent(this);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [this, guard = QPointer<SpeechRecognitionJob>(job), result, cancelled] {
        --workers_;
        if (guard && !*cancelled) {
            if (result->isEmpty()) {
                status_ = tr("Punctuation failed. Original text kept. Try downloading the model again.");
                emit guard->failed(status_);
            } else {
                status_.clear();
                emit guard->finished(*result);
            }
        }
        emit modelChanged();
    });
    ++workers_;
    thread->start();
    emit modelChanged();
}

} // namespace AnyKeep
