#include "soundcloud.h"
#include <QAudioDevice>
#include <QMediaDevices>
#include <QSettings>
#include <algorithm>
#include <cmath>

QVariantList SoundCloud::equalizerGains() const {
    QVariantList result;
    for (double db : m_equalizerGains) result.append(db);
    return result;
}
QVariantList SoundCloud::equalizerResponse() const {
    return m_equalizerPreview.response();
}
QVariantList SoundCloud::equalizerFrequencies() const {
    QVariantList result;
    for (double frequency : AudioDsp::frequencies) result.append(frequency);
    return result;
}
static bool permitsEqualizer(const QVariantMap &track) {
    const auto license = track.value("license").toString();
    return license == "cc-by" || license == "cc-by-sa" || license == "cc0";
}
bool SoundCloud::equalizerPermitted() const {
    return equalizerAvailable() && (permitsEqualizer(m_state.value("current").toMap()) ||
        (m_controlsTrack.isEmpty() && m_activePlayer->source().isLocalFile()));
}
void SoundCloud::applyEqualizerPreset(int index) {
    static constexpr std::array<AudioDsp::Gains, 7> presets{{
        {}, {6, 2, 0, 0, 0, 4, 3}, {0, 0, 0, 2, 4, 0, 0, 0, 1, 3},
        {-3, -1, 2, 2, 0, -4, -2, 0, 3, 0},
        {4, 0, -2, 1, 3, 5, 2, -1, 0, 3},
        {3, 0, -1, 3, 2, 1, 2, -2, 2, 3},
        {5, 0, -1, 1, 2, 5, 3, -2, 1, 1}
    }};
    if (index < 0) return;
    if (index < int(presets.size())) {
        setEqualizerGains(presets[index]);
        return;
    }
    const auto saved = m_state.value("equalizerPresets").toList();
    const auto values = saved.value(index - int(presets.size())).toMap().value("gains").toList();
    if (values.size() != AudioDsp::legacyBandCount && values.size() != AudioDsp::bandCount) return;

    AudioDsp::Gains gains{};
    for (int band = 0; band < values.size(); ++band) {
        const double db = values[band].toDouble();
        if (std::isfinite(db)) gains[band] = qBound(-12.0, db, 12.0);
    }
    setEqualizerGains(gains);
}
void SoundCloud::saveEqualizerPreset(const QString &name) {
    const auto label = name.trimmed().left(40);
    if (label.isEmpty()) return;
    QSettings settings;
    auto presets = settings.value("player/equalizerPresets").toList();
    const QVariantMap preset{{"label", label}, {"gains", equalizerGains()}};
    auto existing = std::find_if(presets.begin(), presets.end(), [&label](const QVariant &entry) {
        return entry.toMap().value("label").toString() == label;
    });
    if (existing != presets.end()) *existing = preset;
    else if (presets.size() < 32) presets.append(preset);
    else return;
    settings.setValue("player/equalizerPresets", presets);
    set("equalizerPresets", presets);
}
void SoundCloud::setEqualizerEnabled(bool enabled) {
    enabled = enabled && equalizerAvailable();
    if (m_equalizerEnabled == enabled) return;
    if (enabled && m_crossfadeStarted) finishCrossfade();
    m_equalizerEnabled = enabled; m_equalizerError.clear();
    m_playerEffects.clear(); m_spareEffects.clear();
    QSettings().setValue("player/equalizerEnabled", enabled);
    updateAudioRouting();
    emit soundControlsChanged();
}
void SoundCloud::setEqualizerGain(int band, double db) {
    if (band < 0 || band >= AudioDsp::bandCount || !std::isfinite(db)) return;
    auto gains = m_equalizerGains;
    gains[band] = qBound(-12.0, db, 12.0);
    setEqualizerGains(gains);
}
void SoundCloud::setEqualizerGains(const AudioDsp::Gains &gains) {
    if (gains == m_equalizerGains) return;
    QSettings settings;
    for (int band = 0; band < AudioDsp::bandCount; ++band) {
        if (gains[band] != m_equalizerGains[band])
            settings.setValue(QString("player/equalizer/%1").arg(band), gains[band]);
    }
    m_equalizerGains = gains;
    m_equalizerPreview.configure(48000, 0, gains);
    m_playerEffects.setGains(gains);
    m_spareEffects.setGains(gains);
    emit equalizerGainsChanged();
}
void SoundCloud::resetEqualizer() {
    setEqualizerGains({});
}
void SoundCloud::setTrackVisualActive(bool enabled) {
    if (m_trackVisualActive == enabled) return;
    m_trackVisualActive = enabled;
    updateAudioRouting();
}
void SoundCloud::updateAudioRouting() {
    const bool effects = m_equalizerEnabled && equalizerPermitted();
    if (!effects) { m_playerEffects.clear(); m_spareEffects.clear(); }
    const bool capture = m_waveVisualActive || m_trackVisualActive || effects;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    m_player.setAudioBufferOutput(capture ? &m_waveOutput : nullptr);
    m_sparePlayer.setAudioBufferOutput(capture ? &m_waveSpareOutput : nullptr);
    if (m_waveVisualActive && !m_waveAnalysisConnections[0]) {
        m_waveAnalysisConnections[0] = connect(&m_waveOutput, &QAudioBufferOutput::audioBufferReceived, this,
            [this](const QAudioBuffer &buffer) { processAudio(&m_player, buffer); });
        m_waveAnalysisConnections[1] = connect(&m_waveSpareOutput, &QAudioBufferOutput::audioBufferReceived, this,
            [this](const QAudioBuffer &buffer) { processAudio(&m_sparePlayer, buffer); });
    } else if (!m_waveVisualActive) {
        for (auto &connection : m_waveAnalysisConnections) { disconnect(connection); connection = {}; }
    }
#endif
    m_playerEffects.setRouting(effects && m_player.playbackState() == QMediaPlayer::PlayingState && (m_activePlayer == &m_player || m_crossfadeStarted),
                              m_trackVisualActive && m_activePlayer == &m_player, m_audio.device(), m_audio.volume());
    m_spareEffects.setRouting(effects && m_sparePlayer.playbackState() == QMediaPlayer::PlayingState && (m_activePlayer == &m_sparePlayer || m_crossfadeStarted),
                             m_trackVisualActive && m_activePlayer == &m_sparePlayer, m_audio.device(), m_preloadAudio.volume());
    // Keep original outputs as playback clocks, with their existing volume/crossfade ramps.
    m_audio.setMuted(effects); m_preloadAudio.setMuted(effects);
    if (m_waveVisualActive || m_trackVisualActive) {
        if (!m_waveAudioTimer.isActive()) { m_waveBeatClock.start(); m_waveAudioTimer.start(); }
    } else {
        m_waveAudioTimer.stop();
        m_waveLevel = m_waveBass = m_waveBeat = 0;
        m_waveTargetLevel = m_waveTargetBass = m_waveTargetBeat = 0;
        m_waveLowPass = m_waveBaseline = 0;
        m_spectrum = m_spectrumTarget = QVariantList(AudioDsp::spectrumBands, 0.0);
        emit spectrumChanged(); emit waveAudioChanged();
    }
}
void SoundCloud::setWaveVisualActive(bool enabled) {
    if (m_waveVisualActive == enabled) return;
    m_waveVisualActive = enabled;
    updateAudioRouting();
}
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
void SoundCloud::processAudio(QMediaPlayer *media, const QAudioBuffer &buffer) {
    if (!buffer.isValid() || buffer.frameCount() <= 0 || media->playbackState() != QMediaPlayer::PlayingState) return;
    if (media != m_activePlayer && !m_crossfadeStarted) return;
    if (media == m_activePlayer && m_waveVisualActive) analyzeWaveAudio(buffer);
}
#endif
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
void SoundCloud::analyzeWaveAudio(const QAudioBuffer &buffer) {
    if (!m_waveVisualActive || !buffer.isValid()) return;
    const auto format = buffer.format();
    if (format.sampleRate() <= 0 || format.channelCount() <= 0 || format.bytesPerSample() <= 0) return;
    const auto *data = buffer.constData<char>();
    // Downsample the analysis to <= 12 kHz; playback buffers remain untouched.
    const int stride = qMax(1, (format.sampleRate() + 11999) / 12000);
    const double step = double(stride) / format.sampleRate();
    const double alpha = 1.0 - std::exp(-2.0 * 3.141592653589793 * 160.0 * step);
    double energy = 0, lowEnergy = 0;
    int count = 0;
    for (int frame = 0; frame < buffer.frameCount(); frame += stride) {
        double mono = 0;
        for (int channel = 0; channel < qMin(format.channelCount(), 2); ++channel)
            mono += format.normalizedSampleValue(data + frame * format.bytesPerFrame() + channel * format.bytesPerSample());
        mono /= qMin(format.channelCount(), 2);
        if (!std::isfinite(mono)) mono = 0;
        m_waveLowPass += alpha * (mono - m_waveLowPass);
        energy += mono * mono; lowEnergy += m_waveLowPass * m_waveLowPass; ++count;
    }
    if (!count) return;
    const double rms = std::sqrt(energy / count), bass = std::sqrt(lowEnergy / count);
    const double duration = double(buffer.frameCount()) / format.sampleRate();
    const double baselineAlpha = 1.0 - std::exp(-duration / 0.65);
    const bool onset = bass > qMax(0.025, m_waveBaseline * 1.5) && m_waveBeatClock.elapsed() > 180;
    m_waveBaseline += baselineAlpha * (bass - m_waveBaseline);
    m_waveTargetLevel = qMax(m_waveTargetLevel, qBound(0.0, rms * 3.2, 1.0));
    m_waveTargetBass = qMax(m_waveTargetBass, qBound(0.0, bass * 5.0, 1.0));
    if (onset) { m_waveTargetBeat = qBound(0.0, bass * 6.0, 1.0); m_waveBeatClock.restart(); }
}
#endif

