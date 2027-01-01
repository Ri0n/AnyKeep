#pragma once

#include <QByteArray>
#include <QDir>
#include <QStandardPaths>
#include <QString>
#include <QUrl>

namespace AnyKeep::LocalSpeech {

struct Model {
    QString id;
    QString label;
    QByteArray sha256;
    qint64 maxBytes;

    QString fileName() const { return QStringLiteral("ggml-") + id + QStringLiteral(".bin"); }
    QUrl url() const
    {
        return QUrl(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/") + fileName());
    }
    QString path() const
    {
        return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
            + QStringLiteral("/speech-models/") + fileName();
    }
};

inline const QList<Model> &models()
{
    // Multilingual models only. New or changed upstream weights need a reviewed digest.
    static const QList<Model> catalog {
        { QStringLiteral("tiny"), QStringLiteral("Whisper Tiny · 78 MB"),
          QByteArrayLiteral("be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21"), 78000000 },
        { QStringLiteral("base"), QStringLiteral("Whisper Base · 148 MB"),
          QByteArrayLiteral("60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe"), 148000000 },
        { QStringLiteral("small"), QStringLiteral("Whisper Small · 488 MB"),
          QByteArrayLiteral("1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b"), 490000000 }
    };
    return catalog;
}

inline Model byId(const QString &id)
{
    for (const auto &model : models())
        if (model.id == id)
            return model;
    return models().first();
}

} // namespace AnyKeep::LocalSpeech
