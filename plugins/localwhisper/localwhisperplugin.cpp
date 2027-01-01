#include "localwhisperplugin.h"
#include "models.h"
#include "settingscontroller.h"
#include "speechpcm.h"

#include <QAudioDecoder>
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QSaveFile>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <memory>
#include <whisper.h>

namespace AnyKeep {
namespace {
using namespace LocalSpeech;

const auto modelKey = QStringLiteral("localwhisper/model");
const auto promptKey = QStringLiteral("localwhisper/initial-prompt");
const auto detectKey = QStringLiteral("localwhisper/detect-language");

struct Result {
    QString text;
    QString error;
    bool invalidFile = false;
};

class Job final : public SpeechRecognitionJob {
    Q_DECLARE_TR_FUNCTIONS(AnyKeep::LocalWhisperJob)
public:
    Job(QObject *owner, QNetworkAccessManager *network, SpeechRecognitionAudio audio, const QString &language)
        : SpeechRecognitionJob(owner), network_(network), audio_(std::move(audio)),
          model_(byId(QSettings().value(modelKey).toString())),
          language_(QSettings().value(detectKey, true).toBool() ? QByteArray("auto")
                    : language.left(2).toLower().toLatin1()),
          prompt_(QSettings().value(promptKey).toString().trimmed().toUtf8())
    {
        QTimer::singleShot(0, this, &Job::start);
    }

    Job(QObject *owner, QNetworkAccessManager *network, const Model &model)
        : SpeechRecognitionJob(owner), network_(network), model_(model), downloadOnly_(true)
    {
        QTimer::singleShot(0, this, [this] {
            if (!stopped_)
                download();
        });
    }

    static QString downloadLabel(const Model &model) { return tr("Downloading %1…").arg(model.label); }

    double downloadFraction() const { return downloadFraction_; }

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
        if (reply_) {
            auto *reply = reply_.data();
            reply_.clear();
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
        output_.reset();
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
        if (QFileInfo(model_.path()).isFile())
            recognize();
        else
            download();
    }

    void download()
    {
        if (!QDir().mkpath(QFileInfo(model_.path()).absolutePath()))
            return fail(tr("Cannot create the speech model folder."));
        output_ = std::make_unique<QSaveFile>(model_.path());
        if (!output_->open(QIODevice::WriteOnly))
            return fail(tr("Cannot save the speech model."));
        attemptedDownload_ = true;
        QNetworkRequest request(model_.url());
        request.setTransferTimeout(60000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
        reply_ = network_->get(request);
        reply_->setReadBufferSize(512 * 1024);
        emit statusChanged(downloadLabel(model_));
        connect(reply_, &QIODevice::readyRead, this, &Job::drain);
        connect(reply_, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64 total) {
            if (total > 0 && received >= 0) {
                downloadFraction_ = qMin(1.0, double(received) / double(total));
                emit statusChanged(tr("Downloading %1 — %2%").arg(model_.label).arg(received * 100 / total));
            } else if (downloadFraction_ >= 0) {
                downloadFraction_ = -1;
                emit statusChanged(downloadLabel(model_));
            }
        });
        connect(reply_, &QNetworkReply::finished, this, [this] {
            if (!reply_ || reply_->error() != QNetworkReply::NoError
                || reply_->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
                return fail(tr("Model download failed. Check the connection and try again."));
            drain();
            if (stopped_)
                return;
            reply_->deleteLater();
            reply_.clear();
            if (digest_.result().toHex() != model_.sha256)
                return fail(tr("The downloaded model failed verification."));
            if (!output_->commit())
                return fail(tr("Cannot save the speech model."));
            output_.reset();
            if (downloadOnly_) {
                stopped_ = true;
                emit finished({});
                return;
            }
            recognize();
        });
    }

    void drain()
    {
        while (reply_ && reply_->bytesAvailable() > 0) {
            const auto data = reply_->read(256 * 1024);
            if (data.isEmpty() || output_->pos() + data.size() > model_.maxBytes
                || output_->write(data) != data.size())
                return fail(tr("Cannot save the speech model."));
            digest_.addData(data);
        }
    }

    static Result run(const Model &model, const QVector<float> &samples, const QByteArray &language,
                      const QByteArray &prompt)
    {
        QElapsedTimer timer;
        timer.start();
        QFile file(model.path());
        if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > model.maxBytes)
            return { {}, tr("Cannot read the speech model."), true };
        const auto size = file.size();
        auto *mapped = file.map(0, size);
        if (!mapped)
            return { {}, tr("Cannot load the speech model. Try a smaller model.") };
        const QByteArrayView bytes(reinterpret_cast<const char *>(mapped), qsizetype(size));
        if (QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() != model.sha256)
            return { {}, tr("The downloaded model failed verification."), true };
        if (QThread::currentThread()->isInterruptionRequested())
            return {};
        const auto verifyMs = timer.restart();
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
                << "verify-ms=" << verifyMs << "load-ms=" << loadMs;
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
        auto *thread = QThread::create([result, model = model_, samples = samples_, language = language_,
                                        prompt = prompt_] {
            *result = run(model, samples, language, prompt);
        });
        worker_ = thread;
        thread->setParent(parent());
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        connect(thread, &QThread::finished, this, [this, result] {
            worker_.clear();
            if (stopped_)
                return;
            if (result->invalidFile && !attemptedDownload_)
                return download();
            if (!result->error.isEmpty())
                return fail(result->error);
            stopped_ = true;
            emit finished(result->text);
        });
        thread->start();
    }

