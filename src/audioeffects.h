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
    static constexpr std::array<double, 5> frequencies{60, 250, 1000, 4000, 12000};
    void configure(int rate, int channels, const std::array<double, 5> &gains);
    void reset();
    QVariantList response() const;
    void process(float *samples, int frames);
    static QVariantList spectrum(const float *samples, int frames, int channels, int rate);
private:
    struct Filter {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        std::vector<std::array<double, 2>> memory;
    };
    std::array<Filter, 5> m_filters;
    int m_channels = 0;
    double m_headroom = 1;
};

// Decoder callbacks enqueue bounded work directly, independently of the GUI.
// The audio device, DSP and pump belong to a dedicated worker thread.
class AudioEffects : public QObject {
    Q_OBJECT
public:
    explicit AudioEffects(QObject *parent = nullptr);
    ~AudioEffects() override;
    void setGains(const std::array<double, 5> &gains);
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
