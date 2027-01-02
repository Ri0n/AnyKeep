#include "inference.h"

#include <QFile>
#include <onnxruntime_cxx_api.h>
#include <sentencepiece_processor.h>
#include <iterator>
#include <array>
#include <vector>

namespace AnyKeep::Pcs {
namespace {
// Class order in 1-800-BAD-CODE/punct_cap_seg_47_language/config.yaml.
constexpr char16_t marks[] = u" .,?？，。、・।؟،;።፣፧";
constexpr int window = 126; // Two additional positions are reserved for BOS and EOS.
constexpr int overlap = 32;

bool continuous(QChar c)
{
    return c.script() == QChar::Script_Han || c.script() == QChar::Script_Hiragana
        || c.script() == QChar::Script_Katakana || c.script() == QChar::Script_Thai;
}

bool valid(const Ort::Value &tensor, int64_t length, bool casing)
{
    const auto info = tensor.GetTensorTypeAndShapeInfo();
    if (casing)
        return info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL
            && info.GetShape() == std::vector<int64_t> { 1, length, 16 };
    return info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64
        && info.GetShape() == std::vector<int64_t> { 1, length };
}
} // namespace

QString restore(const QString &directory, const QString &text, const std::atomic_bool &cancelled)
{
    QFile file(directory + QStringLiteral("/spe_unigram_64k_lowercase_47lang.model"));
    sentencepiece::SentencePieceProcessor sp;
    if (cancelled || !file.open(QIODevice::ReadOnly) || !sp.LoadFromSerializedProto(file.readAll().toStdString()).ok()
        || sp.bos_id() < 0 || sp.eos_id() < 0)
        return {};

    // Keep UTF-16 positions stable even for letters with expanding case mappings.
    QString lower = text;
    for (auto &c : lower)
        c = c.toLower();
    const auto encoded = sp.EncodeAsImmutableProto(lower.toStdString());
    const auto pieces = encoded.pieces();
    if (pieces.empty() || cancelled)
        return {};

    Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "AnyKeep");
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(2);
    const QString path = directory + QStringLiteral("/punct_cap_seg_47lang.onnx");
#ifdef Q_OS_WIN
    Ort::Session session(env, path.toStdWString().c_str(), options);
#else
    Ort::Session session(env, QFile::encodeName(path).constData(), options);
#endif
    auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const char *inputs[] = { "input_ids" };
    const char *outputs[] = { "pre_preds", "post_preds", "cap_preds" };
    QString output;
    qsizetype cursor = 0;
    qsizetype protectedUntil = 0;
    for (size_t start = 0; start < pieces.size(); start += window - overlap) {
        if (cancelled)
            return {};
        const size_t stop = std::min(start + window, pieces.size());
        std::vector<int64_t> ids { sp.bos_id() };
        for (size_t i = start; i < stop; ++i)
            ids.push_back(pieces[i].id());
        ids.push_back(sp.eos_id());
        const std::array<int64_t, 2> shape { 1, int64_t(ids.size()) };
        auto input = Ort::Value::CreateTensor<int64_t>(memory, ids.data(), ids.size(), shape.data(), shape.size());
        auto result = session.Run(Ort::RunOptions { nullptr }, inputs, &input, 1, outputs, 3);
        if (!valid(result[0], shape[1], false) || !valid(result[1], shape[1], false)
            || !valid(result[2], shape[1], true))
            return {};
        const auto *pre = result[0].GetTensorData<int64_t>();
        const auto *post = result[1].GetTensorData<int64_t>();
        const auto *caps = result[2].GetTensorData<bool>();
        const bool last = stop == pieces.size();
        const size_t end = last ? stop : stop - overlap / 2;
        for (size_t i = start + (start ? overlap / 2 : 0); i < end; ++i) {
            const size_t row = i - start + 1;
            const auto &piece = pieces[i];
            // SentencePiece surfaces are spans of the unnormalized input. Only
            // copy from the original, never decode lowercased ids or unknowns.
            const auto length = QString::fromStdString(piece.surface()).size();
            if (!length)
                continue;
            if (cursor + length > text.size())
                return {};
            const auto limit = cursor + length;
            while (cursor < limit && text.at(cursor).isSpace())
                output += text.at(cursor++);
            if (cursor == limit)
                continue;
            const bool first = cursor == 0 || text.at(cursor - 1).isSpace();
            bool keepCase = false;
            if (first) {
                auto wordEnd = cursor;
                while (wordEnd < text.size() && !text.at(wordEnd).isSpace())
                    ++wordEnd;
                const auto word = QStringView(text).mid(cursor, wordEnd - cursor);
                if (word.contains(QStringLiteral("://")) || word.contains(QLatin1Char('@')))
                    protectedUntil = wordEnd;
                // Keep identifiers like iPhone and camelCase intact.
                keepCase = word != QStringView(lower).mid(cursor, wordEnd - cursor);
            }
            if (first && cursor >= protectedUntil && pre[row] == 1 && text.at(cursor).isLetter())
                output += QChar(0x00bf);
            const int offset = piece.piece().compare(0, 3, "\xe2\x96\x81") == 0 ? 1 : 0;
            if (first && !keepCase && cursor >= protectedUntil && caps[row * 16 + offset] && text.at(cursor).isLower())
                output += text.at(cursor++).toUpper();
            output += text.mid(cursor, limit - cursor);
            cursor = limit;
            const auto mark = post[row];
            const auto tail = text.at(cursor - 1);
            if (cursor > protectedUntil && mark > 0 && mark < int(std::size(marks)) - 1
                && (cursor == text.size() || text.at(cursor).isSpace() || continuous(tail))
                && (tail.isLetterOrNumber() || output.endsWith(QStringLiteral("++")) || tail == QLatin1Char('#')))
                output += QChar(marks[mark]);
        }
        if (last)
            break;
    }
    return output + text.mid(cursor);
}
} // namespace AnyKeep::Pcs