    QNetworkAccessManager *network_;
    SpeechRecognitionAudio audio_;
    Model model_;
    QByteArray language_;
    QByteArray prompt_;
    SpeechPcm pcm_;
    QVector<float> samples_;
    QBuffer source_;
    QAudioDecoder *decoder_ = nullptr;
    QPointer<QNetworkReply> reply_;
    std::unique_ptr<QSaveFile> output_;
    QCryptographicHash digest_ { QCryptographicHash::Sha256 };
    QPointer<QThread> worker_;
    double downloadFraction_ = -1;
    bool downloadOnly_ = false;
    bool attemptedDownload_ = false;
    bool stopped_ = false;
};

class Preferences final : public SettingsController {
    Q_DECLARE_TR_FUNCTIONS(AnyKeep::LocalWhisperSettings)
public:
    Preferences(QObject *parent, LocalWhisperPlugin *plugin) : SettingsController(parent), plugin_(plugin)
    {
        QSettings settings;
        QVariantList choices;
        for (const auto &model : models())
            choices.append(model.label);
        addField({ QStringLiteral("model"), tr("Speech model"),
                   tr("Downloaded from Hugging Face on first use. Larger models need more memory. Audio stays on this device."),
                   Choice, byId(settings.value(modelKey).toString()).label, choices });
        addField({ QStringLiteral("detect"), tr("Detect spoken language"),
                   tr("When disabled, use the system language."), Boolean, settings.value(detectKey, true) });
        addField({ QStringLiteral("installed"), tr("Downloaded models"), {}, ReadOnly });
        addField({ QStringLiteral("prompt"), tr("Recognition context"),
                   tr("Give examples of names and terms as you want them written. Leave empty for standard recognition."),
                   Multiline, settings.value(promptKey, QString()).toString() });
        status_ = plugin->downloadStatus();
        refreshModels();
        connect(plugin, &LocalWhisperPlugin::downloadProgress, this, [this](const QString &status) {
            setStatus(status);
            emit dataChanged(index(ModelRow), index(ModelRow), { FieldProgressRole });
        });
        connect(plugin, &LocalWhisperPlugin::downloadChanged, this, [this] {
            setStatus(plugin_->downloadStatus());
            emit dataChanged(index(ModelRow), index(ModelRow), { FieldProgressRole });
            refreshModels();
        });
        connect(this, &SettingsController::fieldActionRequested, this, [this](int row) {
            if (row != ModelRow || !plugin_)
                return;
            if (plugin_->downloading()) {
                plugin_->cancelDownload();
                return;
            }
            const auto *model = selected();
            if (!model)
                return;
            // A first-use download may have completed since the button was rendered.
            const bool installed = installed_.contains(model->label);
            if (installed != QFileInfo(model->path()).isFile()) {
                setStatus({});
                refreshModels();
                return;
            }
            if (installed) {
                QFile file(model->path());
                setStatus(file.remove() ? QString() : tr("Cannot delete the speech model: %1").arg(file.errorString()));
                refreshModels();
                return;
            }
            plugin_->startDownload(model->id);
        });
        connect(this, &SettingsController::dataChanged, this,
                [this](const QModelIndex &first, const QModelIndex &, const QList<int> &roles) {
            if (first.row() == ModelRow && roles.contains(FieldValueRole)) {
                if (!plugin_ || !plugin_->downloading())
                    setStatus({});
                refreshModels();
            }
        });
    }

