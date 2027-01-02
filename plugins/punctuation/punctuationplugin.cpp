#include "punctuationplugin.h"
#include "inference.h"
#include "modelmanager.h"
#include "rupunct.h"

#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>
#include <exception>

namespace AnyKeep {
namespace {
const auto russianId = QStringLiteral("rupunct-small-v1");
const auto alwaysKey = QStringLiteral("punctuation/always");

bool alreadyPunctuated(const QString &text)
{
    // A transcript can end mid-sentence. Look for boundaries anywhere, but
    // ignore dots inside versions and URLs, decimal commas and hyphens.
    static const QRegularExpression boundary(QStringLiteral(
        R"([。！？、，；]|[.!?…؟।]["'»”’)\]]*(?=\s|$)|\p{L}[,،;:](?=\s))"));
    return boundary.match(text).hasMatch();
}

// Upstream manifest: ekhodzitsky/gigastt, PUNCT_FILES.
const QList<ModelFile> russian = {
    { "config.json", "6924a8cf41ec2bd3a3aa73a387ae0ccd0aed253ec7cac4d2f53c7d27440891eb", 1024 * 1024 },
    { "tokenizer.json", "7ca617388c2092a3a84272025c52bbf3c6db0aee225c0351186295c0b5d3ddc6", 16 * 1024 * 1024 },
    { "rupunct_small_int8.onnx", "b105da023474d98aa13ba18953ae67b04b17bd0595034bc06030c17536893933", 40 * 1024 * 1024 }
};

#ifdef ANYKEEP_PCS
const QList<ModelFile> multilingual = {
    { "spe_unigram_64k_lowercase_47lang.model", "1bc15b6e5fd80dfac9999582ce3efcad2ac1f7cf4e0e9769b329f5de9ca5af47", 2 * 1024 * 1024 },
    { "punct_cap_seg_47lang.onnx", "640d91c06b7cc5b3e065c12a7097188378aad3bc11568ff1d72c4c0a2acb0df4", 240 * 1024 * 1024 }
};
#endif

QList<ModelSpec> catalog()
{
    const auto base = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/speech-models/");
    QList<ModelSpec> result {
        { russianId, PunctuationPlugin::tr("RUPunct Small · Russian · 29 MB"), base + russianId,
          QUrl(QStringLiteral("https://huggingface.co/ekhodzitsky/rupunct-small-onnx/resolve/main/")), russian }
    };
#ifdef ANYKEEP_PCS
    const auto pcsId = QStringLiteral("pcs-47-v1");
    result.append({ pcsId, PunctuationPlugin::tr("PCS Multilingual · 47 languages · 234 MB"), base + pcsId,
                    QUrl(QStringLiteral("https://huggingface.co/1-800-BAD-CODE/punct_cap_seg_47_language/resolve/main/")),
                    multilingual });
#endif
    return result;
}

class Job final : public SpeechRecognitionJob {
public:
    Job(QObject *owner, ManagedModel *model, const QString &text) : SpeechRecognitionJob(owner)
    {
        QTimer::singleShot(0, this, [this, model, text] {
            if (*cancelled_)
                return;
            model->ensure(this, [this, model, text](const QString &error) {
                if (*cancelled_)
                    return;
                if (!error.isEmpty())
                    emit failed(error);
                else
                    run(model, text);
            });
            if (model->downloading())
                emit statusChanged(model->status());
        });
    }
    ~Job() override { cancel(); }
    void cancel() override { *cancelled_ = true; }

private:
    void run(ManagedModel *model, const QString &text)
    {
        auto restore = RuPunct::restore;
#ifdef ANYKEEP_PCS
        if (model->spec.id != russianId)
            restore = Pcs::restore;
#endif
        auto result = std::make_shared<QString>();
        auto *thread = QThread::create([result, restore, folder = model->spec.directory, text, cancelled = cancelled_] {
            try {
                *result = restore(folder, text, *cancelled);
            } catch (const std::exception &) {
                // Runtime exceptions may contain user input or local file paths.
            }
        });
        connect(thread, &QThread::finished, this, [this, model, result] {
            if (*cancelled_)
                return;
            if (result->isEmpty()) {
                const auto error = PunctuationPlugin::tr("Punctuation failed. Original text kept. Try downloading the model again.");
                model->setError(error);
                emit failed(error);
            } else {
                model->setError({});
                emit finished(*result);
            }
        });
        model->startWorker(thread);
    }
    std::shared_ptr<std::atomic_bool> cancelled_ = std::make_shared<std::atomic_bool>(false);
};

class Preferences final : public ModelSettings {
public:
    Preferences(ModelManager *manager, QObject *parent)
        : ModelSettings(manager, PunctuationPlugin::tr("Punctuation model"),
                        PunctuationPlugin::tr("Downloaded on first use. Text stays on this device."), parent)
    {
        const auto automatic = PunctuationPlugin::tr("Automatic");
        const auto always = PunctuationPlugin::tr("Always");
        addField({ QStringLiteral("mode"), PunctuationPlugin::tr("Restore punctuation"),
                   PunctuationPlugin::tr("Automatic skips transcripts that already contain punctuation."),
                   Choice, QSettings().value(alwaysKey, false).toBool() ? always : automatic, { automatic, always } });
        addInstalledField();
    }

private:
    bool applyValues(const QVariantMap &values, QString *error) override
    {
        if (!ModelSettings::applyValues(values, error))
            return false;
        QSettings().setValue(alwaysKey, values.value(QStringLiteral("mode")).toString() == PunctuationPlugin::tr("Always"));
        return true;
    }
};
} // namespace

PunctuationPlugin::PunctuationPlugin(QObject *parent)
    : QObject(parent), manager_(new ModelManager(QStringLiteral("punctuation/model"), catalog(), this)) {}

PunctuationPlugin::~PunctuationPlugin() { shutdown(); }

bool PunctuationPlugin::initialize()
{
    active_ = true;
    return true;
}

void PunctuationPlugin::shutdown()
{
    active_ = false;
    const auto jobs = findChildren<SpeechRecognitionJob *>(QString(), Qt::FindDirectChildrenOnly);
    for (auto *job : jobs) {
        job->cancel();
        emit job->failed({});
    }
    manager_->shutdown();
}

QUrl PunctuationPlugin::settingsComponent() const { return QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")); }
SettingsController *PunctuationPlugin::createSettingsController(QObject *parent) { return new Preferences(manager_, parent); }

SpeechRecognitionJob *PunctuationPlugin::restorePunctuation(const QString &text)
{
    if (!active_ || text.trimmed().isEmpty())
        return nullptr;
    if (!QSettings().value(alwaysKey, false).toBool() && alreadyPunctuated(text))
        return nullptr;
    auto *model = manager_->current();
    if (model->spec.id == russianId && !RuPunct::applicable(text))
        return nullptr;
    return new Job(this, model, text);
}

} // namespace AnyKeep
