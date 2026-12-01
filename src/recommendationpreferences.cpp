#include "soundcloud.h"
#include "recommendations.h"
#include <QSettings>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

void SoundCloud::loadRecommendationPreferences(const QString &account) {
    m_recommendationAccount = account.startsWith("soundcloud:users:") ? account : QString{};
    m_waveFeedback.clear(); m_waveFeedbackGeneration = -1;
    m_excludedTracks.clear(); m_excludedAccounts.clear(); m_exclusionUndo.clear();
    m_familiarTracks.clear(); m_waveCandidates.clear(); m_wavePreferenceWaiting = false; m_recommendationPreference = 1;
    if (!m_recommendationAccount.isEmpty()) {
        const auto data = QJsonDocument::fromJson(QSettings().value("recommendations/" + m_recommendationAccount).toByteArray()).object().toVariantMap();
        m_waveFeedback = QJsonDocument::fromJson(QSettings().value(
            "recommendations/" + m_recommendationAccount + "/waveFeedback").toByteArray()).toVariant().toList().mid(0, 96);
        const auto read = [](const QVariant &value, const QString &prefix) {
            QVariantMap result;
            const auto map = value.toMap();
            for (auto it = map.begin(); it != map.end(); ++it)
                if (it.key().startsWith(prefix) && it.key().size() > prefix.size() && it.value().metaType().id() == QMetaType::QString)
                    result.insert(it.key(), it.value().toString().left(500));
            return result;
        };
        m_excludedTracks = read(data.value("tracks"), "soundcloud:tracks:");
        m_excludedAccounts = read(data.value("accounts"), "soundcloud:users:");
        bool validPreference = false;
        const int preference = data.value("preference", 1).toInt(&validPreference);
        if (validPreference && preference >= 0 && preference <= 2) m_recommendationPreference = preference;
    }
    publishRecommendationPreferences();
}
void SoundCloud::publishRecommendationPreferences() {
    QVariantList entries;
    const auto add = [&entries](const QVariantMap &map, bool account) {
        for (auto it = map.begin(); it != map.end(); ++it)
            entries.append(QVariantMap{{"urn", it.key()}, {"name", it.value()}, {"account", account}});
    };
    add(m_excludedTracks, false); add(m_excludedAccounts, true);
    set("recommendationExclusions", entries);
    set("recommendationPreference", m_recommendationPreference);
    set("recommendationUndo", !m_exclusionUndo.isEmpty());
}
void SoundCloud::saveRecommendationPreferences() {
    if (!m_recommendationAccount.isEmpty())
        QSettings().setValue("recommendations/" + m_recommendationAccount,
            QJsonDocument::fromVariant(QVariantMap{{"tracks", m_excludedTracks}, {"accounts", m_excludedAccounts},
                {"preference", m_recommendationPreference}}).toJson(QJsonDocument::Compact));
    publishRecommendationPreferences();
}
bool SoundCloud::recommendationExcluded(const QVariant &track) const {
    return m_excludedTracks.contains(Recommendations::id(track)) || m_excludedAccounts.contains(Recommendations::artist(track));
}
QVariantList SoundCloud::filterRecommendations(const QVariantList &tracks) const {
    QVariantList result;
    for (const auto &track : tracks) if (!recommendationExcluded(track)) result.append(track);
    return result;
}
void SoundCloud::setRecommendationPreference(int value) {
    if (m_recommendationAccount.isEmpty() || value < 0 || value > 2) return;
    m_recommendationPreference = value; saveRecommendationPreferences();
}
void SoundCloud::excludeRecommendation(const QVariantMap &track, bool account) {
    if (m_recommendationAccount.isEmpty()) return;
    const auto id = account ? Recommendations::artist(track) : Recommendations::id(track);
    if (!id.startsWith(account ? "soundcloud:users:" : "soundcloud:tracks:")) return;
    auto &map = account ? m_excludedAccounts : m_excludedTracks;
    // A duplicate action must never make an older exclusion undoable.
    m_exclusionUndo.clear();
    if (!map.contains(id)) {
        map.insert(id, account ? track.value("user").toMap().value("username", id) : track.value("title", id));
        m_exclusionUndo = id; m_exclusionUndoAccount = account;
    }
    saveRecommendationPreferences(); pruneRecommendations();
    if (!m_exclusionUndo.isEmpty()) emit recommendationExclusionAdded();
}
void SoundCloud::undoRecommendationExclusion() {
    if (m_exclusionUndo.isEmpty()) return;
    (m_exclusionUndoAccount ? m_excludedAccounts : m_excludedTracks).remove(m_exclusionUndo);
    m_exclusionUndo.clear(); saveRecommendationPreferences();
}
void SoundCloud::restoreRecommendation(const QString &id, bool account) {
    (account ? m_excludedAccounts : m_excludedTracks).remove(id);
    m_exclusionUndo.clear(); saveRecommendationPreferences();
}
void SoundCloud::clearRecommendationExclusions() {
    m_excludedTracks.clear(); m_excludedAccounts.clear(); m_exclusionUndo.clear();
    saveRecommendationPreferences();
}
void SoundCloud::pruneRecommendations(bool prepare) {
    auto shelves = m_state.value("home").toList();
    for (auto &entry : shelves) {
        auto shelf = entry.toMap();
        if (shelf.value("recommendations").toBool()) shelf["tracks"] = filterRecommendations(shelf.value("tracks").toList());
        entry = shelf;
    }
    set("home", shelves);
    syncQueueOrder();
    bool removed = false;
    for (int i = m_queue.size() - 1; i > m_queueIndex; --i) {
        if (m_queue[i].toMap().value("scripAutomaticRecommendation").toBool() && recommendationExcluded(m_queue[i])) {
            m_queue.removeAt(i); m_queueIds.removeAt(i); removed = true;
        }
    }
    if (removed) {
        if (m_crossfadeStarted) finishCrossfade(false);
        cancelPreload(); m_plannedId = -1;
        set("queue", m_queue);
        if (prepare) { savePlayback(); prepareNext(); }
    }
}


