#include "sonnetspellcheckprovider.h"

#include <QDebug>
#include <QElapsedTimer>
#include <QSettings>

#include <utility>

#ifdef ANYKEEP_SONNET_AVAILABLE
#include <Sonnet/Settings>
#endif

namespace AnyKeep {

SonnetSpellCheckProvider::SonnetSpellCheckProvider()
{
#ifdef ANYKEEP_SONNET_AVAILABLE
    QElapsedTimer timer;
    timer.start();
    Sonnet::Settings settings;
    auto             languages = settings.preferredLanguages();
    const auto       primary   = settings.defaultLanguage();
    languages.removeAll(QString());
    languages.removeDuplicates();
    // The first working dictionary receives personal words.
    if (!primary.isEmpty() && (languages.isEmpty() || languages.contains(primary))) {
        languages.removeAll(primary);
        languages.prepend(primary);
    }
    qInfo() << "Sonnet settings loaded in" << timer.elapsed() << "ms";

    // Copying a Sonnet speller can discard its initialized dictionary.
    spellers_.reserve(languages.size());
    for (const auto &language : std::as_const(languages)) {
        timer.restart();
        spellers_.emplace_back(language);
        if (!spellers_.back().isValid()) {
            spellers_.pop_back();
            qWarning() << "Sonnet dictionary unavailable:" << language << "after" << timer.elapsed() << "ms";
            continue;
        }
        languages_.append(language);
        qInfo() << "Sonnet dictionary loaded:" << language << "in" << timer.elapsed() << "ms";
    }
#endif
}

QString SonnetSpellCheckProvider::id() const { return QStringLiteral("sonnet"); }
QString SonnetSpellCheckProvider::displayName() const { return QStringLiteral("Sonnet"); }

bool SonnetSpellCheckProvider::isValid() const
{
#ifdef ANYKEEP_SONNET_AVAILABLE
    return enabled_ && !spellers_.empty();
#else
    return false;
#endif
}

bool SonnetSpellCheckProvider::isCorrect(const QString &word) const
{
#ifdef ANYKEEP_SONNET_AVAILABLE
    if (!enabled_)
        return true;
    for (const auto &speller : spellers_) {
        if (speller.isCorrect(word))
            return true;
    }
#endif
    return false;
}

QStringList SonnetSpellCheckProvider::suggestions(const QString &word) const
{
    QStringList result;
#ifdef ANYKEEP_SONNET_AVAILABLE
    for (const auto &speller : spellers_) {
        for (const auto &suggestion : speller.suggest(word)) {
            if (!result.contains(suggestion))
                result.append(suggestion);
            if (result.size() >= 12)
                return result;
        }
    }
#endif
    return result;
}

void SonnetSpellCheckProvider::addToDictionary(const QString &word)
{
#ifdef ANYKEEP_SONNET_AVAILABLE
    if (!spellers_.empty())
        spellers_.front().addToPersonal(word);
#else
    Q_UNUSED(word)
#endif
}

QStringList SonnetSpellCheckProvider::languages() const { return languages_; }

void SonnetSpellCheckProvider::onDisabled(DisableMode mode)
{
    enabled_ = false;
    if (mode == DisableMode::Persistent) {
        QSettings settings;
        settings.setValue(QStringLiteral("kdeintegration/useSonnet"), false);
    }
}

} // namespace AnyKeep
