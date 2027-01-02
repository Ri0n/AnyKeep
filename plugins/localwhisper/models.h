#pragma once

#include "modelmanager.h"
#include <QStandardPaths>

namespace AnyKeep::LocalSpeech {

inline QList<ModelSpec> models()
{
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/speech-models");
    const QUrl base(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/"));
    const auto whisper = [&](const QString &id, const QString &label, const QByteArray &hash, qint64 limit) {
        const auto file = QStringLiteral("ggml-") + id + QStringLiteral(".bin");
        return ModelSpec { id, label, directory, base, { { file, hash, limit } } };
    };
    // Multilingual models only. New or changed upstream weights need a reviewed digest.
    return {
        whisper(QStringLiteral("tiny"), QStringLiteral("Whisper Tiny · 78 MB"),
                QByteArrayLiteral("be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21"), 78000000),
        whisper(QStringLiteral("base"), QStringLiteral("Whisper Base · 148 MB"),
                QByteArrayLiteral("60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe"), 148000000),
        whisper(QStringLiteral("small"), QStringLiteral("Whisper Small · 488 MB"),
                QByteArrayLiteral("1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b"), 490000000)
    };
}

} // namespace AnyKeep::LocalSpeech
