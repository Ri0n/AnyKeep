#include "localwhisperplugin.h"
#include "models.h"
#include "modelmanager.h"
#include "speechpcm.h"

#include <QAudioDecoder>
#include <QBuffer>
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <memory>
#include <whisper.h>

namespace AnyKeep {
#ifdef ANYKEEP_WHISPER_DISPATCH
namespace LocalSpeech {
bool ensureCpuBackend();
}
#endif
namespace {
using namespace LocalSpeech;

const auto modelKey = QStringLiteral("localwhisper/model");
const auto promptKey = QStringLiteral("localwhisper/initial-prompt");
const auto detectKey = QStringLiteral("localwhisper/detect-language");

struct Result {
    QString text;
    QString error;
};

class Job final : public SpeechRecognitionJob {
    Q_DECLARE_TR_FUNCTIONS(AnyKeep::LocalWhisperJob)
public:
    Job(QObject *owner, ManagedModel *model, SpeechRecognitionAudio audio, const QString &language)
        : SpeechRecognitionJob(owner), model_(model), audio_(std::move(audio)),
          language_(recognitionLanguage(model->spec.id, QSettings().value(detectKey, true).toBool(), language)),
          prompt_(QSettings().value(promptKey).toString().trimmed().toUtf8())
    {
        QTimer::singleShot(0, this, &Job::start);
    }

    ~Job() override
    {
        cancel();
        delete decoder_;
    }
    void cancel() override
    {
        if (stopped_)
            return;
        stopped_ = true;
        if (decoder_)
            decoder_->stop();
        if (worker_)
            worker_->requestInterruption();
    }

private:
    void fail(const QString &message)
    {
        if (stopped_)
            return;
        cancel();
        emit failed(message);
    }

    void start()
    {
        if (stopped_)
            return;
        if (audio_.data.isEmpty() || audio_.durationMs > SpeechPcm::MaxSeconds * 1000)
            return fail(tr("Select a recording up to ten minutes long."));
        if (audio_.format == QLatin1String("encoded")) {
            source_.setData(audio_.data);
            source_.open(QIODevice::ReadOnly);
            decoder_ = new QAudioDecoder(this);
            connect(decoder_, &QAudioDecoder::bufferReady, this, [this] {
                if (!stopped_ && !pcm_.append(decoder_->read()))
                    fail(tr("Unsupported audio or recording longer than ten minutes."));
            });
            connect(decoder_, qOverload<QAudioDecoder::Error>(&QAudioDecoder::error), this,
                    [this](QAudioDecoder::Error) { fail(tr("Could not decode the recording.")); });
            connect(decoder_, &QAudioDecoder::finished, this, &Job::prepare);
            decoder_->setSourceDevice(&source_);
            decoder_->start();
            return;
        }
        QAudioFormat format;
        format.setSampleRate(audio_.sampleRate);
        format.setChannelCount(audio_.channels);
        if (audio_.bitsPerSample == 16)
            format.setSampleFormat(QAudioFormat::Int16);
        else if (audio_.bitsPerSample == 8)
            format.setSampleFormat(QAudioFormat::UInt8);
        else if (audio_.bitsPerSample == 32)
            format.setSampleFormat(audio_.format == QLatin1String("audio/f32") ? QAudioFormat::Float : QAudioFormat::Int32);
        if (!format.isValid() || !pcm_.append(QAudioBuffer(audio_.data, format)))
            return fail(tr("Unsupported microphone format."));
        prepare();
    }

    void prepare()
    {
        if (stopped_)
            return;
        samples_ = pcm_.take();
        if (samples_.isEmpty())
            return fail(tr("No audio to recognize."));
        connect(model_, &ManagedModel::progressChanged, this, [this] {
            if (!stopped_ && model_->downloading())
                emit statusChanged(model_->status());
        });
        model_->ensure(this, [this](const QString &error) {
            if (stopped_)
                return;
            if (!error.isEmpty())
                return fail(error);
            recognize();
        });
        if (!stopped_ && model_->downloading())
            emit statusChanged(model_->status());
    }

    static Result run(const ModelSpec &model, const QVector<float> &samples, const QByteArray &language,
                      const QByteArray &prompt)
    {
#ifdef ANYKEEP_WHISPER_DISPATCH
        if (!ensureCpuBackend())
            return { {}, tr("Cannot load the Whisper CPU backend. Check the installation.") };
#endif
        QElapsedTimer timer;
        timer.start();
        const auto &asset = model.files.first();
        QFile file(QDir(model.directory).filePath(asset.name));
        if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > asset.maxBytes)
            return { {}, tr("Cannot read the speech model.") };
        const auto size = file.size();
        auto *mapped = file.map(0, size);
        if (!mapped)
            return { {}, tr("Cannot load the speech model. Try a smaller model.") };
        if (QThread::currentThread()->isInterruptionRequested())
            return {};
        auto config = whisper_context_default_params();
        config.use_gpu = false;
        std::unique_ptr<whisper_context, decltype(&whisper_free)> context(
            whisper_init_from_buffer_with_params(mapped, size_t(size), config), &whisper_free);
        file.unmap(mapped);
        if (!context)
            return { {}, tr("Cannot load the speech model. Try a smaller model.") };
        const auto loadMs = timer.restart();
        auto params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        params.n_threads = qBound(1, QThread::idealThreadCount() - 1, 4);
        params.no_context = true;
        params.initial_prompt = prompt.isEmpty() ? nullptr : prompt.constData();
        params.print_progress = params.print_realtime = params.print_timestamps = params.print_special = false;
        params.language = !language.isEmpty() && language != "auto" && whisper_lang_id(language.constData()) >= 0
            ? language.constData() : "auto";
        params.abort_callback_user_data = QThread::currentThread();
        params.abort_callback = [](void *owner) { return static_cast<QThread *>(owner)->isInterruptionRequested(); };
        qInfo() << "Local Whisper:" << model.id << "audio-ms=" << samples.size() * 1000 / SpeechPcm::Rate
                << "threads=" << params.n_threads << "language=" << params.language
                << "load-ms=" << loadMs;
        const int result = whisper_full(context.get(), params, samples.constData(), int(samples.size()));
        qInfo() << "Local Whisper inference-ms=" << timer.elapsed() << "result=" << result;
#ifndef QT_NO_DEBUG
        whisper_print_timings(context.get());
#endif
        if (result != 0)
            return { {}, tr("Local speech recognition failed.") };
        QString text;
        for (int i = 0; i < whisper_full_n_segments(context.get()); ++i)
            text += QString::fromUtf8(whisper_full_get_segment_text(context.get(), i));
        return { text.trimmed(), {} };
    }

