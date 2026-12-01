#include "soundcloud.h"
#include <QJsonArray>
#include <QRandomGenerator>
#include <QSettings>
#include <algorithm>

QString SoundCloud::enqueueTracks(const QVariantList &tracks) {
    if (tracks.isEmpty()) return sangeTr("Выберите треки.");
    if (m_queue.size() + tracks.size() > 10000) return sangeTr("В очереди может быть не более 10000 записей.");
    for (const auto &track : tracks)
        if (!urn(track.toMap()).startsWith("soundcloud:tracks:")) return sangeTr("Выбор содержит недоступную запись.");
    const bool hasCurrent = m_queueIndex >= 0 && m_queueIndex < m_queue.size();
    int at = hasCurrent ? m_queueIndex + 1 : m_queue.size();
    syncQueueOrder();
    for (const auto &track : visibleTracks(tracks)) { m_queueIds.insert(at, m_nextQueueId++); auto manual = track.toMap(); manual.remove("scripAutomaticRecommendation"); manual["scripManualQueue"] = true; m_queue.insert(at++, manual); }
    m_plannedId = -1;
    if (hasCurrent) m_forceNext = true;
    set("queue", m_queue); savePlayback(); prepareNext();
    return {};
}
void SoundCloud::enqueue(const QVariantMap &item) {
    if (previewHidden(item)) return;
    if (!urn(item).startsWith("soundcloud:tracks:")) return;
    auto manual = item; manual.remove("scripAutomaticRecommendation"); manual["scripManualQueue"] = true;
    syncQueueOrder(); m_plannedId = -1;
    if (m_queueIndex >= 0 && m_queueIndex < m_queue.size()) {
        m_queueIds.insert(m_queueIndex + 1, m_nextQueueId++);
        m_queue.insert(m_queueIndex + 1, manual);
        m_forceNext = true;
    } else {
        m_queue.append(manual); m_queueIds.append(m_nextQueueId++);
    }
    set("queue", m_queue); savePlayback();
    prepareNext();
}
void SoundCloud::play(const QVariantMap &item) {
    if (previewHidden(item)) return;
    stopWave();
    if (item.value("kind").toString() == "playlist" || urn(item).startsWith("soundcloud:playlists:")) { openPlaylist(item); return; }
    m_queue.clear(); resetQueueOrder();
    for (const auto &entry : visibleTracks(m_state.value("tracks").toList())) if (urn(entry.toMap()).startsWith("soundcloud:tracks:")) m_queue.append(entry);
    m_queueIndex = -1;
    for (int i=0; i<m_queue.size(); ++i) if (urn(m_queue[i].toMap()) == urn(item)) m_queueIndex = i;
    if (m_queueIndex < 0) { m_queue.prepend(item); m_queueIndex = 0; }
    set("queue", m_queue); set("queueIndex", m_queueIndex); startTrack(item);
}
void SoundCloud::playQueue(int index) { if (index >= 0 && index < m_queue.size()) { m_waveWaiting = false; m_wavePreferenceWaiting = false; syncQueueOrder(); m_queueIndex = index; set("queueIndex", index); startTrack(m_queue[index].toMap()); } }
void SoundCloud::moveQueue(int from, int to) {
    if (from < 0 || to < 0 || from >= m_queue.size() || to >= m_queue.size() || from == to) return;
    syncQueueOrder(); m_queueIds.move(from, to);
    m_queue.move(from, to);
    if (m_queueIndex == from) m_queueIndex = to;
    else if (from < m_queueIndex && to >= m_queueIndex) --m_queueIndex;
    else if (from > m_queueIndex && to <= m_queueIndex) ++m_queueIndex;
    m_state["queueIndex"] = m_queueIndex;
    m_state["queue"] = m_queue;
    emit changed();
    emit catalogChanged();
    savePlayback();
    prepareNext();
}
void SoundCloud::queueNext(int index) {
    if (index < 0 || index >= m_queue.size() || index == m_queueIndex) return;
    moveQueue(index, index < m_queueIndex ? m_queueIndex : m_queueIndex + 1);
    m_forceNext = true;
    prepareNext(); savePlayback();
}
void SoundCloud::rememberQueueEdit() {
    syncQueueOrder(); m_undoQueue = m_queue; m_undoOrder = queueOrderSnapshot();
    set("queueUndoAvailable", false);
}
void SoundCloud::undoQueueEdit() {
    if (!m_state.value("queueUndoAvailable").toBool() || m_queueIds != m_undoAfterIds) return;
    const int currentId = m_queueIds.value(m_queueIndex, -1);
    const auto queue = m_undoQueue;
    auto order = m_undoOrder;
    const auto liveOrder = queueOrderSnapshot();
    if (order.value("history").toList().value(order.value("cursor").toInt()).toInt() != currentId) {
        for (const auto &key : {"history", "cursor", "visited", "planned", "forced"}) order[key] = liveOrder.value(key);
    }
    const auto ids = order.value("ids").toList();
    int current = -1;
    for (int i = 0; i < ids.size(); ++i) if (ids[i].toInt() == currentId) current = i;
    if (currentId >= 0 && current < 0) return;
    m_queue = queue; m_queueIndex = current;
    restoreQueueOrder(order);
    prunePreviewQueue();
    finishQueueEdit();
    if (order.value("forced").toBool()) { m_forceNext = true; savePlayback(); prepareNext(); }
    set("queueUndoAvailable", false);
}
void SoundCloud::removeQueue(int index) {
    if (index < 0 || index >= m_queue.size()) return;
    rememberQueueEdit(); stopWave();
    const bool removingCurrent = index == m_queueIndex;
    const int successor = removingCurrent ? nextQueueIndex() : -1;
    const int successorId = successor >= 0 && successor != index ? m_queueIds.value(successor) : -1;
    syncQueueOrder(); m_queueIds.removeAt(index);
    m_queue.removeAt(index);
    m_undoAfterIds = m_queueIds; set("queueUndoAvailable", true);
    if (m_queue.isEmpty()) {
        m_queueIndex = -1;
        set("queue", m_queue); set("queueIndex", m_queueIndex);
        stopPlayback();
        prepareNext();
        return;
    }
    if (index < m_queueIndex) --m_queueIndex;
    else if (removingCurrent) m_queueIndex = successorId >= 0 ? m_queueIds.indexOf(successorId)
        : qMin(index, int(m_queue.size()) - 1);
    set("queue", m_queue); set("queueIndex", m_queueIndex);
    syncQueueOrder();
    if (removingCurrent) { startTrack(m_queue[m_queueIndex].toMap()); }
    else finishQueueEdit();
    if (removingCurrent) prepareNext();
}
bool SoundCloud::queueHasDuplicates() const {
    QSet<QString> seen;
    for (const auto &entry : m_queue) {
        const auto id = urn(entry.toMap());
        if (id.isEmpty()) continue;
        if (seen.contains(id)) return true;
        seen.insert(id);
    }
    return false;
}
void SoundCloud::finishQueueEdit() {
    // Freeze the edited wave snapshot; late recommendations must not undo the edit.
    stopWave();
    m_forceNext = false;
    if (m_crossfadeStarted) finishCrossfade(false);
    m_state["queueIndex"] = m_queueIndex;
    set("queue", m_queue);
    savePlayback();
    prepareNext();
}
void SoundCloud::deduplicateQueue() {
    if (!queueHasDuplicates()) return;
    rememberQueueEdit();
    const QString current = m_queueIndex >= 0 && m_queueIndex < m_queue.size() ? urn(m_queue[m_queueIndex].toMap()) : QString{};
    syncQueueOrder();
    QList<int> ids;
    QSet<QString> seen;
    QVariantList result;
    int index = -1;
    for (int i = 0; i < m_queue.size(); ++i) {
        const auto id = urn(m_queue[i].toMap());
        if (!id.isEmpty() && ((id == current && i != m_queueIndex) || seen.contains(id))) continue;
        if (i == m_queueIndex) index = result.size();
        result.append(m_queue[i]); ids.append(m_queueIds[i]);
        if (!id.isEmpty()) seen.insert(id);
    }
    m_queue = result; m_queueIds = ids; m_queueIndex = index; syncQueueOrder();
    finishQueueEdit();
    m_undoAfterIds = m_queueIds; set("queueUndoAvailable", true);
}
void SoundCloud::clearQueueAfterCurrent() {
    if (m_queueIndex < 0 || m_queueIndex >= m_queue.size()) return;
    if (m_queueIndex + 1 >= m_queue.size()) { finishQueueEdit(); return; }
    rememberQueueEdit();
    syncQueueOrder(); m_queueIds = m_queueIds.mid(0, m_queueIndex + 1);
    m_queue = m_queue.mid(0, m_queueIndex + 1); syncQueueOrder();
    finishQueueEdit();
    m_undoAfterIds = m_queueIds; set("queueUndoAvailable", true);
}
void SoundCloud::saveQueueAsPlaylist(const QString &title) {
    if (!signedIn() || m_playlistWriteBusy || m_queue.isEmpty()) return;
    set("queuePlaylistError", "");
    if (title.trimmed().isEmpty() || title.trimmed().size() > 255) { set("queuePlaylistError", sangeTr("Укажите название длиной до 255 символов.")); return; }
    if (m_queue.size() > 500) { set("queuePlaylistError", sangeTr("SoundCloud допускает не более 500 треков в плейлисте. Очередь не сохранена.")); return; }
    QJsonArray tracks;
    for (const auto &entry : m_queue) {
        const auto id = urn(entry.toMap());
        if (!id.startsWith("soundcloud:tracks:")) { set("queuePlaylistError", sangeTr("В очереди есть недоступная запись. Очередь не сохранена.")); return; }
        tracks.append(QJsonObject{{"urn", id}});
    }
    const int generation = m_playlistOperationGeneration;
    m_playlistWriteBusy = true; set("queuePlaylistBusy", true);
    request("/playlists", [this, generation](QJsonDocument) {
        if (generation != m_playlistOperationGeneration) return;
        m_playlistWriteBusy = false; set("queuePlaylistBusy", false);
        invalidatePlaylists(); emit queuePlaylistSaved();
    }, "POST", {{"playlist", QJsonObject{{"title", title.trimmed()}, {"sharing", "private"}, {"set_type", "playlist"}, {"tracks", tracks}}}}, true,
    [this, generation](QString error) {
        if (generation != m_playlistOperationGeneration) return;
        m_playlistWriteBusy = false; set("queuePlaylistBusy", false); set("queuePlaylistError", error);
    });
}
// Queue row identities are independent of track URNs (duplicate rows are distinct).
void SoundCloud::resetQueueOrder() {
    m_undoQueue.clear(); m_undoAfterIds.clear(); set("queueUndoAvailable", false);
    m_queueIds.clear(); m_history.clear(); m_visited.clear();
    m_historyCursor = -1; m_plannedId = -1; m_followHistory = false;
    syncQueueOrder();
}
void SoundCloud::syncQueueOrder() {
    while (m_queueIds.size() < m_queue.size()) m_queueIds.append(m_nextQueueId++);
    while (m_queueIds.size() > m_queue.size()) m_queueIds.removeLast();
    const QSet<int> live(m_queueIds.begin(), m_queueIds.end());
    m_visited.intersect(live);
    for (int i = m_history.size() - 1; i >= 0; --i) {
        if (live.contains(m_history[i])) continue;
        m_history.removeAt(i);
        if (i <= m_historyCursor) --m_historyCursor;
    }
    if (!live.contains(m_plannedId)) m_plannedId = -1;
}
void SoundCloud::recordQueueEntry() {
    syncQueueOrder();
    if (m_queueIndex < 0 || m_queueIndex >= m_queueIds.size()) return;
    const int id = m_queueIds[m_queueIndex];
    const bool replay = m_followHistory;
    const bool transition = replay || m_historyCursor < 0 || m_history.value(m_historyCursor) != id;
    if (m_followHistory) m_followHistory = false;
    else if (m_historyCursor < 0 || m_history.value(m_historyCursor) != id) {
        m_history = m_history.mid(0, m_historyCursor + 1);
        m_history.append(id); m_historyCursor = m_history.size() - 1;
        if (m_history.size() > 10000) { m_history.removeFirst(); --m_historyCursor; }
    }
    if (!replay && transition && m_visited.size() == m_queueIds.size() && id == m_plannedId) m_visited.clear();
    m_visited.insert(id);
    if (transition) m_plannedId = -1;
}
int SoundCloud::nextQueueIndex(bool natural) {
    syncQueueOrder();
    if (m_queueIndex < 0 || m_queueIndex >= m_queue.size()) return -1;
    if (!m_waveMode.isEmpty()) return m_queueIndex + 1 < m_queue.size() ? m_queueIndex + 1 : -1;
    if (natural && m_state.value("repeatMode").toInt() == 1) return m_queueIndex;
    if (m_forceNext && m_queueIndex + 1 < m_queue.size()) return m_queueIndex + 1;
    if (m_historyCursor + 1 < m_history.size()) return m_queueIds.indexOf(m_history[m_historyCursor + 1]);
    const bool loop = m_state.value("repeatMode").toInt() == 2;
    if (!m_state.value("shuffle").toBool())
        return m_queueIndex + 1 < m_queue.size() ? m_queueIndex + 1 : loop ? 0 : -1;
    if (m_queueIndex >= 0) m_visited.insert(m_queueIds[m_queueIndex]);
    QList<int> candidates;
    for (int id : m_queueIds) if (!m_visited.contains(id)) candidates.append(id);
    if (candidates.isEmpty()) {
        if (!loop) return -1;
        candidates = m_queueIds;
        if (candidates.size() > 1) candidates.removeAll(m_queueIds[m_queueIndex]);
    }
    if (!candidates.contains(m_plannedId))
        m_plannedId = candidates[QRandomGenerator::global()->bounded(int(candidates.size()))];
    return m_queueIds.indexOf(m_plannedId);
}
QVariantMap SoundCloud::queueOrderSnapshot() const {
    const auto list = [](const auto &values) { QVariantList result; for (int id : values) result.append(id); return result; };
    return {{"ids", list(m_queueIds)}, {"history", list(m_history)}, {"cursor", m_historyCursor},
            {"visited", list(m_visited)}, {"planned", m_plannedId}, {"forced", m_forceNext}};
}
void SoundCloud::restoreQueueOrder(const QVariantMap &snapshot) {
    resetQueueOrder();
    const auto ids = snapshot.value("ids").toList();
    if (ids.size() != m_queue.size() || ids.size() > 10000) { recordQueueEntry(); return; }
    QList<int> restored;
    QSet<int> unique;
    for (const auto &value : ids) {
        bool ok = false; const int id = value.toInt(&ok);
        if (!ok || id <= 0 || id >= 1000000000 || unique.contains(id)) { recordQueueEntry(); return; }
        unique.insert(id); restored.append(id);
    }
    m_queueIds = restored;
    for (int id : restored) m_nextQueueId = qMax(m_nextQueueId, id + 1);
    const auto history = snapshot.value("history").toList();
    if (history.size() <= 10000) for (const auto &value : history)
        if (unique.contains(value.toInt())) m_history.append(value.toInt());
    m_historyCursor = qBound(-1, snapshot.value("cursor", -1).toInt(), int(m_history.size()) - 1);
    for (const auto &value : snapshot.value("visited").toList())
        if (unique.contains(value.toInt())) m_visited.insert(value.toInt());
    m_plannedId = snapshot.value("planned", -1).toInt();
    if (!unique.contains(m_plannedId)) m_plannedId = -1;
    m_forceNext = snapshot.value("forced").toBool();
    if (m_historyCursor < 0 || m_history[m_historyCursor] != m_queueIds.value(m_queueIndex)) recordQueueEntry();
}

