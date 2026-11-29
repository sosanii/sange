#include "backendmessages.h"
#include "audioeffects.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

void AudioDsp::configure(int rate, int channels, const std::array<double, 5> &gains)
{
    m_channels = channels;
    double maximum = 0;
    for (int i = 0; i < 5; ++i) {
        const double db = std::clamp(gains[i], -12.0, 12.0);
        maximum = std::max(maximum, db);
        const double a = std::pow(10.0, db / 40);
        const double omega = 2 * std::numbers::pi * std::min(frequencies[i], rate * 0.45) / rate;
        const double alpha = std::sin(omega) / 1.4; // Q = 0.7, broad musical bands.
        const double denominator = 1 + alpha / a;
        auto &f = m_filters[i];
        f.b0 = (1 + alpha * a) / denominator;
        f.b1 = -2 * std::cos(omega) / denominator;
        f.b2 = (1 - alpha * a) / denominator;
        f.a1 = f.b1;
        f.a2 = (1 - alpha / a) / denominator;
        f.memory.resize(channels);
    }
    // Automatic headroom for boosted bands. Final limiting guards extreme overlaps.
    m_headroom = std::pow(10.0, -maximum / 20);
}
void AudioDsp::reset()
{
    for (auto &f : m_filters) for (auto &state : f.memory) state = {};
}
void AudioDsp::process(float *samples, int frames)
{
    for (int frame = 0; frame < frames; ++frame) {
        for (int channel = 0; channel < m_channels; ++channel) {
            double value = samples[frame * m_channels + channel];
            if (!std::isfinite(value)) value = 0;
            for (auto &f : m_filters) {
                auto &z = f.memory[channel];
                const double output = f.b0 * value + z[0];
                z[0] = f.b1 * value - f.a1 * output + z[1];
                z[1] = f.b2 * value - f.a2 * output;
                value = output;
            }
            samples[frame * m_channels + channel] = std::clamp(value * m_headroom, -1.0, 1.0);
        }
    }
}
QVariantList AudioDsp::response() const
{
    QVariantList result;
    for (int i = 0; i < 80; ++i) {
        const double frequency = 30 * std::pow(18000.0 / 30, i / 79.0);
        const auto z = std::polar(1.0, -2 * std::numbers::pi * frequency / 48000);
        const auto z2 = z * z;
        double gain = m_headroom;
        for (const auto &f : m_filters)
            gain *= std::abs((f.b0 + f.b1 * z + f.b2 * z2) / (1.0 + f.a1 * z + f.a2 * z2));
        result.append(20 * std::log10(gain));
    }
    return result;
}
QVariantList AudioDsp::spectrum(const float *samples, int frames, int channels, int rate)
{
    constexpr int size = 4096, bands = spectrumBands;
    std::array<double, size / 2> power{};
    const int count = std::min(frames, size);
    if (count < 2 || channels < 1 || rate < 1) return QVariantList(bands, 0.0);
    const int analyzedChannels = std::min(channels, 2);
    for (int channel = 0; channel < analyzedChannels; ++channel) {
        std::array<std::complex<double>, size> bins{};
        for (int i = 0; i < count; ++i) {
            const double sample = samples[i * channels + channel];
            bins[i] = (std::isfinite(sample) ? sample : 0) * (0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / (count - 1)));
        }
        for (int i = 1, j = 0; i < size; ++i) {
            int bit = size >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(bins[i], bins[j]);
        }
        for (int length = 2; length <= size; length <<= 1) {
            const auto step = std::polar(1.0, -2 * std::numbers::pi / length);
            for (int i = 0; i < size; i += length) {
                std::complex<double> phase{1, 0};
                for (int j = 0; j < length / 2; ++j) {
                    const auto a = bins[i + j], b = bins[i + j + length / 2] * phase;
                    bins[i + j] = a + b; bins[i + j + length / 2] = a - b;
                    phase *= step;
                }
            }
        }
        for (int i = 1; i < size / 2; ++i) power[i] += std::norm(bins[i]) / analyzedChannels;
    }
    QVariantList result;
    const double highest = std::min(18000.0, rate * 0.48);
    for (int band = 0; band < bands; ++band) {
        const double low = 30 * std::pow(highest / 30, band / double(bands));
        const double high = 30 * std::pow(highest / 30, (band + 1) / double(bands));
        const int first = std::clamp(int(std::round(low * size / rate)), 1, size / 2 - 1);
        const int last = std::clamp(int(std::round(high * size / rate)), first + 1, size / 2);
        double peak = 0;
        for (int bin = first; bin < last; ++bin) peak = std::max(peak, power[bin]);
        const double amplitude = std::sqrt(peak) * 4 / count;
        const double db = 20 * std::log10(std::max(amplitude, 1e-6));
        result.append(std::clamp((db + 60) / 60, 0.0, 1.0));
    }
    return result;
}