    void recognize()
    {
        emit statusChanged(tr("Recognizing speech on this device…"));
        auto result = std::make_shared<Result>();
        // A worker holds only value snapshots. Cancellation detaches the UI;
        // plugin shutdown waits for native code before unloading the library.
        auto *thread = QThread::create([result, model = model_->spec, samples = samples_, language = language_,
                                        prompt = prompt_] {
            *result = run(model, samples, language, prompt);
        });
        worker_ = thread;
        connect(thread, &QThread::finished, this, [this, result] {
            worker_.clear();
            if (stopped_)
                return;
            if (!result->error.isEmpty())
                return fail(result->error);
            stopped_ = true;
            emit finished(result->text);
        });
        model_->startWorker(thread);
    }

    ManagedModel *model_;
    SpeechRecognitionAudio audio_;
    QByteArray language_;
    QByteArray prompt_;
    SpeechPcm pcm_;
    QVector<float> samples_;
    QBuffer source_;
    QAudioDecoder *decoder_ = nullptr;
    QPointer<QThread> worker_;
    bool stopped_ = false;
};

class Preferences final : public ModelSettings {
    Q_DECLARE_TR_FUNCTIONS(AnyKeep::LocalWhisperSettings)
public:
    Preferences(QObject *parent, ModelManager *manager)
        : ModelSettings(manager, tr("Speech model"),
                        tr("Downloaded from Hugging Face on first use. Larger models need more memory. Audio stays on this device."),
                        parent)
    {
        QSettings settings;
        addField({ QStringLiteral("detect"), tr("Detect spoken language"),
                   tr("Multilingual models use the system language when disabled. Russian models always use Russian."), Boolean, settings.value(detectKey, true) });
        addInstalledField();
        addField({ QStringLiteral("prompt"), tr("Recognition context"),
                   tr("Give examples of names and terms as you want them written. Leave empty for standard recognition."),
                   Multiline, settings.value(promptKey, QString()).toString() });
    }

private:
    bool applyValues(const QVariantMap &values, QString *error) override
    {
        if (!ModelSettings::applyValues(values, error))
            return false;
        QSettings settings;
        settings.setValue(promptKey, values.value(QStringLiteral("prompt")).toString());
        settings.setValue(detectKey, values.value(QStringLiteral("detect")).toBool());
        return true;
    }
};

} // namespace

LocalWhisperPlugin::LocalWhisperPlugin(QObject *parent)
    : QObject(parent), manager_(new ModelManager(modelKey, LocalSpeech::models(), this)) {}
LocalWhisperPlugin::~LocalWhisperPlugin() { shutdown(); }
void LocalWhisperPlugin::setHost(PluginHostInterface *) {}
bool LocalWhisperPlugin::initialize()
{
    active_ = true;
    return true;
}
void LocalWhisperPlugin::shutdown()
{
    active_ = false;
    for (auto *job : findChildren<SpeechRecognitionJob *>(QString(), Qt::FindDirectChildrenOnly))
        job->cancel();
    manager_->shutdown();
}
QString LocalWhisperPlugin::tooltip() const { return tr("Offline speech recognition without an API key"); }
QUrl LocalWhisperPlugin::settingsComponent() const { return QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")); }
SettingsController *LocalWhisperPlugin::createSettingsController(QObject *parent) { return new Preferences(parent, manager_); }

bool LocalWhisperPlugin::isSpeechRecognitionReady() const { return active_; }
SpeechRecognitionCapabilities LocalWhisperPlugin::speechRecognitionCapabilities() const
{
    SpeechRecognitionCapabilities caps;
    caps.supportsOneShot = true;
    caps.supportsPunctuation = true;
    caps.maxOneShotDurationMs = 120000;
    caps.encodedAudioMediaTypes = { QStringLiteral("audio/mp4"), QStringLiteral("audio/mpeg"),
                                   QStringLiteral("audio/wav"), QStringLiteral("audio/ogg"),
                                   QStringLiteral("audio/webm"), QStringLiteral("audio/flac") };
    return caps;
}
SpeechRecognitionUsageStats LocalWhisperPlugin::speechRecognitionUsageStats() const { return {}; }
SpeechRecognitionJob *LocalWhisperPlugin::recognizeSpeech(const SpeechRecognitionAudio &audio,
                                                         const SpeechRecognitionRequest &request)
{
    return active_ ? new Job(this, manager_->current(), audio, request.language) : nullptr;
}
} // namespace AnyKeep
