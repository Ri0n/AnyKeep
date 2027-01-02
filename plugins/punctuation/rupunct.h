#pragma once

#include <QHash>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>
#include <QVector>
#include <utility>

namespace AnyKeep::RuPunct {

inline bool applicable(const QString &text)
{
    static const QRegularExpression russian(QStringLiteral("[А-Яа-яЁё]"));
    return russian.match(text).hasMatch();
}

// The network predicts a class for the first subtoken of each word. Never
// reconstruct the user's text from the lowercased WordPiece input.
inline QString suffix(const QString &label)
{
    static const QHash<QString, QString> marks {
        { QStringLiteral("PERIOD"), QStringLiteral(".") }, { QStringLiteral("COMMA"), QStringLiteral(",") },
        { QStringLiteral("QUESTION"), QStringLiteral("?") }, { QStringLiteral("VOSKL"), QStringLiteral("!") },
        { QStringLiteral("DVOETOCHIE"), QStringLiteral(":") }, { QStringLiteral("PERIODCOMMA"), QStringLiteral(";") },
        { QStringLiteral("DEFIS"), QStringLiteral("-") }, { QStringLiteral("TIRE"), QStringLiteral(" —") },
        { QStringLiteral("MNOGOTOCHIE"), QStringLiteral("...") }, { QStringLiteral("QUESTIONVOSKL"), QStringLiteral("?!") }
    };
    return marks.value(label.section(QLatin1Char('_'), -1));
}

inline QString render(const QString &word, const QString &label)
{
    // Preserve identifiers, existing punctuation and mixed-case spellings.
    QString result = word;
    if (result.isEmpty() || result.contains(QStringLiteral("://")) || result.contains(QLatin1Char('@')))
        return result;
    if (label.startsWith(QStringLiteral("UPPER_")) && result.at(0).script() == QChar::Script_Cyrillic
        && result == result.toLower())
        result[0] = result.at(0).toUpper();
    if (result.at(result.size() - 1).isLetterOrNumber() || result.endsWith(QStringLiteral("++")) || result.endsWith(QLatin1Char('#')))
        result += suffix(label);
    return result;
}

struct Word {
    qsizetype start;
    qsizetype length;
    QVector<qint64> ids;
};

class Tokenizer {
public:
    explicit Tokenizer(const QJsonObject &json)
    {
        const auto model = json.value(QStringLiteral("model")).toObject();
        const auto vocab = model.value(QStringLiteral("vocab")).toObject();
        for (auto it = vocab.begin(); it != vocab.end(); ++it)
            vocab_.insert(it.key(), it.value().toInt(-1));
        cls = vocab_.value(QStringLiteral("[CLS]"), -1);
        sep = vocab_.value(QStringLiteral("[SEP]"), -1);
        unk = vocab_.value(QStringLiteral("[UNK]"), -1);
    }
    bool valid() const { return cls >= 0 && sep >= 0 && unk >= 0; }

    QVector<Word> encode(const QString &text) const
    {
        static const QRegularExpression words(QStringLiteral("\\S+"));
        static const QRegularExpression parts(QStringLiteral("[\\p{L}\\p{N}\\p{M}]+|[^\\p{L}\\p{N}\\p{M}]"));
        QVector<Word> result;
        auto matches = words.globalMatch(text);
        while (matches.hasNext()) {
            const auto match = matches.next();
            Word word { match.capturedStart(), match.capturedLength(), {} };
            if (word.length <= 100) {
                const QString lower = match.captured().toLower();
                auto tokens = parts.globalMatch(lower);
                while (tokens.hasNext())
                    appendPieces(tokens.next().captured(), word.ids);
            }
            if (word.ids.isEmpty())
                word.ids.append(unk);
            result.append(std::move(word));
        }
        return result;
    }

    int cls, sep, unk;

private:
    void appendPieces(const QString &token, QVector<qint64> &ids) const
    {
        const auto original = ids.size();
        for (qsizetype begin = 0; begin < token.size();) {
            qsizetype end = token.size();
            for (; end > begin; --end) {
                auto piece = token.mid(begin, end - begin);
                if (begin)
                    piece.prepend(QStringLiteral("##"));
                const auto it = vocab_.constFind(piece);
                if (it != vocab_.cend()) {
                    ids.append(it.value());
                    break;
                }
            }
            if (end == begin) {
                ids.resize(original);
                ids.append(unk);
                return;
            }
            begin = end;
        }
    }
    QHash<QString, int> vocab_;
};

} // namespace AnyKeep::RuPunct