void SoundCloud::volume(double value) {
    const double target = qBound(0.0, value, 1.0);
    if (target == m_state.value("volume").toDouble()) return;
    if (!std::isfinite(value)) return;
    if (m_crossfadeStarted || m_sleepGain < 1.0) {
        set("volume", target);
        updateOutputVolume(target);
        m_volumeSaveTimer.start();
        return;
    }
    m_volumeFade.stop();
    m_volumeFade.setStartValue(double(player().audioOutput()->volume()));
    m_volumeFade.setEndValue(target);
    m_volumeFade.start();
    set("volume", target);
    m_volumeSaveTimer.start();
}
void SoundCloud::setPlaybackQuality(int quality) {
    quality = qBound(0, quality, 1);
    if (quality == m_state.value("playbackQuality").toInt()) return;
    set("playbackQuality", quality); QSettings().setValue("player/playbackQuality", quality);
    updatePreloadPolicy();
}
void SoundCloud::setPreloadEnabled(bool enabled) {
    set("preloadEnabled", enabled); QSettings().setValue("player/preloadEnabled", enabled);
    updatePreloadPolicy();
}
void SoundCloud::setPreloadWifiOnly(bool enabled) {
    set("preloadWifiOnly", enabled); QSettings().setValue("player/preloadWifiOnly", enabled);
    updatePreloadPolicy();
}
void SoundCloud::updateAudioDevice() {
#ifndef Q_OS_ANDROID
    const auto outputs = QMediaDevices::audioOutputs();
    auto selected = QMediaDevices::defaultAudioOutput();
    QVariantList devices{QVariantMap{{"id", QString{}}, {"label", QString{}}}};
    bool found = m_audioDeviceId.isEmpty();
    for (const auto &device : outputs) {
        const auto id = QString::fromLatin1(device.id().toBase64());
        devices.append(QVariantMap{{"id", id}, {"label", device.description()}});
        if (id == m_audioDeviceId) {
            selected = device;
            found = true;
        }
    }
    if (m_audio.device() != selected) {
        m_playerEffects.clear();
        m_spareEffects.clear();
        m_audio.setDevice(selected);
        m_preloadAudio.setDevice(selected);
    }
    set("audioDevices", devices);
    set("audioDevice", found ? m_audioDeviceId : QString{});
    set("audioDeviceUnavailable", !found);
#endif
}
void SoundCloud::setAudioDevice(const QString &id) {
#ifndef Q_OS_ANDROID
    const auto devices = m_state.value("audioDevices").toList();
    if (std::none_of(devices.begin(), devices.end(), [&id](const QVariant &entry) {
        return entry.toMap().value("id").toString() == id;
    })) return;
    m_audioDeviceId = id;
    QSettings().setValue("player/audioDevice", id);
    updateAudioDevice();
#else
    Q_UNUSED(id);
#endif
}
void SoundCloud::updateOutputVolume(double level) {
    const double mix = m_crossfadeStarted ? m_crossfade.currentValue().toDouble() : 1.0;
    player().audioOutput()->setVolume(level * m_sleepGain * mix);
    m_preloadPlayer->audioOutput()->setVolume(level * m_sleepGain * (1.0 - mix));
    m_playerEffects.setVolume(m_player.audioOutput()->volume());
    m_spareEffects.setVolume(m_sparePlayer.audioOutput()->volume());
}
void SoundCloud::startSleepTimer(int minutes, bool fade) {
    if (minutes < 0 || minutes > 1440 ||
        (minutes == 0 && m_state.value("current").toMap().isEmpty())) return;
    if (minutes == 0 && m_crossfadeStarted) finishCrossfade();
    m_volumeFade.stop();
    m_sleepDuration = qint64(minutes) * 60000;
    m_sleepAtEnd = minutes == 0;
    m_sleepFade = fade;
    m_sleepGain = 1.0;
    m_sleepClock.start();
    set("sleepAtEnd", m_sleepAtEnd);
    set("sleepRemaining", minutes > 0 ? minutes * 60 : -1);
    if (minutes > 0) m_sleepTimer.start();
    else m_sleepTimer.stop();
    updateOutputVolume(volumeLevel());
}
void SoundCloud::cancelSleepTimer() {
    m_sleepTimer.stop();
    m_sleepAtEnd = false;
    m_sleepDuration = 0;
    m_sleepGain = 1.0;
    set("sleepRemaining", -1);
    set("sleepAtEnd", false);
    updateOutputVolume(volumeLevel());
}
void SoundCloud::updateSleepTimer() {
    const auto remaining = m_sleepDuration - m_sleepClock.elapsed();
    if (remaining <= 0) {
        finishSleepTimer();
        return;
    }
    set("sleepRemaining", (remaining + 999) / 1000);
    if (m_sleepFade && remaining <= 10000) {
        m_sleepGain = remaining / 10000.0;
        updateOutputVolume(volumeLevel());
    }
}
void SoundCloud::finishSleepTimer() {
    const bool atEnd = m_sleepAtEnd;
    pausePlayback();
    cancelSleepTimer();
    if (atEnd && player().isSeekable()) seek(0);
}
void SoundCloud::clearLoop() {
    m_loopStart = m_loopEnd = -1;
    set("loopStart", -1);
    set("loopEnd", -1);
}
void SoundCloud::setLoopPoint(bool end) {
    if (!player().isSeekable() || m_state.value("current").toMap().isEmpty()) return;
    const auto point = player().position();
    if (end) {
        if (m_loopStart < 0 || point - m_loopStart < 500) return;
        m_loopEnd = point;
        set("loopEnd", point);
        seek(m_loopStart);
    } else {
        clearLoop();
        m_loopStart = point;
        set("loopStart", point);
    }
}
bool SoundCloud::loopAt(qint64 point) {
    if (m_sleepAtEnd || m_loopEnd < 0 || point < m_loopEnd || !player().isSeekable()) return false;
    seek(m_loopStart);
    return true;
}
void SoundCloud::saveMoment(int index, const QString &name) {
    if (m_controlsTrack.isEmpty() || !player().isSeekable() || name.trimmed().isEmpty()) return;
    if (!m_moments.contains(m_controlsTrack) && m_moments.size() >= 256) return;
    auto &moments = m_moments[m_controlsTrack];
    const auto label = name.trimmed().left(80);
    if (index == -1 && moments.size() < 64)
        moments.append(QVariantMap{{"label", label}, {"position", player().position()}});
    else if (index >= 0 && index < moments.size()) {
        auto moment = moments[index].toMap();
        moment["label"] = label;
        moments[index] = moment;
    } else return;
    set("moments", moments);
}
void SoundCloud::removeMoment(int index) {
    auto it = m_moments.find(m_controlsTrack);
    if (it == m_moments.end() || index < 0 || index >= it->size()) return;
    it->removeAt(index);
    set("moments", *it);
    if (it->isEmpty()) m_moments.erase(it);
}
void SoundCloud::setCrossfade(bool enabled) {
    setCrossfadeSeconds(enabled ? (m_crossfadeSeconds > 0 ? m_crossfadeSeconds : 3) : 0);
}
void SoundCloud::setCrossfadeSeconds(int seconds) {
#ifndef Q_OS_ANDROID
    m_crossfadeSeconds = qBound(0, seconds, 12);
    QSettings settings;
    settings.setValue("player/crossfadeSeconds", m_crossfadeSeconds);
    settings.setValue("player/crossfade", m_crossfadeSeconds > 0);
    set("crossfade", m_crossfadeSeconds > 0);
    set("crossfadeSeconds", m_crossfadeSeconds);
#else
    Q_UNUSED(seconds);
#endif
}