void SoundCloud::recordWaveFeedback(bool completed) {
    if (m_waveMode != "discovery" || m_waveFeedbackGeneration == m_playGeneration) return;
    const auto track = m_state.value("current").toMap();
    const auto id = Recommendations::id(track);
    if (!id.startsWith("soundcloud:tracks:")) return;
    m_waveFeedbackGeneration = m_playGeneration;
    const auto listened = player().position();
    const auto duration = track.value("duration").toLongLong();
    int reaction = 0;
    if (track.value("scripAutomaticRecommendation").toBool()) {
        if (completed || (duration > 0 && listened >= duration * 0.75)) reaction = 1;
        else if (listened < 15000) reaction = -1;
    }
    m_waveFeedback.prepend(QVariantMap{{"urn", id}, {"artist", Recommendations::artist(track)},
        {"genre", track.value("genre").toString().simplified().toCaseFolded()}, {"reaction", reaction}});
    while (m_waveFeedback.size() > 96) m_waveFeedback.removeLast();
    if (!m_recommendationAccount.isEmpty())
        QSettings().setValue("recommendations/" + m_recommendationAccount + "/waveFeedback",
            QJsonDocument::fromVariant(m_waveFeedback).toJson(QJsonDocument::Compact));
}

QSet<QString> SoundCloud::waveCooldown(int distance) const {
    QSet<QString> excluded;
    for (int i = qMax(0, m_queueIndex - distance + 1); i < m_queue.size(); ++i)
        excluded.insert(Recommendations::id(m_queue[i]));
    for (int i = 0; i < distance && i < m_waveFeedback.size(); ++i)
        excluded.insert(Recommendations::id(m_waveFeedback[i]));
    for (const auto &id : m_failedPlaybackTracks) excluded.insert(id);
    return excluded;
}

QVariantList SoundCloud::rankWaveTracks(const QVariantList &tracks) const {
    QHash<QString, int> reactions, artists, genres;
    for (const auto &entry : m_waveFeedback) {
        const auto event = entry.toMap();
        const auto id = event.value("urn").toString();
        if (reactions.contains(id)) continue;
        const int reaction = event.value("reaction").toInt();
        reactions.insert(id, reaction);
        const auto artist = event.value("artist").toString();
        const auto genre = event.value("genre").toString();
        if (!artist.isEmpty()) artists[artist] += reaction;
        if (!genre.isEmpty()) genres[genre] += reaction;
    }
    const auto previousArtist = Recommendations::artist(m_queue.isEmpty() ? QVariant{} : m_queue.last());
    const auto usableSource = [this](const QVariant &entry) {
        const auto track = entry.toMap();
        const auto source = track.value("recommendationSourceUrn").toString();
        return !m_excludedTracks.contains(source) && m_likeOverrides.value(source, true)
            && !m_excludedAccounts.contains(track.value("recommendationSourceAccount").toString());
    };
    QSet<QString> familiarGenres;
    for (const auto &entry : m_familiarTracks) {
        if (recommendationExcluded(entry)) continue;
        const auto genre = entry.toMap().value("genre").toString().simplified().toCaseFolded();
        if (!genre.isEmpty()) familiarGenres.insert(genre);
    }
    const auto annotated = withLikeStates(tracks);
    QHash<QString, QSet<QString>> sources;
    for (const auto &entry : annotated) {
        const auto source = entry.toMap().value("recommendationSourceUrn").toString();
        if (!source.isEmpty() && usableSource(entry)) sources[Recommendations::id(entry)].insert(source);
    }
    QList<QPair<int, QVariant>> ranked;
    QSet<QString> seen;
    for (int i = 0; i < annotated.size(); ++i) {
        const auto &entry = annotated[i];
        if (!Recommendations::playable(entry) || recommendationExcluded(entry) || !usableSource(entry)) continue;
        const auto track = entry.toMap();
        const auto id = Recommendations::id(entry);
        if (seen.contains(id)) continue;
        seen.insert(id);
        const int reaction = reactions.value(id);
        if (reaction < 0 && !track.value("user_favorite").toBool()) continue;
        const auto artist = Recommendations::artist(entry);
        const auto genre = track.value("genre").toString().simplified().toCaseFolded();
        const int score = 30 - i / 3 + 5 * reaction + 4 * int(sources.value(id).size())
            + 4 * qBound(-3, artists.value(artist), 3) + 2 * qBound(-3, genres.value(genre), 3)
            + (familiarGenres.contains(genre) ? 3 : 0)
            - (!artist.isEmpty() && artist == previousArtist ? 4 : 0);
        ranked.append({score, entry});
    }
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    QVariantList result;
    for (const auto &entry : ranked) result.append(entry.second);
    return result;
}
