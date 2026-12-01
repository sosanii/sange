#pragma once

#include <QAudioBuffer>
#include <QAudioSink>
#include <QAudioDevice>
#include <QTimer>
#include <QThread>
#include <QVariantList>
#include <array>
#include <functional>
#include <memory>
#include <vector>

// Per-channel biquads; no device access is needed to exercise the DSP.
class AudioDsp {
public:
    static constexpr int spectrumBands = 96;
    // Keep the first five indices for existing settings and presets.
    static constexpr std::array<double, 10> frequencies{60, 250, 1000, 4000, 12000, 32, 125, 500, 2000, 8000};
    static constexpr int bandCount = frequencies.size();
    static constexpr int legacyBandCount = 5;
    using Gains = std::array<double, bandCount>;
    void configure(int rate, int channels, const Gains &gains);
    void reset();
    QVariantList response() const;
    double headroomDb() const;
    void process(float *samples, int frames);
    static QVariantList spectrum(const float *samples, int frames, int channels, int rate);
private:
    struct Filter {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        bool active = false;
        std::vector<std::array<double, 2>> memory;
    };
    struct Bank {
        std::array<Filter, bandCount> filters;
        double headroom = 1;
        double magnitude(double radians) const;
        double process(double input, int channel);
        void configure(int rate, int channels, const Gains &gains);
        void reset();
    };
    Bank m_current, m_next;
    Gains m_requested{}, m_applied{}, m_target{};
    int m_rate = 0, m_channels = 0;
    int m_transitionFrames = 1, m_remainingFrames = 0;
};

// Decoder callbacks enqueue bounded work directly, independently of the GUI.
// The audio device, DSP and pump belong to a dedicated worker thread.
class AudioEffects : public QObject {
    Q_OBJECT
public:
    explicit AudioEffects(QObject *parent = nullptr);
    ~AudioEffects() override;
    void setGains(const AudioDsp::Gains &gains);
    bool write(const QAudioBuffer &buffer, double volume, const QAudioDevice &device);
    void setVolume(double volume);
    void clear();
    void setRouting(bool effects, bool spectrum, const QAudioDevice &device, double volume);
    void enqueue(const QAudioBuffer &buffer);
    QByteArray processed() const;
    QString error() const;
    static QByteArray floatSamples(const QAudioBuffer &buffer);
signals:
    void failed(const QString &message);
    void spectrumReady(const QVariantList &spectrum);
private:
    struct Worker;
    struct Shared;
    std::shared_ptr<Shared> m_shared;
    QThread m_thread;
    Worker *m_worker;
};
