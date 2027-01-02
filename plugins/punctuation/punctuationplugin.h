#pragma once

#include "anykeepplugininterface.h"
#include "bundledplugininterface.h"
#include "settingsproviderinterface.h"
#include "speechrecognitionprovider.h"
#include <QList>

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
    explicit PunctuationPlugin(QObject *parent = nullptr);
    ~PunctuationPlugin() override;
    void setHost(PluginHostInterface *) override {}
    bool initialize() override;
    void shutdown() override;
    QUrl settingsComponent() const override;
    SettingsController *createSettingsController(QObject *parent) override;
    SpeechRecognitionJob *restorePunctuation(const QString &text) override;

private:
    bool active_ = false;
    QList<class PunctuationModel *> models_;
};

} // namespace AnyKeep
