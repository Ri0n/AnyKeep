#include "anykeepplugininterface.h"
#include "settingscontroller.h"
#include "settingsproviderinterface.h"
#include "spellcheckprovider.h"

#include <QAbstractItemModel>
#include <QFile>
#include <QLocale>
#include <QPluginLoader>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

using namespace AnyKeep;

namespace {
class Host final : public PluginHostInterface {
public:
    QTemporaryDir directory;
    std::shared_ptr<SpellCheckProvider> provider;
    int refreshes = 0;

    QString utilsCuttedDots(const QString &text, int) override { return text; }
    NoteManager *noteManager() override { return nullptr; }
    QString anykeepDataDir() override { return directory.path(); }
    void rehighlight() override { ++refreshes; }
    bool offerSpellCheckProvider(std::shared_ptr<SpellCheckProvider> candidate) override
    {
        provider = std::move(candidate);
        return provider && provider->isValid();
    }

    bool dictionary(const QString &locale, const QByteArray &word)
    {
        QFile aff(directory.filePath(locale + ".aff"));
        QFile dic(directory.filePath(locale + ".dic"));
        return aff.open(QIODevice::WriteOnly) && aff.write("SET UTF-8\n") == 10
            && dic.open(QIODevice::WriteOnly) && dic.write("1\n" + word + '\n') == word.size() + 3;
    }
};
} // namespace

class SpellcheckPluginTest : public QObject {
    Q_OBJECT
private slots:
    void applyLanguages()
    {
        Host host;
        QVERIFY(host.directory.isValid());
        QVERIFY(host.dictionary(QStringLiteral("en_US"), "firstword"));
        QVERIFY(host.dictionary(QStringLiteral("ru_RU"), "secondword"));
        qputenv("MYSPELL_DICT_DIR", host.directory.path().toLocal8Bit());
        QCoreApplication::setOrganizationName(QStringLiteral("AnyKeepTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, host.directory.path());
        QSettings().setValue(QStringLiteral("plugins/spellchecker/langs"), QStringList { QStringLiteral("en-US") });

        QPluginLoader loader(QString::fromUtf8(SPELLCHECK_PLUGIN_PATH));
        auto *object = loader.instance();
        QVERIFY2(object, qPrintable(loader.errorString()));
        auto *plugin = qobject_cast<PluginInterface *>(object);
        auto *regular = qobject_cast<RegularPluginInterface *>(object);
        auto *settings = qobject_cast<SettingsProviderInterface *>(object);
        QVERIFY(plugin && regular && settings);
        plugin->setHost(&host);
        const auto cleanup = qScopeGuard([&] {
            regular->shutdown();
            plugin->setHost(nullptr);
            host.provider.reset();
        });
        QVERIFY(regular->initialize());
        QVERIFY(host.provider);
        QVERIFY(host.provider->isCorrect(QStringLiteral("firstword")));
        QVERIFY(!host.provider->isCorrect(QStringLiteral("secondword")));
        std::unique_ptr<SettingsController> controller(settings->createSettingsController(nullptr));
        QVERIFY(controller);
        auto *model = controller->property("dictionariesModel").value<QAbstractItemModel *>();
        QVERIFY(model);
        const auto roles = model->roleNames();
        const auto code = roles.key("localeCode", -1);
        const auto name = roles.key("displayName", -1);
        QVERIFY(code >= 0 && name >= 0);
        int english = -1, russian = -1;
        for (int row = 0; row < model->rowCount(); ++row) {
            const auto index = model->index(row, 0);
            const auto locale = QLocale(index.data(code).toString());
            if (locale.name() == QStringLiteral("en_US"))
                english = row;
            if (locale.name() == QStringLiteral("ru_RU")) {
                russian = row;
                QVERIFY(index.data(name).toString().startsWith(QStringLiteral("Русский")));
            }
        }
        QVERIFY(english >= 0 && russian >= 0);
        const int before = host.refreshes;
        QVERIFY(QMetaObject::invokeMethod(controller.get(), "setDictionarySelected", Q_ARG(int, english),
                                          Q_ARG(bool, false)));
        QVERIFY(QMetaObject::invokeMethod(controller.get(), "setDictionarySelected", Q_ARG(int, russian),
                                          Q_ARG(bool, true)));
        QCOMPARE(host.refreshes, before);
        QVERIFY(host.provider->isCorrect(QStringLiteral("firstword")));
        QVERIFY(controller->apply());
        QCOMPARE(host.refreshes, before + 1);
        QVERIFY(!host.provider->isCorrect(QStringLiteral("firstword")));
        QVERIFY(host.provider->isCorrect(QStringLiteral("secondword")));
        QVERIFY(controller->apply());
        QCOMPARE(host.refreshes, before + 1);

        QVERIFY(QMetaObject::invokeMethod(controller.get(), "setDictionarySelected", Q_ARG(int, russian),
                                          Q_ARG(bool, false)));
        QVERIFY(controller->apply());
        QCOMPARE(host.refreshes, before + 2);
        QVERIFY(!host.provider->isValid());
        QVERIFY(host.provider->isCorrect(QStringLiteral("unrecognizedword")));
    }
};

QTEST_GUILESS_MAIN(SpellcheckPluginTest)
#include "spellcheckplugin_test.moc"
