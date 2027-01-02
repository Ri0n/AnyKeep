#pragma once

#include "modelmanager.h"
#include <QStandardPaths>

namespace AnyKeep::LocalSpeech {

inline QByteArray recognitionLanguage(const QString &id, bool detect, const QString &systemLanguage)
{
    if (id == QStringLiteral("tiny-ru") || id == QStringLiteral("base-ru"))
        return QByteArrayLiteral("ru");
    return detect ? QByteArrayLiteral("auto") : systemLanguage.left(2).toLower().toLatin1();
}

inline QList<ModelSpec> models()
{
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
        + QStringLiteral("/speech-models");
    const QUrl base(QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/main/"));
    const auto whisper = [&](const QString &id, const QString &label, const QByteArray &hash, qint64 limit) {
        const auto file = QStringLiteral("ggml-") + id + QStringLiteral(".bin");
        return ModelSpec { id, label, directory, base, { { file, hash, limit } } };
    };
    // New or changed upstream weights need a reviewed digest.
    return {
        whisper(QStringLiteral("tiny"), QStringLiteral("Whisper Tiny · 78 MB"),
                QByteArrayLiteral("be07e048e1e599ad46341c8d2a135645097a538221678b7acdd1b1919c6e1b21"), 78000000),
        whisper(QStringLiteral("base"), QStringLiteral("Whisper Base · 148 MB"),
                QByteArrayLiteral("60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe"), 148000000),
        whisper(QStringLiteral("small"), QStringLiteral("Whisper Small · 488 MB"),
                QByteArrayLiteral("1be3a9b2063867b937e64e2ec7483364a79917e157fa98c5d94b5c1fffea987b"), 490000000),
        whisper(QStringLiteral("tiny-q5_1"), QStringLiteral("Whisper Tiny Q5_1 · 32 MB"),
                QByteArrayLiteral("818710568da3ca15689e31a743197b520007872ff9576237bda97bd1b469c3d7"), 32152673),
        whisper(QStringLiteral("tiny-q8_0"), QStringLiteral("Whisper Tiny Q8_0 · 44 MB"),
                QByteArrayLiteral("c2085835d3f50733e2ff6e4b41ae8a2b8d8110461e18821b09a15c40c42d1cca"), 43537433),
        whisper(QStringLiteral("base-q5_1"), QStringLiteral("Whisper Base Q5_1 · 60 MB"),
                QByteArrayLiteral("422f1ae452ade6f30a004d7e5c6a43195e4433bc370bf23fac9cc591f01a8898"), 59707625),
        whisper(QStringLiteral("base-q8_0"), QStringLiteral("Whisper Base Q8_0 · 82 MB"),
                QByteArrayLiteral("c577b9a86e7e048a0b7eada054f4dd79a56bbfa911fbdacf900ac5b567cbb7d9"), 81768585),
        whisper(QStringLiteral("small-q5_1"), QStringLiteral("Whisper Small Q5_1 · 190 MB"),
                QByteArrayLiteral("ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb"), 190085487),
        whisper(QStringLiteral("small-q8_0"), QStringLiteral("Whisper Small Q8_0 · 264 MB"),
                QByteArrayLiteral("49c8fb02b65e6049d5fa6c04f81f53b867b5ec9540406812c643f177317f779f"), 264464607),
        whisper(QStringLiteral("large-v3-turbo-q5_0"), QStringLiteral("Whisper Large v3 Turbo Q5_0 · 574 MB"),
                QByteArrayLiteral("394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2"), 574041195),
        { QStringLiteral("tiny-ru"), QStringLiteral("Whisper Tiny · Русский · 78 MB"), directory,
          QUrl(QStringLiteral("https://huggingface.co/wabisabisocial/whisper-tiny-russian-ggml/resolve/"
                              "75c2a9c14957f7eb47b984ebcb76bb9c36fe4808/")),
          { { QStringLiteral("ggml-tiny-ru.bin"),
              QByteArrayLiteral("7d1ff30b9ef43e27eb3e96088c497af5680aed30f80dc703267fce2f1d957354"), 77691730 } } },
        { QStringLiteral("base-ru"), QStringLiteral("Whisper Base · Русский · 148 MB"), directory,
          QUrl(QStringLiteral("https://huggingface.co/wabisabisocial/whisper-base-russian-ggml/resolve/"
                              "6574817ef58305867121e035e513078e537e0fe7/")),
          { { QStringLiteral("ggml-base-ru.bin"),
              QByteArrayLiteral("417e11ed0c2d8af958f3b24859d39fbea7d8fb5378886bd67765f264deb7eb43"), 147951482 } } },
        { QStringLiteral("small-de-en-es-pl"), QStringLiteral("Whisper Small · DE/EN/ES/PL · 488 MB"), directory,
          QUrl(QStringLiteral("https://huggingface.co/Jevvellabs/whisper-small-cs-de-en-es-pl/resolve/"
                              "3bcc320e2827569463bbe4ab8559f2385ea6e4d6/ggml/")),
          { { QStringLiteral("ggml-whisper-small-iter2-f16.bin"),
              QByteArrayLiteral("fc6c1bad6368a4abc558e7d7ee24befb1a612277dd244e4631254528ecb60f15"), 487601984 } } }
    };
}

} // namespace AnyKeep::LocalSpeech