#include <QElapsedTimer>
#include <QMutex>
#include <QMutexLocker>
#include <atomic>

struct AudioEffects::Shared {
    QMutex mutex;
    quint64 generation = 0;
    qint64 pendingBytes = 0;
    bool effects = false, spectrum = false, analysisPending = false;
    quint64 analysisGeneration = 0;
    QAudioDevice device;
    double volume = 0;
    QByteArray processed;
    QString error;
};
struct AudioEffects::Worker : QObject {
    explicit Worker(std::shared_ptr<Shared> shared) : shared(std::move(shared)) {
        m_pump.setInterval(5);
        connect(&m_pump, &QTimer::timeout, this, [this] { pump(); });
        spectrumClock.start();
    }
    void setGains(const std::array<double, 5> &gains) {
        m_gains = gains;
        if (m_format.isValid()) m_dsp.configure(m_format.sampleRate(), m_format.channelCount(), gains);
    }
    void setVolume(double volume) { if (m_sink) m_sink->setVolume(std::clamp(volume, 0.0, 1.0)); }
    void clear() {
        m_pump.stop(); m_output = nullptr;
        if (m_sink) m_sink->reset();
        m_sink.reset(); m_format = {};
        m_pending.clear(); m_pendingOffset = 0; m_processed.clear(); m_dsp.reset();
    }
    bool write(const QAudioBuffer &, double, const QAudioDevice &);
    void pump();
    std::shared_ptr<Shared> shared;
    std::array<double, 5> m_gains{};
    AudioDsp m_dsp;
    QAudioFormat m_format;
    QAudioDevice m_device;
    std::unique_ptr<QAudioSink> m_sink;
    QIODevice *m_output = nullptr;
    QByteArray m_pending, m_processed;
    qsizetype m_pendingOffset = 0;
    QString m_error;
    QTimer m_pump;
    QElapsedTimer spectrumClock;
};
AudioEffects::AudioEffects(QObject *parent) : QObject(parent), m_shared(std::make_shared<Shared>()) {
    auto *context = new QObject;
    context->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, context, &QObject::deleteLater);
    m_thread.setObjectName(QStringLiteral("SangeAudioDsp")); m_thread.start();
    QMetaObject::invokeMethod(context, [this, context] { m_worker = new Worker(m_shared); m_worker->setParent(context); }, Qt::BlockingQueuedConnection);
}
AudioEffects::~AudioEffects() {
    { QMutexLocker lock(&m_shared->mutex); ++m_shared->generation; m_shared->effects = m_shared->spectrum = false; }
    QMetaObject::invokeMethod(m_worker, [this] { m_worker->clear(); }, Qt::BlockingQueuedConnection);
    m_thread.quit(); m_thread.wait();
}
void AudioEffects::setGains(const std::array<double, 5> &gains) {
    QMetaObject::invokeMethod(m_worker, [this, gains] { m_worker->setGains(gains); }, Qt::QueuedConnection);
}
void AudioEffects::setVolume(double volume) {
    { QMutexLocker lock(&m_shared->mutex); m_shared->volume = volume; }
    QMetaObject::invokeMethod(m_worker, [this, volume] { m_worker->setVolume(volume); }, Qt::QueuedConnection);
}
void AudioEffects::setRouting(bool effects, bool spectrum, const QAudioDevice &device, double volume) {
    QMutexLocker lock(&m_shared->mutex);
    m_shared->effects = effects; m_shared->spectrum = spectrum; m_shared->device = device; m_shared->volume = volume;
}
QByteArray AudioEffects::processed() const { QMutexLocker lock(&m_shared->mutex); return m_shared->processed; }
QString AudioEffects::error() const { QMutexLocker lock(&m_shared->mutex); return m_shared->error; }
void AudioEffects::clear() {
    QMutexLocker lock(&m_shared->mutex);
    ++m_shared->generation; m_shared->processed.clear(); m_shared->error.clear(); m_shared->analysisPending = false;
    QMetaObject::invokeMethod(m_worker, [this] { m_worker->clear(); }, Qt::QueuedConnection);
}
bool AudioEffects::write(const QAudioBuffer &buffer, double volume, const QAudioDevice &device) {
    setRouting(true, false, device, volume); enqueue(buffer); return error().isEmpty();
}
void AudioEffects::enqueue(const QAudioBuffer &buffer) {
    if (!buffer.isValid() || buffer.frameCount() <= 0) return;
    QMutexLocker lock(&m_shared->mutex);
    const bool effects = m_shared->effects, spectrum = m_shared->spectrum;
    if (!effects && (!spectrum || m_shared->analysisPending)) return;
    const auto generation = m_shared->generation;
    // Bound queued input before it reaches the worker, including during a stall.
    const qint64 size = buffer.byteCount();
    if (effects && m_shared->pendingBytes + size > buffer.format().bytesForDuration(250000)) {
        if (m_shared->error.isEmpty()) {
            m_shared->error = sangeTr("Аудиовыход не успевает обрабатывать звук. Эквалайзер выключен.");
            const auto message = m_shared->error;
            m_shared->effects = false;
            QMetaObject::invokeMethod(this, [this, generation, message] {
                { QMutexLocker lock(&m_shared->mutex); if (generation != m_shared->generation) return; }
                emit failed(message);
            }, Qt::QueuedConnection);
        }
        return;
    }
    m_shared->pendingBytes += size;
    const bool analyze = spectrum && !m_shared->analysisPending;
    if (analyze) { m_shared->analysisPending = true; m_shared->analysisGeneration = generation; }
    const auto device = m_shared->device;
    QMetaObject::invokeMethod(m_worker, [this, buffer, generation, effects, analyze, device, size] {
        double volume;
        {
            QMutexLocker lock(&m_shared->mutex);
            m_shared->pendingBytes -= size;
            if (generation != m_shared->generation) { if (analyze && m_shared->analysisGeneration == generation) m_shared->analysisPending = false; return; }
            volume = m_shared->volume;
        }
        QString error;
        if (effects && !m_worker->write(buffer, volume, device)) error = m_worker->m_error;
        QVariantList spectrum;
        if (analyze && error.isEmpty() && m_worker->spectrumClock.elapsed() >= 33) {
            const auto samples = effects ? m_worker->m_processed : floatSamples(buffer);
            spectrum = AudioDsp::spectrum(reinterpret_cast<const float *>(samples.constData()), buffer.frameCount(), buffer.format().channelCount(), buffer.format().sampleRate());
            m_worker->spectrumClock.restart();
        }
        {
            QMutexLocker lock(&m_shared->mutex);
            if (generation != m_shared->generation) { if (analyze && m_shared->analysisGeneration == generation) m_shared->analysisPending = false; return; }
            m_shared->processed = effects ? m_worker->m_processed : QByteArray{};
            m_shared->error = error;
            if (analyze && spectrum.isEmpty() && m_shared->analysisGeneration == generation) m_shared->analysisPending = false;
            if (!error.isEmpty()) m_shared->effects = false;
        }
        if (!error.isEmpty() || !spectrum.isEmpty()) QMetaObject::invokeMethod(this, [this, generation, error, spectrum] {
            {
                QMutexLocker lock(&m_shared->mutex);
                if (generation != m_shared->generation) return;
                if (!spectrum.isEmpty() && m_shared->analysisGeneration == generation) m_shared->analysisPending = false;
            }
            if (!error.isEmpty()) emit failed(error);
            if (!spectrum.isEmpty()) emit spectrumReady(spectrum);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}
QByteArray AudioEffects::floatSamples(const QAudioBuffer &buffer)
{
    const auto format = buffer.format();
    QByteArray result(buffer.sampleCount() * sizeof(float), Qt::Uninitialized);
    auto *output = reinterpret_cast<float *>(result.data());
    const auto *input = buffer.constData<char>();
    for (int i = 0; i < buffer.sampleCount(); ++i) {
        const float value = format.normalizedSampleValue(input + i * format.bytesPerSample());
        output[i] = std::isfinite(value) ? value : 0;
    }
    return result;
}
bool AudioEffects::Worker::write(const QAudioBuffer &buffer, double volume, const QAudioDevice &device)
{
    if (!buffer.isValid() || buffer.frameCount() <= 0) return true;
    QAudioFormat format = buffer.format();
    format.setSampleFormat(QAudioFormat::Float);
    if (!m_sink || m_format != format || m_device != device) {
        clear(); m_error.clear();
        if (device.isNull() || !device.isFormatSupported(format)) {
            m_error = sangeTr("Выходное устройство не поддерживает обработку этого аудиоформата.");
            return false;
        }
        m_format = format; m_device = device;
        m_dsp.configure(format.sampleRate(), format.channelCount(), m_gains);
        m_sink = std::make_unique<QAudioSink>(device, format);
        m_sink->setBufferSize(format.bytesForDuration(100000));
        m_output = m_sink->start();
        if (!m_output) {
            m_error = sangeTr("Не удалось запустить обработанный аудиовыход.");
            clear(); return false;
        }
        m_pump.start();
    }
    // The media player's clock paces decoded buffers; this bounded queue only absorbs device jitter.
    if (m_sink->error() == QAudio::OpenError || m_sink->error() == QAudio::IOError || m_sink->error() == QAudio::FatalError) {
        m_error = sangeTr("Аудиовыход недоступен. Эквалайзер выключен.");
        clear(); return false;
    }
    setVolume(volume);
    m_processed = AudioEffects::floatSamples(buffer);
    m_dsp.process(reinterpret_cast<float *>(m_processed.data()), buffer.frameCount());
    if (m_pendingOffset > 0) { m_pending.remove(0, m_pendingOffset); m_pendingOffset = 0; }
    m_pending.append(m_processed);
    pump();
    if (m_pending.size() - m_pendingOffset > format.bytesForDuration(250000)) {
        m_error = sangeTr("Аудиовыход не успевает обрабатывать звук. Эквалайзер выключен.");
        clear(); return false;
    }
    return true;
}
void AudioEffects::Worker::pump()
{
    if (!m_output || !m_sink || m_pending.isEmpty()) return;
    const qint64 count = std::min<qint64>(m_pending.size() - m_pendingOffset, m_sink->bytesFree());
    if (count <= 0) return;
    const qint64 written = m_output->write(m_pending.constData() + m_pendingOffset, count);
    if (written > 0) {
        m_pendingOffset += written;
        if (m_pendingOffset == m_pending.size()) { m_pending.clear(); m_pendingOffset = 0; }
    }
}