    QVariant data(const QModelIndex &idx, int role) const override
    {
        if (idx.row() == ModelRow && role == FieldProgressRole && plugin_ && plugin_->downloading())
            return plugin_->downloadFraction();
        if (idx.row() == ModelRow && role == FieldActionRole) {
            const auto *model = selected();
            const bool installed = model && installed_.contains(model->label);
            const auto label = installed ? tr("Delete") : tr("Download");
            return QVariantMap {
                { QStringLiteral("text"), plugin_ && plugin_->downloading() ? tr("Cancel download") : label },
                { QStringLiteral("enabled"), plugin_ && (plugin_->downloading() || model) }
            };
        }
        if (idx.row() == ModelRow && role == DescriptionRole && !status_.isEmpty())
            return status_;
        if (idx.row() == InstalledRow && role == FieldValueRole)
            return installed_.isEmpty() ? tr("None yet") : installed_.join(QLatin1Char('\n'));
        return SettingsController::data(idx, role);
    }

private:
    enum { ModelRow, DetectRow, InstalledRow };
    QPointer<LocalWhisperPlugin> plugin_;
    QString status_;
    QStringList installed_;

    const Model *selected() const
    {
        const auto label = value(QStringLiteral("model")).toString();
        for (const auto &model : models())
            if (model.label == label)
                return &model;
        return nullptr;
    }

    void refreshModels()
    {
        QStringList installed;
        for (const auto &model : models())
            if (QFileInfo(model.path()).isFile())
                installed.append(model.label);
        if (installed_ != installed) {
            installed_ = installed;
            emit dataChanged(index(InstalledRow), index(InstalledRow), { FieldValueRole });
        }
        refreshAction();
    }

    void refreshAction() { emit dataChanged(index(ModelRow), index(ModelRow), { FieldActionRole }); }

    void setStatus(const QString &status)
    {
        if (status_ == status)
            return;
        status_ = status;
        emit dataChanged(index(ModelRow), index(ModelRow), { DescriptionRole });
    }

    bool applyValues(const QVariantMap &values, QString *) override
    {
        for (const auto &model : models()) {
            if (model.label != values.value(QStringLiteral("model")).toString())
                continue;
            QSettings settings;
            settings.setValue(modelKey, model.id);
            settings.setValue(promptKey, values.value(QStringLiteral("prompt")).toString());
            settings.setValue(detectKey, values.value(QStringLiteral("detect")).toBool());
            return true;
        }
        return false;
    }
};

} // namespace

LocalWhisperPlugin::LocalWhisperPlugin(QObject *parent) : QObject(parent) {}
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
    cancelDownload();
    for (auto *job : findChildren<SpeechRecognitionJob *>(QString(), Qt::FindDirectChildrenOnly))
        job->cancel();
    for (auto *thread : findChildren<QThread *>(QString(), Qt::FindDirectChildrenOnly)) {
        thread->requestInterruption();
        thread->wait();
    }
}
QString LocalWhisperPlugin::tooltip() const { return tr("Offline speech recognition without an API key"); }
QUrl LocalWhisperPlugin::settingsComponent() const { return QUrl(QStringLiteral("qrc:/qml/SettingsForm.qml")); }
SettingsController *LocalWhisperPlugin::createSettingsController(QObject *parent) { return new Preferences(parent, this); }

void LocalWhisperPlugin::startDownload(const QString &modelId)
{
    if (download_)
        return;
    const auto model = LocalSpeech::byId(modelId);
    if (model.id != modelId || QFileInfo(model.path()).isFile())
        return;
    auto *job = new Job(this, &network_, model);
    download_ = job;
    downloadFraction_ = -1;
    downloadStatus_ = Job::downloadLabel(model);
    connect(job, &SpeechRecognitionJob::statusChanged, this, [this, job](const QString &status) {
        downloadFraction_ = job->downloadFraction();
        downloadStatus_ = status;
        emit downloadProgress(status);
    });
    connect(download_, &SpeechRecognitionJob::failed, this, &LocalWhisperPlugin::finishDownload);
    connect(download_, &SpeechRecognitionJob::finished, this, [this] { finishDownload({}); });
    emit downloadChanged();
}

void LocalWhisperPlugin::cancelDownload()
{
    if (!download_)
        return;
    download_->cancel();
    finishDownload({});
}

void LocalWhisperPlugin::finishDownload(const QString &error)
{
    download_->deleteLater();
    download_ = nullptr;
    downloadStatus_ = error;
    emit downloadChanged();
}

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
    return active_ ? new Job(this, &network_, audio, request.language) : nullptr;
}
} // namespace AnyKeep
