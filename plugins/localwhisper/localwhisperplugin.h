#ifndef LOCALWHISPERPLUGIN_H
#define LOCALWHISPERPLUGIN_H

#include <QNetworkAccessManager>
#include <QPointer>

#include "anykeepplugininterface.h"
#include "bundledplugininterface.h"
#include "settingsproviderinterface.h"
#include "speechrecognitionprovider.h"

namespace AnyKeep {

class LocalWhisperPlugin : public QObject,
                            public PluginInterface,
                            public RegularPluginInterface,
                            public PluginOptionsTooltipInterface,
                            public SettingsProviderInterface,
                            public SpeechRecognitionProviderInterface,
                            public OnDeviceSpeechInterface,
                            public BundledPluginInterface {
    Q_OBJECT
#ifndef ANYKEEP_BUNDLED_PLUGIN_BUILD
#include "localwhisper_plugin_metadata.inc"
#endif
    Q_INTERFACES(AnyKeep::PluginInterface AnyKeep::RegularPluginInterface AnyKeep::PluginOptionsTooltipInterface
                     AnyKeep::SettingsProviderInterface AnyKeep::SpeechRecognitionProviderInterface
                                                        AnyKeep::OnDeviceSpeechInterface AnyKeep::BundledPluginInterface)
public:
    explicit LocalWhisperPlugin(QObject *parent = nullptr);
    ~LocalWhisperPlugin() override;
    void setHost(PluginHostInterface *host) override;

    bool initialize() override;
    void shutdown() override;

    QString             tooltip() const override;
    QUrl                settingsComponent() const override;
    SettingsController *createSettingsController(QObject *parent) override;

    bool                          isSpeechRecognitionReady() const override;
    SpeechRecognitionCapabilities speechRecognitionCapabilities() const override;
    SpeechRecognitionUsageStats   speechRecognitionUsageStats() const override;
    SpeechRecognitionJob         *recognizeSpeech(const SpeechRecognitionAudio   &audio,
                                                  const SpeechRecognitionRequest &request) override;

    bool downloading() const { return download_ != nullptr; }
    double downloadFraction() const { return downloadFraction_; }
    QString downloadStatus() const { return downloadStatus_; }
    void startDownload(const QString &modelId);
    void cancelDownload();

signals:
    void downloadChanged();
    void downloadProgress(const QString &status);

private:
    void finishDownload(const QString &error);

    QNetworkAccessManager network_;
    SpeechRecognitionJob *download_ = nullptr;
    QString downloadStatus_;
    double downloadFraction_ = -1;
    bool active_ = false;
};

} // namespace AnyKeep

#endif
