#pragma once

#include <QAudioBuffer>
#include <QVector>
#include <cmath>
#include <utility>

namespace AnyKeep::LocalSpeech {

// Integrate each channel-averaged frame over its fraction of a 16 kHz
// sample. Carry fractional frames across decoder buffers (e.g. 44.1 kHz).
class SpeechPcm {
public:
    static constexpr int Rate = 16000;
    static constexpr int MaxSeconds = 600;

    bool append(const QAudioBuffer &buffer)
    {
        const auto format = buffer.format();
        if (!buffer.isValid() || !format.isValid() || format.sampleRate() < 8000
            || format.sampleRate() > 384000 || format.channelCount() < 1
            || format.bytesPerFrame() <= 0 || buffer.byteCount() % format.bytesPerFrame()
            || (rate_ && rate_ != format.sampleRate()))
            return false;
        rate_ = format.sampleRate();
        const auto *data = buffer.constData<char>();
        for (qsizetype frame = 0; frame < buffer.frameCount(); ++frame) {
            double mono = 0;
            for (int c = 0; c < format.channelCount(); ++c) {
                mono += format.normalizedSampleValue(data);
                data += format.bytesPerSample();
            }
            if (!std::isfinite(mono))
                return false;
            mono = qBound(-1.0, mono / format.channelCount(), 1.0);
            int remaining = Rate;
            while (remaining) {
                const int weight = qMin(remaining, rate_ - filled_);
                sum_ += mono * weight;
                remaining -= weight;
                filled_ += weight;
                if (filled_ == rate_) {
                    if (samples_.size() >= MaxSeconds * Rate)
                        return false;
                    samples_.append(float(sum_ / rate_));
                    filled_ = 0;
                    sum_ = 0;
                }
            }
        }
        return true;
    }
    QVector<float> take() { return std::move(samples_); }

private:
    QVector<float> samples_;
    int rate_ = 0;
    int filled_ = 0;
    double sum_ = 0;
};

} // namespace AnyKeep::LocalSpeech
