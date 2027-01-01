#pragma once

#include "anykeepplugininterface.h"
#include "bundledplugininterface.h"
#include "common/modeldownload.h"
#include "settingsproviderinterface.h"
#include "speechrecognitionprovider.h"
#include <atomic>

namespace AnyKeep {

class PunctuationPlugin final : public QObject, public PluginInterface, public RegularPluginInterface,
                                public SettingsProviderInterface, public PunctuationProviderInterface,
                                public BundledPluginInterface {
    Q_OBJECT
#ifndef ANYKEEP_BUNDLED_PLUGIN_BUILD
#include "punctuation_plugin_metadata.inc"
#endif
    Q_INTERFACES(AnyKeep::PluginInterface AnyKeep::RegularPluginInterface AnyKeep::SettingsProviderInterface
                 AnyKeep::PunctuationProviderInterface AnyKeep::BundledPluginInterface)
public:
    explicit PunctuationPlugin(QObject *parent = nullptr) : QObject(parent) {}
    ~PunctuationPlugin() override;
    void setHost(PluginHostInterface *) override {}
    bool initialize() override;
    void shutdown() override;
    QUrl settingsComponent() const override;
    SettingsController *createSettingsController(QObject *parent) override;
    SpeechRecognitionJob *restorePunctuation(const QString &text) override;

    void manageModel();
    void ensureModel();
    bool downloading() const { return downloading_; }
    double progress() const { return progress_; }
    QString status() const { return status_; }
    bool inUse() const { return workers_ > 0; }
    void run(SpeechRecognitionJob *job, const QString &text, const std::shared_ptr<std::atomic_bool> &cancelled);

signals:
    void modelChanged();
    void progressChanged();
    void downloadFinished(bool success);

private:
    void fetchNext();
    void complete(bool success, const QString &message);
    bool active_ = false;
    bool downloading_ = false;
    int workers_ = 0;
    double progress_ = -1;
    QString status_;
    QNetworkAccessManager network_;
    ModelDownload transfer_;
};

} // namespace AnyKeep