void SoundCloud::next() { recordWaveFeedback(false); advancePlayback(false); }
void SoundCloud::advancePlayback(bool natural) {
    if (natural) recordWaveFeedback(true);
    if (!natural && m_sleepAtEnd) cancelSleepTimer();
    if (natural && m_waveMode.isEmpty() && m_state.value("repeatMode").toInt() == 1) {
        if (player().isSeekable()) { seek(0); return; }
        startTrack(m_state.value("current").toMap()); return;
    }
    if (!m_waveMode.isEmpty() && m_queueIndex + 1 >= m_queue.size()) { m_waveWaiting = true; set("playbackActive", true); refillWave(); return; }
    if (m_queue.isEmpty()) { m_queueIndex = -1; set("queueIndex", -1); stopPlayback(); return; }
    const int index = nextQueueIndex();
    if (index >= 0) {
        m_followHistory = !m_forceNext && m_historyCursor + 1 < m_history.size()
            && m_queueIds.value(index) == m_history.value(m_historyCursor + 1);
        if (m_followHistory) ++m_historyCursor;
        playQueue(index);
    } else {
        pausePlayback();
        if (m_crossfadeStarted) finishCrossfade();
        player().stop(); set("playing", false); savePlayback();
    }
}
void SoundCloud::previous() {
    if (player().position() > 3000) { seek(0); return; }
    if (!m_waveMode.isEmpty()) { if (m_queueIndex > 0) playQueue(m_queueIndex - 1); return; }
    syncQueueOrder();
    if (m_historyCursor > 0) {
        --m_historyCursor; m_followHistory = true;
        playQueue(m_queueIds.indexOf(m_history[m_historyCursor]));
    }
}
void SoundCloud::setRepeat(bool enabled) { setRepeatMode(enabled ? 1 : 0); }
void SoundCloud::setRepeatMode(int mode) {
    if (mode < 0 || mode > 2) return;
    m_state["repeat"] = mode == 1;
    set("repeatMode", mode);
    QSettings().setValue("player/repeatMode", mode);
    prepareNext(); savePlayback();
}
void SoundCloud::setShuffle(bool enabled) {
    if (m_state.value("shuffle").toBool() != enabled) {
        syncQueueOrder(); m_visited.clear();
        if (m_queueIndex >= 0) m_visited.insert(m_queueIds.value(m_queueIndex));
        m_plannedId = -1;
    }
    set("shuffle", enabled); QSettings().setValue("player/shuffle", enabled);
    prepareNext(); savePlayback();
}

