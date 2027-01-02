#include "punctuationplugin.h"
#include "inference.h"
#include "common/modeldownload.h"
#include <QSettings>
#include "rupunct.h"
#include "settingscontroller.h"

#include <QFile>
#include <exception>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

namespace AnyKeep {
namespace {
const auto modelKey = QStringLiteral("punctuation/model");
struct Asset {
    const char *name;
    const char *sha256;
    qint64 limit;
};

// Upstream manifest: ekhodzitsky/gigastt, PUNCT_FILES.
constexpr Asset russian[] = {
    { "config.json", "6924a8cf41ec2bd3a3aa73a387ae0ccd0aed253ec7cac4d2f53c7d27440891eb", 1024 * 1024 },
    { "tokenizer.json", "7ca617388c2092a3a84272025c52bbf3c6db0aee225c0351186295c0b5d3ddc6", 16 * 1024 * 1024 },
    { "rupunct_small_int8.onnx", "b105da023474d98aa13ba18953ae67b04b17bd0595034bc06030c17536893933", 40 * 1024 * 1024 }
};

#ifdef ANYKEEP_PCS
constexpr Asset multilingual[] = {
    { "spe_unigram_64k_lowercase_47lang.model", "1bc15b6e5fd80dfac9999582ce3efcad2ac1f7cf4e0e9769b329f5de9ca5af47", 2 * 1024 * 1024 },
    { "punct_cap_seg_47lang.onnx", "640d91c06b7cc5b3e065c12a7097188378aad3bc11568ff1d72c4c0a2acb0df4", 240 * 1024 * 1024 }
};
#endif

struct Model {
    QString id;
    QString label;
    QString repository;
    QList<Asset> assets;
    decltype(&RuPunct::restore) restore;
};
} // namespace

// Each model owns its transfer and workers. An editor waiting for a download
// remains bound to the model it requested even when preferences change.
class PunctuationModel final : public QObject {
    Q_OBJECT
public:
    PunctuationModel(QObject *parent, Model definition) : QObject(parent), spec(std::move(definition)) {}
    const Model spec;
    QString directory() const
    {
        return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
            + QStringLiteral("/speech-models/") + spec.id;
    }
    QString path(const Asset &asset) const { return directory() + QLatin1Char('/') + QString::fromLatin1(asset.name); }
    bool available(const Asset &asset) const
    {
        const QFileInfo file(path(asset));
        return file.isFile() && file.size() > 0 && file.size() <= asset.limit;
    }
    bool installed() const
    {
        for (const auto &asset : spec.assets)
            if (!available(asset))
                return false;
        return true;
    }
    void shutdown();
    void manageModel();
    void ensureModel();
    bool canManage() const { return workers_ == 0; }
    bool downloading() const { return downloading_; }
    double progress() const { return progress_; }
    QString status() const { return status_; }
    void run(SpeechRecognitionJob *job, const QString &text, const std::shared_ptr<std::atomic_bool> &cancelled);

signals:
    void modelChanged();
    void progressChanged();
    void downloadFinished(bool success);

private:
    void fetchNext();
    void complete(bool success, const QString &message);
    bool downloading_ = false;
    int workers_ = 0;
    double progress_ = -1;
    QString status_;
    QNetworkAccessManager network_;
    ModelDownload transfer_;
};

namespace {
PunctuationModel *current(const QList<PunctuationModel *> &models)
{
    const auto id = QSettings().value(modelKey).toString();
    for (auto *model : models)
        if (model->spec.id == id)
            return model;
    return models.first();
}

class Job final : public SpeechRecognitionJob {
public:
    Job(PunctuationModel *plugin, const QString &text) : SpeechRecognitionJob(plugin)
    {
        // Multiple editors may wait for the same plugin-owned download.
        QTimer::singleShot(0, this, [this, plugin, text] {
            if (*cancelled_)
                return;
            if (plugin->installed()) {
                plugin->run(this, text, cancelled_);
                return;
            }
            connect(plugin, &PunctuationModel::downloadFinished, this, [this, plugin, text](bool ok) {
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
    Preferences(const QList<PunctuationModel *> &models, QObject *parent) : SettingsController(parent)
    {
        QVariantList choices;
        for (auto *model : models) {
            choices.append(model->spec.label);
            models_.insert(model->spec.label, model);
            connect(model, &PunctuationModel::modelChanged, this, [this, model] {
                if (selected() == model)
                    refresh();
            });
            connect(model, &PunctuationModel::progressChanged, this, [this, model] {
                if (selected() == model)
                    emit dataChanged(index(0), index(0), { FieldProgressRole });
            });
        }
        addField({ QStringLiteral("model"), PunctuationPlugin::tr("Punctuation model"),
                   PunctuationPlugin::tr("Downloaded on first use. Text stays on this device."),
                   Choice, current(models)->spec.label, choices });
        addField({ QStringLiteral("status"), PunctuationPlugin::tr("Model status"), {}, ReadOnly });
        connect(this, &SettingsController::fieldActionRequested, this, [this](int row) {
            if (!row && selected())
                selected()->manageModel();
        });
        connect(this, &SettingsController::dataChanged, this,
                [this](const QModelIndex &first, const QModelIndex &, const QList<int> &roles) {
            if (first.row() == 0 && roles.contains(FieldValueRole))
                refresh();
        });
    }

    QVariant data(const QModelIndex &idx, int role) const override
    {
        auto *model = selected();
        if (model && idx.row() == 1 && role == FieldValueRole) {
            if (!model->status().isEmpty())
                return model->status();
            return model->installed() ? PunctuationPlugin::tr("Downloaded") : PunctuationPlugin::tr("Not downloaded");
        }
        if (model && idx.row() == 0) {
            if (role == FieldProgressRole && model->downloading())
                return model->progress();
            if (role == FieldActionRole) {
                const auto label = model->downloading() ? PunctuationPlugin::tr("Cancel download")
                    : model->installed() ? PunctuationPlugin::tr("Delete") : PunctuationPlugin::tr("Download");
                return QVariantMap { { QStringLiteral("text"), label }, { QStringLiteral("enabled"), model->canManage() } };
            }
        }
        return SettingsController::data(idx, role);
    }

private:
    PunctuationModel *selected() const { return models_.value(value(QStringLiteral("model")).toString()); }
    void refresh()
    {
        emit dataChanged(index(0), index(0), { FieldActionRole, FieldProgressRole });
        emit dataChanged(index(1), index(1), { FieldValueRole });
    }
    bool applyValues(const QVariantMap &, QString *) override
    {
        if (!selected())
            return false;
        QSettings().setValue(modelKey, selected()->spec.id);
        return true;
    }
    QHash<QString, QPointer<PunctuationModel>> models_;
};
} // namespace

PunctuationPlugin::PunctuationPlugin(QObject *parent) : QObject(parent)
{
    models_.append(new PunctuationModel(this, {
        QStringLiteral("rupunct-small-v1"), tr("RUPunct Small · Russian · 29 MB"),
        QStringLiteral("ekhodzitsky/rupunct-small-onnx"), { std::begin(russian), std::end(russian) }, RuPunct::restore }));
#ifdef ANYKEEP_PCS
    models_.append(new PunctuationModel(this, {
        QStringLiteral("pcs-47-v1"), tr("PCS Multilingual · 47 languages · 234 MB"),
        QStringLiteral("1-800-BAD-CODE/punct_cap_seg_47_language"),
        { std::begin(multilingual), std::end(multilingual) }, Pcs::restore }));
#endif
}

PunctuationPlugin::~PunctuationPlugin() { shutdown(); }

bool PunctuationPlugin::initialize()
{
    active_ = true;
    return true;
}

void PunctuationPlugin::shutdown()
{
    active_ = false;
    for (auto *model : std::as_const(models_))
        model->shutdown();
}

void PunctuationModel::shutdown()
{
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
SettingsController *PunctuationPlugin::createSettingsController(QObject *parent) { return new Preferences(models_, parent); }

SpeechRecognitionJob *PunctuationPlugin::restorePunctuation(const QString &text)
{
    if (!active_ || text.trimmed().isEmpty())
        return nullptr;
    auto *model = current(models_);
    if (model->spec.restore == RuPunct::restore && !RuPunct::applicable(text))
        return nullptr;
    return new Job(model, text);
}

void PunctuationModel::manageModel()
{
    if (workers_)
        return;
    if (downloading_)
        return complete(false, {});
    if (installed()) {
        status_.clear();
        for (const auto &asset : spec.assets)
            if (!QFile::remove(path(asset)))
                status_ = PunctuationPlugin::tr("Could not remove the punctuation model.");
        emit modelChanged();
        return;
    }
    ensureModel();
}

void PunctuationModel::ensureModel()
{
    if (downloading_)
        return;
    downloading_ = true;
    status_ = PunctuationPlugin::tr("Downloading punctuation model…");
    emit modelChanged();
    fetchNext();
}

void PunctuationModel::fetchNext()
{
    for (const auto &asset : spec.assets) {
        if (available(asset))
            continue;
        const QUrl url(QStringLiteral("https://huggingface.co/%1/resolve/main/").arg(spec.repository)
                       + QString::fromLatin1(asset.name));
        progress_ = -1;
        emit progressChanged();
        transfer_.start(network_, url, path(asset), asset.limit, QByteArray(asset.sha256),
                        [this](qint64 received, qint64 total) {
            progress_ = total > 0 ? double(received) / double(total) : -1;
            emit progressChanged();
        }, [this](ModelDownload::Result result) {
            if (result != ModelDownload::Saved)
                return complete(false, PunctuationPlugin::tr("Could not download or verify the punctuation model. Try again."));
            fetchNext();
        });
        return;
    }
    complete(true, {});
}

void PunctuationModel::complete(bool success, const QString &message)
{
    transfer_.cancel();
    downloading_ = false;
    progress_ = -1;
    status_ = message;
    emit modelChanged();
    emit downloadFinished(success);
}

void PunctuationModel::run(SpeechRecognitionJob *job, const QString &text,
                            const std::shared_ptr<std::atomic_bool> &cancelled)
{
    auto result = std::make_shared<QString>();
    auto *thread = QThread::create([result, restore = spec.restore, folder = directory(), text, cancelled] {
        try {
            *result = restore(folder, text, *cancelled);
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
                status_ = PunctuationPlugin::tr("Punctuation failed. Original text kept. Try downloading the model again.");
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

#include "punctuationplugin.moc"