void SoundCloud::finishCrossfade(bool prepare) {
    m_crossfade.stop();
    m_preloadPlayer->stop();
    m_preloadPlayer->setSource(QUrl{});
    m_crossfadeStarted = false;
    updateOutputVolume(volumeLevel());
    if (prepare) prepareNext();
}
void SoundCloud::beginCrossfade(int remainingMs) {
#ifdef Q_OS_ANDROID
    return;
#endif
    if (!preloadAllowed() || m_sleepAtEnd || m_loopEnd >= 0 ||
        (remainingMs >= 0 && !m_crossfadeSeconds)) return;
    if ((m_waveMode.isEmpty() && m_state.value("repeatMode").toInt() == 1) ||
        m_preloadIndex != nextQueueIndex(true) || m_crossfadeStarted || m_queue.isEmpty() || m_preloadIndex < 0 || m_preloadIndex >= m_queue.size() ||
        m_preloadPlayer->source().isEmpty() || m_preloadPlayer->error() != QMediaPlayer::NoError ||
        (m_preloadPlayer->mediaStatus() != QMediaPlayer::BufferedMedia && m_preloadPlayer->mediaStatus() != QMediaPlayer::LoadedMedia) ||
        urn(m_queue[m_preloadIndex].toMap()) != m_preloadUrn) return;
    const QVariantMap nextTrack = m_queue[m_preloadIndex].toMap();
    if (m_equalizerEnabled && (equalizerPermitted() || permitsEqualizer(nextTrack))) return;
    clearLoop();
    m_volumeFade.stop();
    m_followHistory = !m_forceNext && m_historyCursor + 1 < m_history.size()
        && m_queueIds.value(m_preloadIndex) == m_history.value(m_historyCursor + 1);
    if (m_followHistory) ++m_historyCursor;
    recordWaveFeedback(true);
    m_queueIndex = m_preloadIndex; recordQueueEntry();
    set("queueIndex", m_queueIndex); set("queue", m_queue);
    set("current", nextTrack); set("position", 0); set("duration", nextTrack.value("duration")); set("buffering", false);
    m_forceNext = false;
    ++m_playGeneration; ++m_preloadGeneration;
    m_streamCandidates.clear(); m_streamCandidateIndex = -1; m_previewStreamAvailable = false;
    m_startupClock.start(); m_lastStartupMs = 0; m_startupInitialPosition = 0;
    m_startupPending = true; m_startupAudible = false; m_startupUsedPreload = true;
    m_startupSourceSet = true; m_startupLoadedLogged = false; m_preloadedRetryUsed = false;
    QMediaPlayer *incoming = m_preloadPlayer;
    std::swap(m_activePlayer, m_preloadPlayer);
    m_preloadUrn.clear(); m_preloadIndex = -1;
    m_crossfadeStarted = true;
    m_crossfade.setDuration(remainingMs > 0 ? remainingMs : qMax(1, m_crossfadeSeconds) * 1000);
    m_crossfade.setStartValue(0.0);
    m_crossfade.setEndValue(1.0);
    m_crossfade.setCurrentTime(0);
    updateOutputVolume(volumeLevel());
    m_streamCache.suspend();
    incoming->play();
    m_streamCache.warm(incoming->source());
    m_crossfade.start();
    savePlayback();
}
