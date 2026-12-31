/*
AnyKeep - Simple note-taking application
Copyright (C) 2015 Sergei Ilinykh

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <http://www.gnu.org/licenses/>.

Contacts:
E-Mail: rion4ik@gmail.com XMPP: rion@jabber.ru
*/

#ifndef SpellCheckPlugin_H
#define SpellCheckPlugin_H

#include <QObject>
#include <memory>

#include "anykeepplugininterface.h"
#include "deintegrationinterface.h"
#include "settingsproviderinterface.h"
#include "trayinterface.h"

namespace AnyKeep {

class SpellEngineInterface;
class PluginHostInterface;
class DictionaryDownloader;

class SpellCheckPlugin : public QObject,
                         public PluginInterface,
                         public RegularPluginInterface,
                         public PluginOptionsTooltipInterface,
                         public SettingsProviderInterface {
    Q_OBJECT
#include "spellchecker_plugin_metadata.inc"
    Q_INTERFACES(AnyKeep::PluginInterface AnyKeep::RegularPluginInterface AnyKeep::PluginOptionsTooltipInterface
                                                                          AnyKeep::SettingsProviderInterface)
public:
    enum DictFlag {
        DictNone           = 0,
        DictUserSelected   = 0x1,
        DictSystemSelected = 0x2,
        DictActivated      = 0x4,
        DictInstalled      = 0x8,
        DictWritable       = 0x10, // locally installed / deletable
        DictInstalling     = 0x20, // installation in progress
    };
    Q_DECLARE_FLAGS(DictFlags, DictFlag)

    struct Dict {
        QLocale   locale;
        DictFlags flags;
        QString   unknownFile;
    };

    explicit SpellCheckPlugin(QObject *parent = 0);
    ~SpellCheckPlugin();

    // PluginInterface
    void setHost(PluginHostInterface *host) override;

    // RegularPluginInterface
    bool initialize() override;
    void shutdown() override;

    // PluginOptionsTooltipInterface
    QString tooltip() const override;

    // SettingsProviderInterface
    QUrl                settingsComponent() const override;
    SettingsController *createSettingsController(QObject *parent) override;

    SpellEngineInterface *engine() const { return sei; }

    QList<QLocale> userLanguagePreferences() const;
    QList<QLocale> systemLanguagePreferences() const;
    QList<Dict>    dictionaries() const;

    void                  removeDictionary(const QLocale &locale);
    DictionaryDownloader *download(const QLocale &locale);
    void                  applyLanguagePreferences(const QList<QLocale> &selected, bool useSystemPreferences);

signals:
    void availableDictsUpdated();

private:
    friend class SpellcheckSettingsController;
    PluginHostInterface                  *host;
    SpellEngineInterface                 *sei;
    std::shared_ptr<SpellEngineInterface> engineOwner_;
    QString                               initializationFailure_;
};

Q_DECLARE_OPERATORS_FOR_FLAGS(SpellCheckPlugin::DictFlags)

} // namespace AnyKeep

#endif // SpellCheckPlugin_H
