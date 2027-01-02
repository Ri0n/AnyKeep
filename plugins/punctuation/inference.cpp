#include "inference.h"
#include "rupunct.h"

#include <QFile>
#include <QJsonDocument>
#include <onnxruntime_cxx_api.h>
#include <algorithm>
#include <array>
#include <vector>

namespace AnyKeep::RuPunct {
namespace {
QJsonObject readJson(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16 * 1024 * 1024)
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

bool predict(Ort::Session &session, const QJsonObject &labels, std::vector<int64_t> &ids,
             const QVector<size_t> &positions, QStringList &predictions)
{
    const std::array<int64_t, 2> shape { 1, int64_t(ids.size()) };
    auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    std::vector<int64_t> mask(ids.size(), 1), types(ids.size(), 0);
    std::vector<Ort::Value> inputs;
    const char *names[] = { "input_ids", "attention_mask", "token_type_ids" };
    const char *outputs[] = { "logits" };
    for (auto *data : { ids.data(), mask.data(), types.data() })
        inputs.push_back(Ort::Value::CreateTensor<int64_t>(memory, data, ids.size(),
                                                           shape.data(), shape.size()));
    auto result = session.Run(Ort::RunOptions { nullptr }, names, inputs.data(), inputs.size(), outputs, 1);
    const auto info = result.at(0).GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
        || info.GetShape() != std::vector<int64_t> { 1, shape[1], 33 })
        return false;
    const float *logits = result.front().GetTensorData<float>();
    for (auto pos : positions) {
        const auto *scores = logits + 33 * pos;
        const int id = int(std::max_element(scores, scores + 33) - scores);
        const auto label = labels.value(QString::number(id)).toString();
        if (label.isEmpty())
            return false;
        predictions.append(label);
    }
    return true;
}
} // namespace

QString restore(const QString &directory, const QString &text, const std::atomic_bool &cancelled)
{
    if (cancelled)
        return {};
    const Tokenizer tokenizer(readJson(directory + QStringLiteral("/tokenizer.json")));
    const auto labels = readJson(directory + QStringLiteral("/config.json")).value(QStringLiteral("id2label")).toObject();
    if (!tokenizer.valid() || labels.size() != 33)
        return {};
    const auto words = tokenizer.encode(text);
    if (words.isEmpty() || cancelled)
        return {};

    Ort::Env env(ORT_LOGGING_LEVEL_ERROR, "AnyKeep");
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(2);
    const QString path = directory + QStringLiteral("/rupunct_small_int8.onnx");
#ifdef Q_OS_WIN
    Ort::Session session(env, path.toStdWString().c_str(), options);
#else
    Ort::Session session(env, QFile::encodeName(path).constData(), options);
#endif
    QString output;
    qsizetype copied = 0;
    // Overlap windows so a chunk boundary does not look like a sentence end.
    for (qsizetype next = 0; next < words.size();) {
        if (cancelled)
            return {};
        qsizetype first = next;
        int left = 0;
        while (first > 0 && left + words[first - 1].ids.size() <= 32)
            left += int(words[--first].ids.size());
        std::vector<int64_t> ids { tokenizer.cls };
        QVector<size_t> positions;
        qsizetype end = first;
        while (end < words.size() && ids.size() + size_t(words[end].ids.size()) < 384) {
            positions.append(ids.size());
            const auto &pieces = words[end++].ids;
            ids.insert(ids.end(), pieces.begin(), pieces.end());
        }
        ids.push_back(tokenizer.sep);
        QStringList predictions;
        if (end <= next || !predict(session, labels, ids, positions, predictions))
            return {};
        if (end < words.size())
            end -= qMin<qsizetype>(8, (end - next) / 2);
        for (; next < end; ++next) {
            const auto &word = words[next];
            output += text.mid(copied, word.start - copied);
            output += render(text.mid(word.start, word.length), predictions[next - first]);
            copied = word.start + word.length;
        }
    }
    return output + text.mid(copied);
}

} // namespace AnyKeep::RuPunct
