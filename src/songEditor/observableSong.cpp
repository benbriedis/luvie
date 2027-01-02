// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "observableSong.hpp"
#include "paramLaneTypes.hpp"
#include "itransport.hpp"
#include <algorithm>
#include <iterator>
#include <set>
#include <unordered_map>
#include <cmath>

template <class F>
void ObservableSong::reanchoringTempo(F&& mutate)
{
    if (!transport) { mutate(); return; }
    const float posBars = transport->position();
    mutate();
    // reanchor (not seek): keeps the playhead pinned to its pre-change bar under
    // the new tempo without the note reset a user seek would cause. Also needed
    // while stopped: a transport that derives its bar from a frame/second count
    // (JACK) would otherwise re-read the parked position through the new tempo
    // map and scrub every playhead — song and loop alike.
    transport->reanchor(posBars);
}

ObservableSong::ObservableSong(float initBpm, int initTop, int initBottom)
{
    data.bpms.push_back({0, initBpm});
    data.timeSigs.push_back({0, initTop, initBottom});
    lastCommitted = data;
}

void ObservableSong::addObserver(ITimelineObserver* o)
{
    observers.push_back(o);
}

void ObservableSong::removeObserver(ITimelineObserver* o)
{
    observers.erase(std::remove(observers.begin(), observers.end(), o), observers.end());
}

void ObservableSong::addTempoObserver(IGlobalTempoObserver* o)
{
    tempoObservers.push_back(o);
}

void ObservableSong::removeTempoObserver(IGlobalTempoObserver* o)
{
    tempoObservers.erase(std::remove(tempoObservers.begin(), tempoObservers.end(), o),
                         tempoObservers.end());
}

void ObservableSong::tempoFanout()
{
    tempoMapDirty = true;
    heldMapDirty  = true;
    auto copy = tempoObservers;
    for (auto* o : copy) o->onGlobalTempoChanged();
}

namespace {

// Every parameter name a lane, song or pattern, has.
std::set<std::string> laneNamesOf(const Timeline& tl)
{
    std::set<std::string> names;
    for (const auto& l : tl.paramLanes) names.insert(l.type);
    for (const auto& p : tl.patterns)
        for (const auto& l : p.paramLanes) names.insert(l.type);
    return names;
}

} // namespace

void ObservableSong::fanout()
{
    // Every mutation funnels through here, so this is the one place the cached
    // tempo maps have to be invalidated.
    tempoMapDirty = true;
    heldMapDirty  = true;
    auto copy = observers;
    for (auto* o : copy) o->onTimelineChanged();
}

void ObservableSong::notify()
{
    // Inside a Batch, hold the notification until the outermost guard leaves.
    // lastCommitted deliberately does not advance here, so the snapshot the
    // batch eventually records is the state from before its first mutation.
    if (batchDepth > 0) { batchDirty = true; return; }
    pruneUnusedParamDefs();

    // lastCommitted is the state before this edit, whatever undo or a load did to
    // it in between, so this sees only what the edit itself changed.
    std::set<std::string> namesAdded, namesRemoved;
    if (onParamNamesChanged) {
        const std::set<std::string> before = laneNamesOf(lastCommitted);
        const std::set<std::string> after  = laneNamesOf(data);
        std::set_difference(after.begin(), after.end(), before.begin(), before.end(),
                            std::inserter(namesAdded, namesAdded.end()));
        std::set_difference(before.begin(), before.end(), after.begin(), after.end(),
                            std::inserter(namesRemoved, namesRemoved.end()));
    }

    // Inside an UndoGroup only the first mutation records a snapshot, so the
    // whole gesture collapses to one undo entry.
    if (undoGroupDepth == 0 || !undoGroupSnapped) {
        undoStack.push_back(lastCommitted);
        if ((int)undoStack.size() > undoDepth) undoStack.pop_front();
        redoStack.clear();
        undoGroupSnapped = true;
    }
    lastCommitted = data;
    fanout();
    if (!namesAdded.empty() || !namesRemoved.empty())
        onParamNamesChanged(namesAdded, namesRemoved);
}

void ObservableSong::notifyViewState()
{
    lastCommitted = data;
    fanout();
}

void ObservableSong::restoreSnapshot(const Timeline& tl)
{
    // nextId is deliberately untouched: it stays monotonic, so restoring an
    // older timeline can never make a later edit reissue a live id.
    data          = tl;
    lastCommitted = tl;
    fanout();
}

void ObservableSong::undo()
{
    if (undoStack.empty()) return;
    redoStack.push_back(data);
    Timeline prev = std::move(undoStack.back());
    undoStack.pop_back();
    restoreSnapshot(prev);
}

void ObservableSong::redo()
{
    if (redoStack.empty()) return;
    undoStack.push_back(data);
    Timeline next = std::move(redoStack.back());
    redoStack.pop_back();
    restoreSnapshot(next);
}

void ObservableSong::loadTimeline(const Timeline& tl)
{
    data = tl;
    // Build rowOrder if absent, or migrate old files where track rows used Track IDs.
    {
        std::set<int> laneIds;
        for (const auto& t : data.tracks)
            for (const auto& l : t.lanes) laneIds.insert(l.id);
        bool needsRebuild = data.rowOrder.empty();
        if (!needsRebuild)
            for (const auto& r : data.rowOrder)
                if (r.kind == RowKind::Lane && !laneIds.count(r.id)) { needsRebuild = true; break; }
        if (needsRebuild) {
            data.rowOrder.clear();
            for (const auto& t : data.tracks)
                for (const auto& l : t.lanes)
                    data.rowOrder.push_back({RowKind::Lane, l.id});
            for (const auto& l : data.paramLanes) {
                const bool hidden = std::any_of(data.tracks.begin(), data.tracks.end(),
                    [&l](const Track& t) { return t.stackedLanes && t.instrumentId == l.instrumentId; });
                if (!hidden) data.rowOrder.push_back({RowKind::Param, l.id});
            }
        }
    }
    // A loaded file is trusted no further than the invariants: sort the markers
    // and shorten any ramp that reaches into the one after it.
    sortBpms();
    sortTimeSigs();
    nextId = 1;
    for (const auto& instr : data.instruments)
        if (instr.id >= nextId) nextId = instr.id + 1;
    for (const auto& p : data.patterns) {
        if (p.id >= nextId) nextId = p.id + 1;
        for (const auto& n : p.notes)
            if (n.id >= nextId) nextId = n.id + 1;
        for (const auto& dn : p.drumNotes)
            if (dn.id >= nextId) nextId = dn.id + 1;
    }
    for (auto& t : data.tracks) {
        if (t.id >= nextId) nextId = t.id + 1;
        for (auto& lane : t.lanes) {
            if (lane.id == 0) lane.id = nextId++;  // assign ID to lanes from old saves
            else if (lane.id >= nextId) nextId = lane.id + 1;
            for (auto& inst : lane.patterns) {
                if (inst.id >= nextId) nextId = inst.id + 1;
                // A block always plays the pattern of the lane it sits in. Saves
                // written before movePattern() re-bound dragged blocks can hold an
                // instance still pointing at the lane it was created in, so snap
                // any stale binding back to the lane it now occupies.
                inst.patternId = lane.patternId;
            }
        }
    }
    for (const auto& lane : data.paramLanes) {
        if (lane.id >= nextId) nextId = lane.id + 1;
        for (const auto& pt : lane.points)
            if (pt.id >= nextId) nextId = pt.id + 1;
    }
    // Initialise selectedLaneId if missing (old save files won't have it).
    if (data.selectedLaneId == -1) {
        int idx = data.selectedTrackIndex;
        if (idx >= 0 && idx < (int)data.tracks.size() && !data.tracks[idx].lanes.empty())
            data.selectedLaneId = data.tracks[idx].lanes[0].id;
    }
    rebuildInstrumentHeaders();
    reconcileLoopOrder();  // backfill loopOrder for old saves; prune stale IDs
    reconcileLoopLanes();  // backfill per-track loopLanes for old saves
    // A load is not an edit: the history of the previous song must not survive
    // into this one, or the first undo would jump to an unrelated state.
    undoStack.clear();
    redoStack.clear();
    lastCommitted = data;
    fanout();
}

void ObservableSong::rebuildInstrumentHeaders()
{
    // Reposition headers for non-empty unstacked tracks (anchored before their first lane).
    // Remove headers for non-empty stacked tracks (single combined row, no separate header).
    // Headers for empty tracks stay where they are — they were placed when the last lane left.
    std::set<int> nonEmptyUnstackedIds;
    std::set<int> nonEmptyStackedIds;
    for (const auto& t : data.tracks) {
        if (!t.lanes.empty()) {
            if (!t.stackedLanes) nonEmptyUnstackedIds.insert(t.id);
            else                 nonEmptyStackedIds.insert(t.id);
        }
    }

    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [&nonEmptyUnstackedIds, &nonEmptyStackedIds](const RowRef& r) {
                return r.kind == RowKind::Header &&
                       (nonEmptyUnstackedIds.count(r.id) || nonEmptyStackedIds.count(r.id));
            }),
        data.rowOrder.end());

    for (const auto& t : data.tracks) {
        if (t.stackedLanes || t.lanes.empty()) continue;
        int firstLaneId = t.lanes[0].id;
        for (int i = 0; i < (int)data.rowOrder.size(); i++) {
            if (data.rowOrder[i].kind == RowKind::Lane && data.rowOrder[i].id == firstLaneId) {
                data.rowOrder.insert(data.rowOrder.begin() + i, RowRef{RowKind::Header, t.id});
                break;
            }
        }
    }
}

void ObservableSong::reconcileLoopOrder()
{
    std::set<int> trackIds;
    for (const auto& t : data.tracks) trackIds.insert(t.id);

    // Drop IDs that no longer reference a track.
    data.loopOrder.erase(
        std::remove_if(data.loopOrder.begin(), data.loopOrder.end(),
            [&trackIds](int id) { return !trackIds.count(id); }),
        data.loopOrder.end());

    // Append any track missing from loopOrder, in current track order.
    std::set<int> present(data.loopOrder.begin(), data.loopOrder.end());
    for (const auto& t : data.tracks)
        if (!present.count(t.id)) data.loopOrder.push_back(t.id);
}

void ObservableSong::moveLoopInstrument(int trackId, int insertBeforeTrackId)
{
    if (trackId == insertBeforeTrackId) return;
    reconcileLoopOrder();  // ensure loopOrder is consistent before mutating

    auto& order = data.loopOrder;
    auto src = std::find(order.begin(), order.end(), trackId);
    if (src == order.end()) return;
    order.erase(src);

    auto dst = (insertBeforeTrackId < 0)
        ? order.end()
        : std::find(order.begin(), order.end(), insertBeforeTrackId);
    order.insert(dst, trackId);
    notify();
}

void ObservableSong::reconcileLoopLanes()
{
    for (auto& t : data.tracks) {
        std::set<int> laneIds;
        for (const auto& l : t.lanes) laneIds.insert(l.id);

        // Drop IDs that no longer reference a lane in this track.
        t.loopLanes.erase(
            std::remove_if(t.loopLanes.begin(), t.loopLanes.end(),
                [&laneIds](int id) { return !laneIds.count(id); }),
            t.loopLanes.end());

        // Append any lane missing from loopLanes, in current lane order.
        std::set<int> present(t.loopLanes.begin(), t.loopLanes.end());
        for (const auto& l : t.lanes)
            if (!present.count(l.id)) t.loopLanes.push_back(l.id);
    }
}

bool ObservableSong::canMoveLaneToTrack(int laneId, int destTrackId) const
{
    // Resolve the lane's source track and pattern drum-ness.
    int patId = -1, srcTrackId = -1, srcLaneCount = 0;
    for (const auto& t : data.tracks)
        for (const auto& l : t.lanes)
            if (l.id == laneId) {
                patId = l.patternId; srcTrackId = t.id; srcLaneCount = (int)t.lanes.size();
            }
    if (patId < 0) return false;

    // An instrument must keep at least one pattern: refuse moving the last lane
    // out of its track (same-track reorders are unaffected).
    if (destTrackId != srcTrackId && srcLaneCount <= 1) return false;

    bool patIsDrum = false;
    for (const auto& p : data.patterns)
        if (p.id == patId) { patIsDrum = (p.type == PatternType::DRUM); break; }

    int destInstr = 0;
    for (const auto& t : data.tracks)
        if (t.id == destTrackId) { destInstr = t.instrumentId; break; }
    return patIsDrum == data.instrumentIsDrum(destInstr);
}

bool ObservableSong::moveLoopPattern(int laneId, int destTrackId, int beforeLaneId)
{
    // Locate the source track owning this lane.
    Track* srcTrack = nullptr;
    for (auto& t : data.tracks)
        for (const auto& l : t.lanes)
            if (l.id == laneId) { srcTrack = &t; break; }
    if (!srcTrack) return false;

    Track* destTrack = nullptr;
    for (auto& t : data.tracks)
        if (t.id == destTrackId) { destTrack = &t; break; }
    if (!destTrack) return false;

    if (!canMoveLaneToTrack(laneId, destTrackId)) return false;

    // ---- Same instrument: reorder this track's loop-lane order only. ----
    if (srcTrack->id == destTrackId) {
        reconcileLoopLanes();
        auto& order = srcTrack->loopLanes;
        auto src = std::find(order.begin(), order.end(), laneId);
        if (src == order.end()) return false;
        if (beforeLaneId == laneId) return false;  // dropping onto itself
        order.erase(src);
        auto dst = (beforeLaneId < 0)
            ? order.end()
            : std::find(order.begin(), order.end(), beforeLaneId);
        order.insert(dst, laneId);
        notify();
        return true;
    }

    // ---- Different instrument: reparent the lane. ----
    // canMoveLaneToTrack already guarantees the source keeps at least one lane.
    auto it = std::find_if(srcTrack->lanes.begin(), srcTrack->lanes.end(),
        [laneId](const Lane& l) { return l.id == laneId; });
    if (it == srcTrack->lanes.end()) return false;
    Lane lane = std::move(*it);
    srcTrack->lanes.erase(it);

    // Re-route the lane's pattern to the destination instrument.
    int destInstr = destTrack->instrumentId;
    for (auto& p : data.patterns)
        if (p.id == lane.patternId) { p.instrumentId = destInstr; break; }

    // rowOrder: remove the moved lane, then reinsert after the dest track's last
    // lane row so it shows up last under that instrument in the song editor.
    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [laneId](const RowRef& r) { return r.kind == RowKind::Lane && r.id == laneId; }),
        data.rowOrder.end());

    std::set<int> destLaneIds;
    for (const auto& l : destTrack->lanes) destLaneIds.insert(l.id);
    int insertAt = (int)data.rowOrder.size();
    for (int i = (int)data.rowOrder.size() - 1; i >= 0; i--)
        if (data.rowOrder[i].kind == RowKind::Lane && destLaneIds.count(data.rowOrder[i].id))
            { insertAt = i + 1; break; }
    if (destTrack->lanes.empty()) {
        // Dest track had no lanes — anchor right after its header row.
        for (int i = 0; i < (int)data.rowOrder.size(); i++)
            if (data.rowOrder[i].kind == RowKind::Header && data.rowOrder[i].id == destTrackId)
                { insertAt = i + 1; break; }
    }
    data.rowOrder.insert(data.rowOrder.begin() + insertAt, RowRef{RowKind::Lane, lane.id});

    destTrack->lanes.push_back(std::move(lane));

    // Loop order: drop from source, insert at the drop position in dest.
    srcTrack->loopLanes.erase(
        std::remove(srcTrack->loopLanes.begin(), srcTrack->loopLanes.end(), laneId),
        srcTrack->loopLanes.end());
    {
        auto& order = destTrack->loopLanes;
        auto dst = (beforeLaneId < 0)
            ? order.end()
            : std::find(order.begin(), order.end(), beforeLaneId);
        order.insert(dst, laneId);
    }

    // Keep selection valid: if the moved lane was selected, follow it.
    if (data.selectedLaneId == laneId)
        data.selectedTrackIndex = trackIndexForId(destTrackId);

    rebuildInstrumentHeaders();
    reconcileLoopLanes();
    notify();
    return true;
}

void ObservableSong::sortBpms()
{
    std::sort(data.bpms.begin(), data.bpms.end(),
        [](const BpmMarker& a, const BpmMarker& b) { return a.bar < b.bar; });

    // A ramp may never reach into the marker that follows it — bpmAtBar() and the
    // tempo map both assume one marker governs each stretch. Enforced here, once,
    // so no caller can produce an overlap by moving a marker into a ramp's path.
    // This is also where a ramp's start tempo is derived from the marker before
    // it, so no caller has to supply a value the song already knows.
    for (size_t i = 0; i < data.bpms.size(); i++) {
        BpmMarker& m = data.bpms[i];
        if (!m.isRamp()) continue;
        // The first marker has no earlier tempo to ramp away from; it keeps its own.
        if (i > 0) {
            const BpmMarker& prev = data.bpms[i - 1];
            m.bpm = prev.isRamp() ? prev.endBpm : prev.bpm;
        }
        int room = (i + 1 < data.bpms.size() ? data.bpms[i + 1].bar : m.bar + timeSettings::rampMaxBars)
                 - m.bar;
        m.lengthBars = std::clamp(m.lengthBars, 1,
                                  std::max(1, std::min(room, timeSettings::rampMaxBars)));
    }
}

void ObservableSong::sortTimeSigs()
{
    std::sort(data.timeSigs.begin(), data.timeSigs.end(),
        [](const TimeSigMarker& a, const TimeSigMarker& b) { return a.bar < b.bar; });
}

void ObservableSong::setBpm(int bar, float bpm)
{
    reanchoringTempo([&] {
        BpmMarker* m = nullptr;
        for (auto& b : data.bpms)
            if (b.bar == bar) { m = &b; break; }
        if (m) m->bpm = bpm;
        else   data.bpms.push_back({bar, bpm});
        // Also re-derives the start of any ramp that follows this marker.
        sortBpms();
        notify();
    });
}

void ObservableSong::setBpmMarker(int bar, float bpm, timeSettings::TempoCurve curve,
                                  int lengthBars, float endBpm)
{
    if (bar < 0) return;
    reanchoringTempo([&] {
        BpmMarker* m = nullptr;
        for (auto& b : data.bpms)
            if (b.bar == bar) { m = &b; break; }
        if (!m) {
            data.bpms.push_back({bar, bpm});
            sortBpms();
            for (auto& b : data.bpms)
                if (b.bar == bar) { m = &b; break; }
        }

        // A ramp's bpm is derived below, so what is passed in only matters for an
        // immediate marker — or for the first marker, which has nothing to inherit.
        m->bpm   = bpm;
        m->curve = curve;
        if (curve == timeSettings::TempoCurve::Linear) {
            m->lengthBars = std::max(1, lengthBars);
            m->endBpm     = endBpm;
        }
        // Derives the ramp's start, and shortens it if it does not fit before the
        // next marker.
        sortBpms();
        notify();
    });
}

void ObservableSong::removeBpm(int bar)
{
    if (bar == 0) return;
    reanchoringTempo([&] {
        data.bpms.erase(std::remove_if(data.bpms.begin(), data.bpms.end(),
            [bar](const BpmMarker& m) { return m.bar == bar; }), data.bpms.end());
        notify();
    });
}

void ObservableSong::moveBpmMarker(int fromBar, int toBar)
{
    if (fromBar == 0) return;
    auto it = std::find_if(data.bpms.begin(), data.bpms.end(),
        [fromBar](const BpmMarker& m) { return m.bar == fromBar; });
    if (it == data.bpms.end()) return;
    reanchoringTempo([&] {
        // Move the whole marker, ramp and all — not just its tempo.
        BpmMarker moved = *it;
        moved.bar = toBar;
        data.bpms.erase(it);
        data.bpms.erase(std::remove_if(data.bpms.begin(), data.bpms.end(),
            [toBar](const BpmMarker& m) { return m.bar == toBar; }), data.bpms.end());
        // sortBpms() shortens the ramp if the destination leaves it less room.
        data.bpms.push_back(moved);
        sortBpms();
        notify();
    });
}

int ObservableSong::resizeBpmRamp(int bar, int newBar, int newEndBar)
{
    auto it = std::find_if(data.bpms.begin(), data.bpms.end(),
        [bar](const BpmMarker& m) { return m.bar == bar; });
    if (it == data.bpms.end() || !it->isRamp()) return bar;

    // Bar 0 is fixed, as everywhere else: its left edge cannot move.
    int hi = maxRampEndBar(bar);
    if (bar == 0) newBar = 0;
    else          newBar = std::clamp(newBar, std::max(1, minRampStartBar(bar)), hi - 1);
    newEndBar = std::clamp(newEndBar, newBar + 1,
                           std::min(hi, newBar + timeSettings::rampMaxBars));
    if (newBar == bar && newEndBar == it->rampEndBar()) return bar;

    reanchoringTempo([&] {
        BpmMarker moved  = *it;
        moved.bar        = newBar;
        moved.lengthBars = newEndBar - newBar;
        data.bpms.erase(it);
        if (newBar != bar)
            data.bpms.erase(std::remove_if(data.bpms.begin(), data.bpms.end(),
                [newBar](const BpmMarker& m) { return m.bar == newBar; }), data.bpms.end());
        data.bpms.push_back(moved);
        sortBpms();
        notify();
    });
    return newBar;
}

const BpmMarker* ObservableSong::bpmMarkerAt(int bar) const
{
    for (const auto& m : data.bpms)
        if (m.bar == bar) return &m;
    return nullptr;
}

float ObservableSong::inheritedBpmAt(int bar) const
{
    float bpm = 0.0f;
    for (const auto& m : data.bpms) {
        if (m.bar >= bar) break;          // relies on bpms being sorted
        bpm = m.isRamp() ? m.endBpm : m.bpm;
    }
    return bpm;
}

int ObservableSong::minRampStartBar(int bar) const
{
    // The end of the previous marker's own ramp, or its bar for a plain marker.
    int lo = 0;
    for (const auto& m : data.bpms) {
        if (m.bar >= bar) break;
        lo = std::max(m.rampEndBar(), m.bar + 1);
    }
    return lo;
}

int ObservableSong::maxRampEndBar(int bar) const
{
    for (const auto& m : data.bpms)
        if (m.bar > bar) return m.bar;
    return bar + timeSettings::rampMaxBars;
}

float ObservableSong::bpmAtBar(float bar) const
{
    const BpmMarker* gov = nullptr;
    for (const auto& m : data.bpms) {
        if ((float)m.bar <= bar) gov = &m;
        else break;                       // relies on bpms being sorted
    }
    if (!gov) return 120.0f;
    if (!gov->isRamp()) return gov->bpm;
    if (bar >= (float)gov->rampEndBar()) return gov->endBpm;

    // Stepped, not continuous: the tempo holds for a whole beat and jumps at the
    // beat boundary, which is what makes a ramp a run of constant-tempo segments.
    // The beat grid comes from the time signature at the ramp's start — an
    // interior signature change still gets its own segment (so bar lengths stay
    // right) but does not re-grid the ramp's steps.
    int top, bottom;
    timeSigAt(gov->bar, top, bottom);
    int totalBeats = std::max(1, gov->lengthBars * top);
    int j          = std::clamp((int)((bar - (float)gov->bar) * (float)top), 0, totalBeats - 1);
    return gov->bpm + (gov->endBpm - gov->bpm) * (float)j / (float)totalBeats;
}

float ObservableSong::cpmAt(int bar) const
{
    // effectiveBeatAt, not beatAt: a BPM number counts the meter's beats, so Loop
    // Mode's own beat unit changes what crotchets-per-minute it works out to.
    return bpmAt(bar) * (float)timeSettings::beatCrotchets(effectiveBeatAt(bar));
}

void ObservableSong::setTimeSig(int bar, int top, int bottom, timeSettings::BeatUnit beat)
{
    for (auto& m : data.timeSigs) {
        if (m.bar == bar) {
            m.top = top; m.bottom = bottom; m.beat = beat;
            notify();
            return;
        }
    }
    data.timeSigs.push_back({bar, top, bottom, beat});
    sortTimeSigs();
    notify();
}

void ObservableSong::removeTimeSig(int bar)
{
    if (bar == 0) return;
    data.timeSigs.erase(std::remove_if(data.timeSigs.begin(), data.timeSigs.end(),
        [bar](const TimeSigMarker& m) { return m.bar == bar; }), data.timeSigs.end());
    notify();
}

void ObservableSong::moveTimeSigMarker(int fromBar, int toBar)
{
    if (fromBar == 0) return;
    auto it = std::find_if(data.timeSigs.begin(), data.timeSigs.end(),
        [fromBar](const TimeSigMarker& m) { return m.bar == fromBar; });
    if (it == data.timeSigs.end()) return;
    int top = it->top, bottom = it->bottom;
    timeSettings::BeatUnit beat = it->beat;
    data.timeSigs.erase(it);
    data.timeSigs.erase(std::remove_if(data.timeSigs.begin(), data.timeSigs.end(),
        [toBar](const TimeSigMarker& m) { return m.bar == toBar; }), data.timeSigs.end());
    data.timeSigs.push_back({toBar, top, bottom, beat});
    sortTimeSigs();
    notify();
}

void ObservableSong::timeSigAt(int bar, int& top, int& bottom) const
{
    top = 4; bottom = 4;
    for (auto& m : data.timeSigs) {
        if (m.bar <= bar) { top = m.top; bottom = m.bottom; }
        else break;
    }
}

timeSettings::BeatUnit ObservableSong::beatAt(int bar) const
{
    timeSettings::BeatUnit beat = timeSettings::beatUnitDefault;
    for (auto& m : data.timeSigs) {
        if (m.bar <= bar) beat = m.beat;
        else break;
    }
    return beat;
}

double ObservableSong::secondsPerBarAt(int bar) const
{
    int top, bottom;
    effectiveTimeSigAt(bar, top, bottom);
    return timeSettings::secondsPerBar(timeSettings::barCrotchets(top, bottom), cpmAt(bar));
}

const Pattern* ObservableSong::patternById(int patternId) const
{
    for (const auto& p : data.patterns)
        if (p.id == patternId) return &p;
    return nullptr;
}

float ObservableSong::patternBeatsPerBar(int bar, const Pattern& pat) const
{
    int top, bottom;
    effectiveTimeSigAt(bar, top, bottom);
    return (float)timeSettings::patternBeatsPerBar(
        timeSettings::barCrotchets(top, bottom), effectiveBeatAt(bar),
        pat.timeSigBottom, pat.beat);
}

float ObservableSong::patternBeatsPerBar(int bar, int patternId) const
{
    if (const Pattern* pat = patternById(patternId))
        return patternBeatsPerBar(bar, *pat);
    int top, bottom;
    effectiveTimeSigAt(bar, top, bottom);
    return (float)top;
}

// ---------------------------------------------------------------------------

void ObservableSong::buildTempoMap() const
{
    // Breakpoints: every tempo and time-signature marker, plus — for a linear
    // ramp — one per beat of the ramp and one at its end, since the ramp's tempo
    // steps at each of those. Bar 0 is always present so the map covers the whole
    // timeline. Kept in doubles: a beat boundary is a fractional bar.
    std::set<double> breakpoints;
    breakpoints.insert(0.0);
    for (auto& m : data.timeSigs) breakpoints.insert((double)m.bar);
    for (auto& m : data.bpms) {
        breakpoints.insert((double)m.bar);
        if (!m.isRamp()) continue;
        int top, bottom;
        timeSigAt(m.bar, top, bottom);
        int totalBeats = std::max(1, m.lengthBars * top);
        for (int j = 1; j <= totalBeats; j++)
            breakpoints.insert((double)m.bar + (double)j / (double)top);
    }

    // A tempo the user typed adds NO breakpoint of its own — that is the anchor rule
    // (see the header). Its anchor is already one of the breakpoints above, and so is
    // the marker that ends it, so all it does below is recolour the segments between
    // them: they keep their own starts and their own time signatures, and every one of
    // them reports the register's value instead of the marker's. The map's breakpoints
    // are therefore always exactly the song's markers, so no tempo change can sound
    // where the rulers show nothing.
    const double overrideEnd = globalBpmOn ? nextTempoBreakAfter(globalBpmBar) : 0.0;

    tempoMapCache.clear();
    tempoMapCache.reserve(breakpoints.size());

    double accSecs = 0.0;
    for (double bar : breakpoints) {
        if (!tempoMapCache.empty()) {
            const auto& prev = tempoMapCache.back();
            accSecs += (bar - (double)prev.bar)
                     * timeSettings::secondsPerBar(prev.barCrotchets, prev.cpm);
        }
        int top, bottom;
        timeSigAt((int)bar, top, bottom);
        // Every breakpoint is a beat boundary of any ramp covering it, so the
        // stepped bpmAtBar() is genuinely constant across the segment.
        // The anchor is one of these breakpoints, so a tolerance covers only its
        // narrowing to a float on the way in (and out of the plugin's loop atom) —
        // breakpoints are a beat apart at the closest, far beyond this.
        const bool overridden = globalBpmOn && bar >= (double)globalBpmBar - 1.0e-6
                                            && bar <  overrideEnd;
        float bpm = overridden ? globalBpm : bpmAtBar((float)bar);
        float cpm = bpm * (float)timeSettings::beatCrotchets(beatAt((int)bar));
        tempoMapCache.push_back({(float)bar, cpm, top,
                                 timeSettings::barCrotchets(top, bottom), accSecs});
    }
    tempoMapDirty = false;
}

const std::vector<timeSettings::TempoSegment>& ObservableSong::songTempoMap() const
{
    if (tempoMapDirty) buildTempoMap();
    return tempoMapCache;
}

const std::vector<timeSettings::TempoSegment>& ObservableSong::tempoMap() const
{
    const auto& full = songTempoMap();
    if (!tempoHold) return full;
    if (heldMapDirty) {
        // Keep the run up to and including the segment covering the hold bar and drop
        // the rest, so that segment's tempo and time signature extrapolate for as
        // long as Loop Mode lasts. Everything before it is left exactly as it was,
        // which is what makes the truncation seamless for a clock sitting inside it —
        // no re-anchor needed on the way in. The kept segment need not start on the
        // hold bar (nothing puts a breakpoint there any more): it is simply the last
        // one the bar has reached, which carries the tempo and the meter in force.
        heldMapCache.clear();
        for (const auto& seg : full) {
            if (seg.bar > holdBar && !heldMapCache.empty()) break;
            heldMapCache.push_back(seg);
        }
        // Loop Mode's own meter, if the Loop Editor has set one. It is *split off* at
        // the hold bar rather than written over the kept segment: rewriting in place
        // would change bar<->seconds for the stretch between that segment's start and
        // the hold bar as well — retroactively, moving a position the clock has
        // already passed. Split, everything up to the hold bar keeps the song's meter
        // and its cumulative seconds, so the clock is continuous across the entry and
        // needs no re-anchor, exactly as the plain truncation above does.
        if (loopTimeSigSet() && !heldMapCache.empty()) {
            const auto& last  = heldMapCache.back();
            const double secs = last.startSecs
                              + ((double)holdBar - (double)last.bar)
                                * timeSettings::secondsPerBar(last.barCrotchets, last.cpm);
            // The BPM number keeps its value and changes meaning with the beat unit,
            // the way it does everywhere else: it counts the meter's beats, so the
            // crotchets-per-minute it works out to moves with the new beat.
            const float cpm = globalBpmAt(holdBar)
                            * (float)timeSettings::beatCrotchets(loopSigBeat);
            const timeSettings::TempoSegment loopSeg{
                holdBar, cpm, loopSigTop,
                timeSettings::barCrotchets(loopSigTop, loopSigBottom), secs };
            // A kept segment starting exactly on the hold bar is replaced rather than
            // followed: two segments at the same bar would make the lookup ambiguous.
            // Its startSecs is what loopSeg already carries, so nothing is lost.
            if (last.bar >= holdBar - 1.0e-4f) heldMapCache.back() = loopSeg;
            else                               heldMapCache.push_back(loopSeg);
        }
        heldMapDirty = false;
    }
    return heldMapCache;
}

// Where a tempo the user typed at `bar` stops applying: the next tempo marker after
// it, which is the marker writing the register as playback reaches it. A ramp already
// under way at `bar` is *not* a bound — its remaining steps belong to the marker the
// typed value is standing in for. tempoForever when nothing lies ahead.
double ObservableSong::nextTempoBreakAfter(double bar) const
{
    double next = tempoForever;
    for (const auto& m : data.bpms)
        if ((double)m.bar > bar && (double)m.bar < next) next = (double)m.bar;
    return next;
}

// The last tempo breakpoint at or before `bar`: a marker, one of a ramp's per-beat
// steps, or bar 0. Deliberately NOT the time-signature markers — a meter change is
// already its own segment, and anchoring the register on one would put a tempo change
// at a marker that says nothing about tempo. Mirrors the breakpoints buildTempoMap()
// lays down, and computes a ramp's steps with the same arithmetic so an anchor lands
// exactly on one.
double ObservableSong::tempoBreakAtOrBefore(double bar) const
{
    double at = 0.0;
    for (const auto& m : data.bpms) {
        if ((double)m.bar > bar) break;          // relies on bpms being sorted
        at = (double)m.bar;
        if (!m.isRamp()) continue;
        int top, bottom;
        timeSigAt(m.bar, top, bottom);
        int totalBeats = std::max(1, m.lengthBars * top);
        for (int j = 1; j <= totalBeats; j++) {
            double step = (double)m.bar + (double)j / (double)top;
            if (step > bar) break;
            at = step;
        }
    }
    return at;
}

bool ObservableSong::overrideCovers(float bar) const
{
    return globalBpmOn && bar >= globalBpmBar
           && (tempoHold || (double)bar < nextTempoBreakAfter(globalBpmBar));
}

float ObservableSong::globalBpmAt(float bar) const
{
    return overrideCovers(bar) ? globalBpm : bpmAtBar(bar);
}

void ObservableSong::setGlobalBpm(float bpm, float fromBar)
{
    if (bpm <= 0.0f) return;
    // Same treatment a marker edit gets: the map under the rolling clock changes, so
    // pin the playhead to its musical position and let it advance at the new rate
    // rather than scrub. reanchoringTempo() also covers a stopped transport, whose
    // parked position is re-derived through the map.
    reanchoringTempo([&] {
        // Where it applies from: the last tempo breakpoint at or before the playhead,
        // never the playhead itself (the anchor rule — see the header). Already inside
        // the stretch the register governs? Then this is a change of value, not of
        // place: re-snapping could only move the anchor forward onto a ramp step and
        // hand the bars behind it back to the ramp, retiming what has already played.
        if (!overrideCovers(fromBar))
            globalBpmBar = (float)tempoBreakAtOrBefore(std::max(0.0f, fromBar));
        globalBpmOn  = true;
        globalBpm    = bpm;
        tempoFanout();   // the tempo channel only — not notify(), and not fanout()
    });
}

void ObservableSong::resetGlobalTempo()
{
    // Deliberately NOT part of loadTimeline(). That is also how the plugin ships an
    // ordinary edit from the UI to the DSP, so clearing there wiped the DSP's register
    // whenever anything in the song changed — settling the mode was enough to do it,
    // which is exactly the "Loop Mode reverts to the song tempo" the user saw. Opening
    // a different project is the only thing that should forget a jam tempo.
    globalBpmOn = false;
    tempoHold   = false;
    tempoFanout();
}

void ObservableSong::readTempoFromMap(float bar)
{
    // The run the typed tempo belonged to has ended — the playhead was repositioned, or
    // playback stopped — so the register goes back to being whatever the song's markers
    // say where it now sits. A typed tempo does not survive a jump it did not make, and
    // does not outlive the pass it was typed during. Cheap to call on every seek and
    // every stop: once the override is off there is nothing left to undo, and the first
    // test short-circuits.
    if (!globalBpmOn || tempoHold) return;
    reanchoringTempo([&] {
        // Keep the register's value honest even with the override off: it is what the
        // LV2 mirror ships, and it should read as the tempo actually in force.
        globalBpm    = bpmAtBar(std::max(0.0f, bar));
        globalBpmOn  = false;
        globalBpmBar = 0.0f;
        tempoFanout();
    });
}

void ObservableSong::holdTempo(float atBar)
{
    // Adopt whatever is in force here as the global tempo, so the hold has a value of
    // its own and releasing it later carries that value into Song Mode. The anchor
    // follows the same rule as a typed tempo, and for the same reason: it outlives the
    // hold, so an anchor at the frozen bar would be an unmarked tempo change sitting
    // in the song map from the moment Loop Mode ends. The hold bar is kept separately
    // — that one IS the frozen bar, and only bounds the held map.
    globalBpm = globalBpmAt(atBar);
    if (!overrideCovers(atBar))
        globalBpmBar = (float)tempoBreakAtOrBefore(std::max(0.0f, atBar));
    holdBar      = std::max(0.0f, atBar);
    globalBpmOn  = true;
    tempoHold    = true;
    tempoMapDirty = true;
    heldMapDirty  = true;
}

void ObservableSong::mirrorGlobalBpm(bool on, float bpm, float fromBar, bool held,
                                     float atHoldBar)
{
    // Both bars are mirrored as sent: the UI already snapped the anchor against the
    // same markers this side holds, so re-deriving it here could only disagree.
    globalBpmOn   = on && bpm > 0.0f;
    globalBpm     = bpm;
    globalBpmBar  = std::max(0.0f, fromBar);
    holdBar       = std::max(0.0f, atHoldBar);
    tempoHold     = held;
    tempoMapDirty = true;
    heldMapDirty  = true;
}

void ObservableSong::releaseTempoHold()
{
    // The value stays: a tempo set while jamming carries into the song, now bounded
    // by the next marker like any other global tempo.
    tempoHold = false;
}

void ObservableSong::setLoopTimeSig(int top, int bottom, timeSettings::BeatUnit beat)
{
    if (top == loopSigTop && bottom == loopSigBottom && beat == loopSigBeat) return;
    // Re-anchoring, exactly as a tempo change is: a new meter changes how long a bar
    // lasts, so a clock deriving its bar from a frame count would scrub every playhead
    // if the position were not pinned across the change.
    reanchoringTempo([&] {
        loopSigTop    = top;
        loopSigBottom = bottom;
        loopSigBeat   = beat;
    });
    // The tempo channel, not notify(): this is a register, not song content, so it
    // must not mark the project's timeline dirty or fire the editors' full redraw.
    tempoFanout();
}

void ObservableSong::mirrorLoopTimeSig(int top, int bottom, int beatIdx)
{
    loopSigTop    = top;
    loopSigBottom = bottom;
    loopSigBeat   = timeSettings::beatUnitAt(beatIdx);
    tempoMapDirty = true;
    heldMapDirty  = true;
}

// The loop register applies only inside the held stretch — from the hold bar onward,
// and only while Loop Mode holds the map. Anywhere else the song's markers rule.
bool ObservableSong::loopSigCovers(int bar) const
{
    return tempoHold && loopTimeSigSet() && (float)bar >= holdBar - 1.0e-4f;
}

void ObservableSong::effectiveTimeSigAt(int bar, int& top, int& bottom) const
{
    if (loopSigCovers(bar)) { top = loopSigTop; bottom = loopSigBottom; return; }
    timeSigAt(bar, top, bottom);
}

timeSettings::BeatUnit ObservableSong::effectiveBeatAt(int bar) const
{
    return loopSigCovers(bar) ? loopSigBeat : beatAt(bar);
}

double ObservableSong::barToSeconds(float targetBar) const
{
    if (targetBar <= 0.0f) return 0.0;
    return timeSettings::mapBarToSeconds(tempoMap(), targetBar);
}

double ObservableSong::songBarToSeconds(float targetBar) const
{
    if (targetBar <= 0.0f) return 0.0;
    return timeSettings::mapBarToSeconds(songTempoMap(), targetBar);
}

float ObservableSong::secondsToBar(double secs) const
{
    return (float)timeSettings::mapSecondsToBar(tempoMap(), secs);
}

void ObservableSong::secondsToBarBeat(double secs, int& bar, int& beat) const
{
    float barF   = secondsToBar(secs);
    int   barInt = (int)barF;
    int   top, bottom;
    effectiveTimeSigAt(barInt, top, bottom);
    bar  = barInt + 1;
    beat = (int)((barF - (float)barInt) * top) + 1;
}

// ---------------------------------------------------------------------------
// Instrument management

int ObservableSong::addInstrument(std::string name, bool isDrum)
{
    int id = nextId++;
    data.instruments.push_back({id, std::move(name), isDrum});
    notify();
    return id;
}

void ObservableSong::renameInstrument(int instrId, std::string name)
{
    for (auto& i : data.instruments)
        if (i.id == instrId) { i.name = std::move(name); notify(); return; }
}

// Give `name` a number after it if something in `list` already has it.
template <typename T>
static void numberClashingName(const std::vector<T>& list, std::string& name)
{
    const std::string base = name;
    for (int n = 2;; ++n) {
        bool taken = false;
        for (const auto& s : list) taken = taken || s.name == name;
        if (!taken) return;
        name = base + " (" + std::to_string(n) + ")";
    }
}

int ObservableSong::addCustomScale(Tuning t)
{
    auto& scales = data.customScales;
    for (int i = 0; i < (int)scales.size(); ++i)
        if (scales[i].cents == t.cents && scales[i].kind == t.kind &&
            scales[i].stepCents == t.stepCents && scales[i].groupSteps == t.groupSteps)
            return -1;
    t.baseOctave = 4;
    numberClashingName(scales, t.name);
    scales.push_back(std::move(t));
    notify();
    return (int)scales.size() - 1;
}

void ObservableSong::removeCustomScale(int index)
{
    if (index < 0 || index >= (int)data.customScales.size()) return;
    data.customScales.erase(data.customScales.begin() + index);
    notify();
}

int ObservableSong::addCustomKeyMap(KeyMap m)
{
    auto& maps = data.customKeyMaps;
    for (const auto& have : maps)
        if (have.sameMapping(m)) return -1;
    numberClashingName(maps, m.name);
    maps.push_back(std::move(m));
    notify();
    return (int)maps.size() - 1;
}

void ObservableSong::setConcertPitch(double hz)
{
    hz = std::clamp(hz, kMinConcertPitch, kMaxConcertPitch);
    if (hz == data.concertPitch) return;
    data.concertPitch = hz;
    notify();
}

void ObservableSong::removeCustomKeyMap(int index)
{
    if (index < 0 || index >= (int)data.customKeyMaps.size()) return;
    data.customKeyMaps.erase(data.customKeyMaps.begin() + index);
    notify();
}

void ObservableSong::removeInstrument(int instrId)
{
    data.instruments.erase(
        std::remove_if(data.instruments.begin(), data.instruments.end(),
            [instrId](const Instrument& i) { return i.id == instrId; }),
        data.instruments.end());
    notify();
}

// ---------------------------------------------------------------------------
// Track management

int ObservableSong::addTrack(int instrumentId, int patternId, int atIndex)
{
    int id     = nextId++;
    int laneId = nextId++;
    Lane lane{laneId, patternId};
    Track newTrack;
    newTrack.id           = id;
    newTrack.instrumentId = instrumentId;
    newTrack.lanes.push_back(std::move(lane));
    data.tracks.push_back(std::move(newTrack));
    RowRef ref{RowKind::Lane, laneId};
    if (atIndex >= 0 && atIndex <= (int)data.rowOrder.size())
        data.rowOrder.insert(data.rowOrder.begin() + atIndex, ref);
    else
        data.rowOrder.push_back(ref);
    rebuildInstrumentHeaders();
    reconcileLoopOrder();
    reconcileLoopLanes();
    notify();
    return id;
}

int ObservableSong::trackIndexForId(int trackId) const
{
    for (int i = 0; i < (int)data.tracks.size(); i++)
        if (data.tracks[i].id == trackId) return i;
    return -1;
}

int ObservableSong::trackIndexForLaneId(int laneId) const
{
    for (int i = 0; i < (int)data.tracks.size(); i++)
        for (const auto& l : data.tracks[i].lanes)
            if (l.id == laneId) return i;
    return -1;
}

int ObservableSong::trackIdForLaneId(int laneId) const
{
    for (const auto& t : data.tracks)
        for (const auto& l : t.lanes)
            if (l.id == laneId) return t.id;
    return -1;
}

int ObservableSong::instrumentIdForTrack(int trackId) const
{
    for (const auto& t : data.tracks)
        if (t.id == trackId) return t.instrumentId;
    return 0;
}

ObservableSong::TrackMenuFlags ObservableSong::trackMenuFlags(int trackId) const
{
    TrackMenuFlags flags;
    for (const auto& t : data.tracks) {
        if (t.id != trackId) continue;
        flags.canRemoveLane  = !t.stackedLanes && !t.lanes.empty();
        flags.canOpenPattern = !t.stackedLanes && !t.lanes.empty();
        // A collapsed track's automation rows are hidden, so a new one would be too.
        flags.canAddParam    = !t.stackedLanes;
        if (!t.lanes.empty()) {
            int patId = t.lanes[0].patternId;
            for (const auto& p : data.patterns)
                if (p.id == patId) { flags.isDrumTrack = (p.type == PatternType::DRUM); break; }
        }
        break;
    }
    return flags;
}

int ObservableSong::paramLaneInsertIndex(int trackId) const
{
    // Insert after the last visible lane row belonging to this track.
    for (const auto& t : data.tracks) {
        if (t.id != trackId || t.lanes.empty()) continue;
        for (int li = (int)t.lanes.size() - 1; li >= 0; li--) {
            int laneId = t.lanes[li].id;
            for (int i = (int)data.rowOrder.size() - 1; i >= 0; i--)
                if (data.rowOrder[i].kind == RowKind::Lane && data.rowOrder[i].id == laneId)
                    return i + 1;
        }
        break;
    }
    return -1;
}

void ObservableSong::moveRow(int from, int toGap)
{
    auto& ro = data.rowOrder;
    int n = (int)ro.size();
    if (from < 0 || from >= n) return;
    if (ro[from].kind == RowKind::Header) return;  // don't drag header rows directly
    if (toGap < 0 || toGap > n) return;
    if (toGap == from || toGap == from + 1) return;

    RowRef ref = ro[from];

    // Record which track owns this lane before we touch rowOrder
    int srcTrackId = -1;
    if (ref.kind == RowKind::Lane) {
        for (const auto& t : data.tracks)
            for (const auto& l : t.lanes)
                if (l.id == ref.id) { srcTrackId = t.id; break; }
    }

    ro.erase(ro.begin() + from);
    int insertAt = (toGap > from) ? toGap - 1 : toGap;
    ro.insert(ro.begin() + insertAt, ref);

    // When a lane row is dropped under a different track, transfer lane ownership
    if (ref.kind == RowKind::Lane && srcTrackId >= 0) {
        // Find destination track: scan backward, treating instrument headers as hard boundaries.
        // Without this, the scan would silently cross a header and steal the previous track's ID.
        int destTrackId = -1;
        for (int i = insertAt - 1; i >= 0 && destTrackId < 0; i--) {
            if (ro[i].kind == RowKind::Lane) {
                for (const auto& t : data.tracks)
                    for (const auto& l : t.lanes)
                        if (l.id == ro[i].id) { destTrackId = t.id; break; }
            } else if (ro[i].kind == RowKind::Header) {
                destTrackId = ro[i].id;  // landed immediately after this track's header
                break;
            }
        }
        for (int i = insertAt + 1; i < (int)ro.size() && destTrackId < 0; i++)
            if (ro[i].kind == RowKind::Lane)
                for (const auto& t : data.tracks)
                    for (const auto& l : t.lanes)
                        if (l.id == ro[i].id) { destTrackId = t.id; break; }

        if (destTrackId >= 0 && destTrackId != srcTrackId) {
            for (auto& src : data.tracks) {
                if (src.id != srcTrackId) continue;
                // Stacked tracks must always keep at least one lane
                if (src.stackedLanes && src.lanes.size() <= 1) break;
                auto it = std::find_if(src.lanes.begin(), src.lanes.end(),
                    [&ref](const Lane& l) { return l.id == ref.id; });
                if (it == src.lanes.end()) break;
                Lane lane = std::move(*it);
                src.lanes.erase(it);
                for (auto& dst : data.tracks)
                    if (dst.id == destTrackId) { dst.lanes.push_back(std::move(lane)); break; }
                break;
            }

            // Re-route the moved lane's pattern to the destination instrument
            // (parity with the loop editor's cross-instrument move). Only when the
            // lane actually landed in the dest track — the stacked-lane guard above
            // can refuse the move.
            int destInstr = 0, patId = -1;
            for (const auto& t : data.tracks)
                if (t.id == destTrackId) {
                    destInstr = t.instrumentId;
                    for (const auto& l : t.lanes)
                        if (l.id == ref.id) { patId = l.patternId; break; }
                    break;
                }
            for (auto& p : data.patterns)
                if (p.id == patId) { p.instrumentId = destInstr; break; }

            // Keep selection valid: if the moved lane was selected, follow it
            // (parity with moveLoopPattern). Otherwise selectedTrackIndex still
            // names the source track, the lane isn't found there, and
            // patternIdForSelectedLane() falls back to the source track's first
            // lane — so the pattern editor silently edits a different pattern.
            if (patId >= 0 && data.selectedLaneId == ref.id)
                data.selectedTrackIndex = trackIndexForId(destTrackId);
        }

        // Sync the affected track's lanes[] order to match the new rowOrder sequence.
        // This keeps laneNum (derived from lanes[] index) consistent with visual position,
        // so unnamed lanes display as "Track 1", "Track 2", etc. in their new order.
        int syncId = (destTrackId >= 0 && destTrackId != srcTrackId) ? destTrackId : srcTrackId;
        for (auto& t : data.tracks) {
            if (t.id != syncId) continue;
            std::unordered_map<int, Lane> byId;
            for (auto& l : t.lanes) byId[l.id] = std::move(l);
            t.lanes.clear();
            for (const auto& r : ro)
                if (r.kind == RowKind::Lane && byId.count(r.id))
                    t.lanes.push_back(std::move(byId[r.id]));
            break;
        }

    } else if (ref.kind == RowKind::Param) {
        // A param row belongs to the track it sits under: scan backward to the nearest
        // lane/header, then re-point the lane to that track's instrument so it routes there.
        int destTrackId = -1;
        for (int i = insertAt - 1; i >= 0 && destTrackId < 0; i--) {
            if (ro[i].kind == RowKind::Lane) {
                destTrackId = trackIdForLaneId(ro[i].id);
            } else if (ro[i].kind == RowKind::Header) {
                destTrackId = ro[i].id;
                break;
            }
        }
        if (destTrackId >= 0) {
            int instrId = 0;
            for (const auto& t : data.tracks)
                if (t.id == destTrackId) { instrId = t.instrumentId; break; }
            for (auto& lane : data.paramLanes)
                if (lane.id == ref.id) { lane.instrumentId = instrId; break; }
        }
    }

    rebuildInstrumentHeaders();
    reconcileLoopLanes();  // follow lane reparenting in the loop-editor order
    notify();
}

int ObservableSong::predictRowDropTrack(int from, int toGap) const
{
    const auto& ro = data.rowOrder;
    int n = (int)ro.size();
    if (from < 0 || from >= n || toGap < 0 || toGap > n) return -1;
    RowRef ref = ro[from];
    if (ref.kind != RowKind::Lane && ref.kind != RowKind::Param) return -1;

    // Simulate moveRow's erase + insert.
    std::vector<RowRef> tmp(ro.begin(), ro.end());
    tmp.erase(tmp.begin() + from);
    int insertAt = (toGap > from) ? toGap - 1 : toGap;
    insertAt = std::clamp(insertAt, 0, (int)tmp.size());
    tmp.insert(tmp.begin() + insertAt, ref);

    // Same scan moveRow uses: backward to the nearest lane/header (header = boundary),
    // then forward as a fallback.
    int destTrackId = -1;
    for (int i = insertAt - 1; i >= 0 && destTrackId < 0; i--) {
        if (tmp[i].kind == RowKind::Lane) destTrackId = trackIdForLaneId(tmp[i].id);
        else if (tmp[i].kind == RowKind::Header) { destTrackId = tmp[i].id; break; }
    }
    for (int i = insertAt + 1; i < (int)tmp.size() && destTrackId < 0; i++)
        if (tmp[i].kind == RowKind::Lane) destTrackId = trackIdForLaneId(tmp[i].id);
    return destTrackId;
}

void ObservableSong::moveTrack(int trackId, int insertBeforeTrackId)
{
    if (trackId == insertBeforeTrackId) return;

    auto& ro = data.rowOrder;

    // Collect lane IDs belonging to the track being moved
    std::set<int> moveLaneIds;
    for (const auto& t : data.tracks)
        if (t.id == trackId)
            for (const auto& l : t.lanes) moveLaneIds.insert(l.id);

    // Split rowOrder into the track's block and everything else
    std::vector<RowRef> block, rest;
    for (const auto& r : ro) {
        bool mine = (r.kind == RowKind::Header && r.id == trackId) ||
                    (r.kind == RowKind::Lane   && moveLaneIds.count(r.id));
        (mine ? block : rest).push_back(r);
    }
    if (block.empty()) return;

    // Find the insertion point in `rest` (before insertBeforeTrackId's first row)
    int insertAt = (int)rest.size();  // default: append at end
    if (insertBeforeTrackId >= 0) {
        std::set<int> targetLaneIds;
        for (const auto& t : data.tracks)
            if (t.id == insertBeforeTrackId)
                for (const auto& l : t.lanes) targetLaneIds.insert(l.id);
        for (int i = 0; i < (int)rest.size(); i++) {
            if ((rest[i].kind == RowKind::Header && rest[i].id == insertBeforeTrackId) ||
                (rest[i].kind == RowKind::Lane   && targetLaneIds.count(rest[i].id))) {
                insertAt = i;
                break;
            }
        }
    }

    // Rebuild rowOrder with the block at the new position
    ro.clear();
    for (int i = 0; i <= (int)rest.size(); i++) {
        if (i == insertAt)
            for (const auto& r : block) ro.push_back(r);
        if (i < (int)rest.size())
            ro.push_back(rest[i]);
    }

    // Reorder data.tracks to match the new rowOrder sequence
    int selectedTrackId = (data.selectedTrackIndex >= 0 && data.selectedTrackIndex < (int)data.tracks.size())
        ? data.tracks[data.selectedTrackIndex].id : -1;

    std::unordered_map<int, Track> byId;
    for (auto& t : data.tracks) byId[t.id] = std::move(t);
    data.tracks.clear();
    std::set<int> seen;
    for (const auto& r : ro) {
        int tid = -1;
        if (r.kind == RowKind::Header) {
            tid = r.id;
        } else if (r.kind == RowKind::Lane) {
            for (const auto& [id, t] : byId)
                for (const auto& l : t.lanes)
                    if (l.id == r.id) { tid = id; break; }
        }
        if (tid >= 0 && !seen.count(tid)) {
            seen.insert(tid);
            if (byId.count(tid)) data.tracks.push_back(std::move(byId[tid]));
        }
    }
    for (auto& [id, t] : byId)
        if (!seen.count(id)) data.tracks.push_back(std::move(t));

    // Restore selectedTrackIndex
    data.selectedTrackIndex = -1;
    for (int i = 0; i < (int)data.tracks.size(); i++)
        if (data.tracks[i].id == selectedTrackId) { data.selectedTrackIndex = i; break; }

    rebuildInstrumentHeaders();
    notify();
}

void ObservableSong::setLaneSolo(int laneId, bool s)
{
    for (auto& t : data.tracks)
        for (auto& l : t.lanes)
            if (l.id == laneId) { l.solo = s; notify(); return; }
}

void ObservableSong::setLaneMute(int laneId, bool m)
{
    for (auto& t : data.tracks)
        for (auto& l : t.lanes)
            if (l.id == laneId) { l.mute = m; notify(); return; }
}

void ObservableSong::setTrackLanesSolo(int trackId, bool s)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;
        for (auto& l : t.lanes) l.solo = s;
        notify();
        return;
    }
}

void ObservableSong::setTrackLanesMute(int trackId, bool m)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;
        for (auto& l : t.lanes) l.mute = m;
        notify();
        return;
    }
}

void ObservableSong::selectTrack(int index)
{
    data.selectedTrackIndex = index;
    if (index >= 0 && index < (int)data.tracks.size() && !data.tracks[index].lanes.empty())
        data.selectedLaneId = data.tracks[index].lanes[0].id;
    else
        data.selectedLaneId = -1;
    notifyViewState();
}

void ObservableSong::selectLane(int trackIndex, int laneId)
{
    data.selectedTrackIndex = trackIndex;
    data.selectedLaneId     = laneId;
    notifyViewState();
}

int ObservableSong::addLane(int trackId)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;

        // The new pattern takes the track's instrument (the first lane's pattern
        // may have been re-routed elsewhere), but starts as a single bar — only a clone copies the length. It is a drum
        // pattern on a drum track and a harmony pattern otherwise, even when the
        // first lane is a pianoroll (addPianorollLane() makes those).
        PatternType ptype  = PatternType::HARMONY;
        int         instrId = t.instrumentId ? t.instrumentId : defaultInstrumentId;
        if (!t.lanes.empty()) {
            for (const auto& p : data.patterns)
                if (p.id == t.lanes[0].patternId) {
                    if (p.type == PatternType::DRUM) ptype = PatternType::DRUM;
                    if (!t.instrumentId) instrId = p.instrumentId;
                    break;
                }
        }

        std::set<int> existingLaneIds;
        for (const auto& l : t.lanes) existingLaneIds.insert(l.id);

        int patId = nextId++;
        Pattern newPat;
        newPat.id           = patId;
        timeSigAt(0, newPat.timeSigTop, newPat.timeSigBottom);
        newPat.beat         = beatAt(0);
        newPat.lengthBeats  = (float)newPat.timeSigTop;
        newPat.type         = ptype;
        newPat.instrumentId = instrId;
        patternNames.assignAuto(newPat);
        data.patterns.push_back(std::move(newPat));

        int laneId = nextId++;
        t.lanes.push_back(Lane{laneId, patId});

        if (!t.stackedLanes || existingLaneIds.empty()) {
            int insertAt = (int)data.rowOrder.size();
            if (existingLaneIds.empty()) {
                // Track was empty — insert after its header row to keep it in place
                for (int i = 0; i < (int)data.rowOrder.size(); i++)
                    if (data.rowOrder[i].kind == RowKind::Header && data.rowOrder[i].id == trackId)
                        { insertAt = i + 1; break; }
            } else {
                for (int i = (int)data.rowOrder.size() - 1; i >= 0; i--)
                    if (data.rowOrder[i].kind == RowKind::Lane && existingLaneIds.count(data.rowOrder[i].id))
                        { insertAt = i + 1; break; }
            }
            data.rowOrder.insert(data.rowOrder.begin() + insertAt, RowRef{RowKind::Lane, laneId});
        }
        rebuildInstrumentHeaders();
        reconcileLoopLanes();
        // A newly added block starts selected, so the pattern editor follows it
        // straight away. The Loop Editor and the Song Editor share this one
        // selected lane, so both land on the new pattern together.
        data.selectedTrackIndex = trackIndexForId(trackId);
        data.selectedLaneId     = laneId;
        notify();
        return laneId;
    }
    return -1;
}

int ObservableSong::addPianorollLane(int trackId)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;

        // The instrument comes from the track itself; the pattern starts
        // as a single bar — only a clone copies the length.
        int instrId = t.instrumentId ? t.instrumentId : defaultInstrumentId;
        if (!t.instrumentId && !t.lanes.empty()) {
            for (const auto& p : data.patterns)
                if (p.id == t.lanes[0].patternId) {
                    instrId = p.instrumentId;
                    break;
                }
        }

        std::set<int> existingLaneIds;
        for (const auto& l : t.lanes) existingLaneIds.insert(l.id);

        int patId = nextId++;
        Pattern newPat;
        newPat.id           = patId;
        timeSigAt(0, newPat.timeSigTop, newPat.timeSigBottom);
        newPat.beat         = beatAt(0);
        newPat.lengthBeats  = (float)newPat.timeSigTop;
        newPat.type         = PatternType::PIANOROLL;
        newPat.instrumentId = instrId;
        patternNames.assignAuto(newPat);
        data.patterns.push_back(std::move(newPat));

        int laneId = nextId++;
        t.lanes.push_back(Lane{laneId, patId});

        if (!t.stackedLanes || existingLaneIds.empty()) {
            int insertAt = (int)data.rowOrder.size();
            if (existingLaneIds.empty()) {
                for (int i = 0; i < (int)data.rowOrder.size(); i++)
                    if (data.rowOrder[i].kind == RowKind::Header && data.rowOrder[i].id == trackId)
                        { insertAt = i + 1; break; }
            } else {
                for (int i = (int)data.rowOrder.size() - 1; i >= 0; i--)
                    if (data.rowOrder[i].kind == RowKind::Lane && existingLaneIds.count(data.rowOrder[i].id))
                        { insertAt = i + 1; break; }
            }
            data.rowOrder.insert(data.rowOrder.begin() + insertAt, RowRef{RowKind::Lane, laneId});
        }
        rebuildInstrumentHeaders();
        reconcileLoopLanes();
        // A newly added block starts selected, so the pattern editor follows it
        // straight away. The Loop Editor and the Song Editor share this one
        // selected lane, so both land on the new pattern together.
        data.selectedTrackIndex = trackIndexForId(trackId);
        data.selectedLaneId     = laneId;
        notify();
        return laneId;
    }
    return -1;
}

int ObservableSong::cloneLane(int trackId, int laneId)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;

        int srcPatId = -1;
        for (const auto& l : t.lanes)
            if (l.id == laneId) { srcPatId = l.patternId; break; }

        const Pattern* src = nullptr;
        for (const auto& p : data.patterns)
            if (p.id == srcPatId) { src = &p; break; }
        if (!src) return -1;

        // Deep-copy the source pattern (notes, drums and automation) with fresh
        // IDs so the clone is fully independent. Works for HARMONY, PIANOROLL
        // and DRUM patterns since the whole struct is copied.
        Pattern copy       = *src;
        copy.id            = nextId++;
        patternNames.assignDerived(copy, src->name);
        for (auto& n : copy.notes)     n.id = nextId++;
        for (auto& n : copy.drumNotes) n.id = nextId++;
        for (auto& pl : copy.paramLanes) {
            pl.id = nextId++;
            for (auto& pt : pl.points) pt.id = nextId++;
        }
        int patId = copy.id;
        data.patterns.push_back(std::move(copy));

        std::set<int> existingLaneIds;
        for (const auto& l : t.lanes) existingLaneIds.insert(l.id);

        int newLaneId = nextId++;
        t.lanes.push_back(Lane{newLaneId, patId});

        if (!t.stackedLanes || existingLaneIds.empty()) {
            int insertAt = (int)data.rowOrder.size();
            for (int i = (int)data.rowOrder.size() - 1; i >= 0; i--)
                if (data.rowOrder[i].kind == RowKind::Lane && existingLaneIds.count(data.rowOrder[i].id))
                    { insertAt = i + 1; break; }
            data.rowOrder.insert(data.rowOrder.begin() + insertAt, RowRef{RowKind::Lane, newLaneId});
        }
        rebuildInstrumentHeaders();
        reconcileLoopLanes();
        // A newly added block starts selected, so the pattern editor follows it
        // straight away. The Loop Editor and the Song Editor share this one
        // selected lane, so both land on the new pattern together.
        data.selectedTrackIndex = trackIndexForId(trackId);
        data.selectedLaneId     = newLaneId;
        notify();
        return newLaneId;
    }
    return -1;
}

void ObservableSong::setPatternName(int patId, std::string name)
{
    for (auto& p : data.patterns)
        if (p.id == patId) {
            if (patternNames.rename(p, name)) notify();
            return;
        }
}

void ObservableSong::setStackedLanes(int trackId, bool stacked)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;
        if (t.stackedLanes == stacked) return;
        if (stacked && t.lanes.empty()) return;
        t.stackedLanes = stacked;

        if (stacked) {
            // Remove non-first lane RowRefs from rowOrder
            std::set<int> collapsedIds;
            for (int j = 1; j < (int)t.lanes.size(); j++)
                collapsedIds.insert(t.lanes[j].id);
            data.rowOrder.erase(
                std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
                    [&collapsedIds](const RowRef& r) { return r.kind == RowKind::Lane && collapsedIds.count(r.id); }),
                data.rowOrder.end());
            hideParamRows(t.instrumentId);
            // Reset selectedLaneId to first lane so a row is highlighted
            if (!t.lanes.empty()) {
                bool selIsNonFirst = false;
                for (int j = 1; j < (int)t.lanes.size(); j++)
                    if (t.lanes[j].id == data.selectedLaneId) { selIsNonFirst = true; break; }
                if (selIsNonFirst) data.selectedLaneId = t.lanes[0].id;
            }
        } else {
            // Re-insert non-first lane RowRefs after the first lane's RowRef
            int insertAt = (int)data.rowOrder.size();
            if (!t.lanes.empty()) {
                int firstId = t.lanes[0].id;
                for (int i = 0; i < (int)data.rowOrder.size(); i++)
                    if (data.rowOrder[i].kind == RowKind::Lane && data.rowOrder[i].id == firstId)
                        { insertAt = i + 1; break; }
            }
            for (int j = 1; j < (int)t.lanes.size(); j++)
                data.rowOrder.insert(data.rowOrder.begin() + insertAt + (j - 1), RowRef{RowKind::Lane, t.lanes[j].id});
            showParamRows(t.instrumentId, paramLaneInsertIndex(t.id));
        }
        rebuildInstrumentHeaders();
        notify();
        return;
    }
}

// A collapsed track hides its instrument's automation rows with its extra lanes.
// They still play: only their rows leave rowOrder. Their order there is kept in
// data.paramLanes, which nothing else orders, so showParamRows() can put them back
// as they were.
void ObservableSong::hideParamRows(int instrumentId)
{
    if (instrumentId == 0) return;
    std::vector<int> shown;   // the instrument's param rows, top to bottom
    for (const auto& r : data.rowOrder)
        if (r.kind == RowKind::Param && instrumentIdForParamLane(r.id) == instrumentId)
            shown.push_back(r.id);
    if (shown.empty()) return;
    // Reorder the instrument's lanes among the slots they already occupy; rows not
    // shown (hidden by an earlier collapse) go last.
    auto rank = [&shown](int laneId) {
        auto it = std::find(shown.begin(), shown.end(), laneId);
        return it == shown.end() ? (int)shown.size() : (int)(it - shown.begin());
    };
    std::vector<size_t>    slots;
    std::vector<ParamLane> mine;
    for (size_t i = 0; i < data.paramLanes.size(); i++)
        if (data.paramLanes[i].instrumentId == instrumentId) {
            slots.push_back(i);
            mine.push_back(std::move(data.paramLanes[i]));
        }
    std::stable_sort(mine.begin(), mine.end(),
        [&](const ParamLane& a, const ParamLane& b) { return rank(a.id) < rank(b.id); });
    for (size_t k = 0; k < slots.size(); k++)
        data.paramLanes[slots[k]] = std::move(mine[k]);
    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [&](const RowRef& r) {
                return r.kind == RowKind::Param &&
                       std::find(shown.begin(), shown.end(), r.id) != shown.end(); }),
        data.rowOrder.end());
}

void ObservableSong::showParamRows(int instrumentId, int atIndex)
{
    if (instrumentId == 0) return;
    if (atIndex < 0 || atIndex > (int)data.rowOrder.size()) atIndex = (int)data.rowOrder.size();
    for (const auto& l : data.paramLanes) {
        if (l.instrumentId != instrumentId) continue;
        const bool present = std::any_of(data.rowOrder.begin(), data.rowOrder.end(),
            [&l](const RowRef& r) { return r.kind == RowKind::Param && r.id == l.id; });
        if (present) continue;
        data.rowOrder.insert(data.rowOrder.begin() + atIndex++, RowRef{RowKind::Param, l.id});
    }
}

void ObservableSong::removeLane(int trackId, int laneId)
{
    for (auto& t : data.tracks) {
        if (t.id != trackId) continue;
        // Stacked tracks always need at least one lane to show a row for pattern instances
        if (t.stackedLanes && (int)t.lanes.size() <= 1) return;

        int patId = -1;
        for (const auto& l : t.lanes)
            if (l.id == laneId) { patId = l.patternId; break; }

        t.lanes.erase(
            std::remove_if(t.lanes.begin(), t.lanes.end(),
                [laneId](const Lane& l) { return l.id == laneId; }),
            t.lanes.end());
        data.rowOrder.erase(
            std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
                [laneId](const RowRef& r) { return r.kind == RowKind::Lane && r.id == laneId; }),
            data.rowOrder.end());

        if (patId > 0 && !patternStillReferenced(patId))
            data.patterns.erase(
                std::remove_if(data.patterns.begin(), data.patterns.end(),
                    [patId](const Pattern& p) { return p.id == patId; }),
                data.patterns.end());

        if (t.lanes.empty())
            t.stackedLanes = false;

        if (data.selectedLaneId == laneId) {
            if (!t.lanes.empty()) {
                data.selectedLaneId = t.lanes[0].id;
                for (int i = 0; i < (int)data.tracks.size(); i++)
                    if (data.tracks[i].id == trackId) { data.selectedTrackIndex = i; break; }
            } else {
                data.selectedLaneId = -1;
            }
        }
        rebuildInstrumentHeaders();
        reconcileLoopLanes();
        notify();
        return;
    }
}

void ObservableSong::removeTrack(int trackId)
{
    std::set<int> laneIds;
    int instrumentId = 0;
    for (const auto& t : data.tracks)
        if (t.id == trackId) {
            instrumentId = t.instrumentId;
            for (const auto& l : t.lanes) laneIds.insert(l.id);
        }
    removeParamLanesForInstrument(instrumentId);

    data.tracks.erase(
        std::remove_if(data.tracks.begin(), data.tracks.end(),
            [trackId](const Track& t) { return t.id == trackId; }),
        data.tracks.end());
    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [&laneIds, trackId](const RowRef& r) {
                return (r.kind == RowKind::Lane   && laneIds.count(r.id)) ||
                       (r.kind == RowKind::Header && r.id == trackId);
            }),
        data.rowOrder.end());
    if (laneIds.count(data.selectedLaneId)) {
        int idx = data.selectedTrackIndex;
        idx = std::clamp(idx, 0, std::max(0, (int)data.tracks.size() - 1));
        data.selectedTrackIndex = idx;
        if (idx < (int)data.tracks.size() && !data.tracks[idx].lanes.empty())
            data.selectedLaneId = data.tracks[idx].lanes[0].id;
        else
            data.selectedLaneId = -1;
    }
    reconcileLoopOrder();
    notify();
}

int ObservableSong::nextTrackNumberForType(PatternType type) const
{
    int count = 0;
    for (const auto& t : data.tracks) {
        if (t.lanes.empty()) continue;
        for (const auto& p : data.patterns) {
            if (p.id == t.lanes[0].patternId && p.type == type) { ++count; break; }
        }
    }
    return count + 1;
}

void ObservableSong::removeTrackAndPattern(int trackId)
{
    auto it = std::find_if(data.tracks.begin(), data.tracks.end(),
        [trackId](const Track& t) { return t.id == trackId; });
    if (it == data.tracks.end()) return;

    std::set<int> laneIds;
    for (const auto& l : it->lanes) laneIds.insert(l.id);
    int patId = it->lanes.empty() ? 0 : it->lanes[0].patternId;
    removeParamLanesForInstrument(it->instrumentId);
    data.tracks.erase(it);
    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [&laneIds, trackId](const RowRef& r) {
                return (r.kind == RowKind::Lane   && laneIds.count(r.id)) ||
                       (r.kind == RowKind::Header && r.id == trackId);
            }),
        data.rowOrder.end());

    if (patId > 0 && !patternStillReferenced(patId))
        data.patterns.erase(std::remove_if(data.patterns.begin(), data.patterns.end(),
            [patId](const Pattern& p) { return p.id == patId; }), data.patterns.end());

    if (data.selectedTrackIndex >= (int)data.tracks.size())
        data.selectedTrackIndex = std::max(0, (int)data.tracks.size() - 1);
    {
        int idx = data.selectedTrackIndex;
        if (idx >= 0 && idx < (int)data.tracks.size() && !data.tracks[idx].lanes.empty())
            data.selectedLaneId = data.tracks[idx].lanes[0].id;
        else
            data.selectedLaneId = -1;
    }
    reconcileLoopOrder();
    notify();
}

const PatternInstance* ObservableSong::instanceById(int instanceId) const
{
    for (const auto& track : data.tracks)
        for (const auto& lane : track.lanes)
            for (const auto& inst : lane.patterns)
                if (inst.id == instanceId)
                    return &inst;
    return nullptr;
}

int ObservableSong::laneIdForInstance(int instanceId) const
{
    for (const auto& track : data.tracks)
        for (const auto& lane : track.lanes)
            for (const auto& inst : lane.patterns)
                if (inst.id == instanceId)
                    return lane.id;
    return -1;
}

// A Pattern is reachable two independent ways: a Lane.patternId (the pattern
// open in the editor / named in the song-editor left column) and each placed
// PatternInstance.patternId. Pattern GC MUST check both — dropping a pattern
// that a lane still points at orphans the lane (blank name, can't add notes).
// Route every "is this pattern still used?" check through here so neither kind
// is forgotten.
bool ObservableSong::patternStillReferenced(int patId) const
{
    for (const auto& t : data.tracks)
        for (const auto& l : t.lanes) {
            if (l.patternId == patId) return true;          // lane's editor pattern
            for (const auto& p : l.patterns)
                if (p.patternId == patId) return true;      // placed instance
        }
    return false;
}

const Pattern* ObservableSong::patternForInstance(int instanceId) const
{
    for (const auto& track : data.tracks)
        for (const auto& lane : track.lanes)
            for (const auto& inst : lane.patterns)
                if (inst.id == instanceId) {
                    for (const auto& pat : data.patterns)
                        if (pat.id == inst.patternId)
                            return &pat;
                    return nullptr;
                }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Pattern instance management

void ObservableSong::addPattern(int trackIndex, float startBar, float length, float patternBeats)
{
    if (trackIndex < 0 || trackIndex >= (int)data.tracks.size()) return;
    if (data.tracks[trackIndex].lanes.empty()) return;
    int patId = 0;
    if (patternBeats > 0.0f) {
        patId = nextId++;
        Pattern newPat;
        newPat.id           = patId;
        newPat.lengthBeats  = patternBeats;
        newPat.instrumentId = data.tracks[trackIndex].instrumentId;  // route to the track's instrument
        data.patterns.push_back(std::move(newPat));
    }
    data.tracks[trackIndex].lanes[0].patterns.push_back({nextId++, patId, startBar, length});
    notify();
}

void ObservableSong::removePattern(int instanceId)
{
    for (auto& track : data.tracks) {
        for (auto& lane : track.lanes) {
            auto it = std::find_if(lane.patterns.begin(), lane.patterns.end(),
                [instanceId](const PatternInstance& p) { return p.id == instanceId; });
            if (it != lane.patterns.end()) {
                int patId = it->patternId;
                lane.patterns.erase(it);
                if (patId > 0 && !patternStillReferenced(patId))
                    data.patterns.erase(std::remove_if(data.patterns.begin(), data.patterns.end(),
                        [patId](const Pattern& p) { return p.id == patId; }), data.patterns.end());
                notify();
                return;
            }
        }
    }
}

void ObservableSong::movePattern(int instanceId, int newLaneId, float newStartBar)
{
    Lane* dest = nullptr;
    for (auto& t : data.tracks)
        for (auto& l : t.lanes)
            if (l.id == newLaneId) { dest = &l; break; }
    if (!dest) return;
    for (auto& track : data.tracks) {
        for (auto& lane : track.lanes) {
            auto it = std::find_if(lane.patterns.begin(), lane.patterns.end(),
                [instanceId](const PatternInstance& p) { return p.id == instanceId; });
            if (it != lane.patterns.end()) {
                PatternInstance inst = *it;
                lane.patterns.erase(it);
                inst.startBar = newStartBar;
                // A block plays the pattern of the lane it sits in, so adopt the
                // destination lane's pattern rather than carrying over the one it
                // was created with.
                inst.patternId = dest->patternId;
                dest->patterns.push_back(std::move(inst));
                notify();
                return;
            }
        }
    }
}

void ObservableSong::resizePattern(int patternId, float newLength)
{
    for (auto& track : data.tracks) {
        for (auto& lane : track.lanes) {
            for (auto& p : lane.patterns) {
                if (p.id == patternId) {
                    p.length = newLength;
                    notify();
                    return;
                }
            }
        }
    }
}

void ObservableSong::resizePatternLeft(int patternId, float newStartBar, float newLength, float newStartOffset)
{
    for (auto& track : data.tracks)
        for (auto& lane : track.lanes)
            for (auto& p : lane.patterns)
                if (p.id == patternId) {
                    p.startBar    = newStartBar;
                    p.length      = newLength;
                    p.startOffset = newStartOffset;
                    notify();
                    return;
                }
}

void ObservableSong::setPatternStartOffset(int patternId, float startOffset)
{
    for (auto& track : data.tracks)
        for (auto& lane : track.lanes)
            for (auto& p : lane.patterns)
                if (p.id == patternId) { p.startOffset = startOffset; notify(); return; }
}

int ObservableSong::placePattern(int laneId, int patternId, float startBar, float length,
                                 float startOffset)
{
    for (auto& t : data.tracks)
        for (auto& l : t.lanes)
            if (l.id == laneId) {
                int id = nextId++;
                l.patterns.push_back({id, patternId, startBar, length, startOffset});
                notify();
                return id;
            }
    return 0;
}

std::vector<Note> ObservableSong::buildNotes() const
{
    std::vector<Note> notes;
    for (int row = 0; row < (int)data.rowOrder.size(); row++) {
        const auto& ref = data.rowOrder[row];
        if (ref.kind != RowKind::Lane) continue;
        for (const auto& t : data.tracks) {
            for (const auto& lane : t.lanes) {
                if (lane.id != ref.id) continue;
                bool isFirstLane = (!t.lanes.empty() && t.lanes[0].id == ref.id);
                if (t.stackedLanes && isFirstLane) {
                    // Stacked: all lanes' instances at this row
                    for (const auto& l : t.lanes)
                        for (const auto& p : l.patterns)
                            notes.push_back({p.id, row, p.startBar, p.length});
                } else {
                    for (const auto& p : lane.patterns)
                        notes.push_back({p.id, row, p.startBar, p.length});
                }
                goto nextRow;
            }
        }
        nextRow:;
    }
    return notes;
}

bool ObservableSong::hasParamLane(const std::string& type, int instrumentId) const
{
    for (const auto& lane : data.paramLanes)
        if (lane.type == type && lane.instrumentId == instrumentId) return true;
    return false;
}

int ObservableSong::addParamLane(const std::string& type, int instrumentId, int atIndex)
{
    int laneId = nextId++;
    ParamLane lane;
    lane.id           = laneId;
    lane.type         = type;
    lane.instrumentId = instrumentId;
    lane.points.push_back({nextId++, 0.0f, data.paramDefault(instrumentId, type), true});
    data.paramLanes.push_back(std::move(lane));
    RowRef ref{RowKind::Param, laneId};
    if (atIndex >= 0 && atIndex <= (int)data.rowOrder.size())
        data.rowOrder.insert(data.rowOrder.begin() + atIndex, ref);
    else
        data.rowOrder.push_back(ref);
    notify();
    return laneId;
}

int ObservableSong::instrumentIdForParamLane(int laneId) const
{
    for (const auto& lane : data.paramLanes)
        if (lane.id == laneId) return lane.instrumentId;
    return 0;
}

// Drop every param lane owned by an instrument (and its rowOrder rows). Does not
// notify — call from a method that already notifies. instrumentId 0 is a no-op.
void ObservableSong::removeParamLanesForInstrument(int instrumentId)
{
    if (instrumentId == 0) return;
    std::set<int> laneIds;
    for (const auto& lane : data.paramLanes)
        if (lane.instrumentId == instrumentId) laneIds.insert(lane.id);
    if (laneIds.empty()) return;
    data.paramLanes.erase(
        std::remove_if(data.paramLanes.begin(), data.paramLanes.end(),
            [instrumentId](const ParamLane& l) { return l.instrumentId == instrumentId; }),
        data.paramLanes.end());
    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [&laneIds](const RowRef& r) {
                return r.kind == RowKind::Param && laneIds.count(r.id); }),
        data.rowOrder.end());
}

void ObservableSong::removeParamLane(int laneId)
{
    data.paramLanes.erase(
        std::remove_if(data.paramLanes.begin(), data.paramLanes.end(),
            [laneId](const ParamLane& l) { return l.id == laneId; }),
        data.paramLanes.end());
    data.rowOrder.erase(
        std::remove_if(data.rowOrder.begin(), data.rowOrder.end(),
            [laneId](const RowRef& r) { return r.kind == RowKind::Param && r.id == laneId; }),
        data.rowOrder.end());
    notify();
}

int ObservableSong::addParamPoint(int laneId, float beat, int value)
{
    for (auto& lane : data.paramLanes) {
        if (lane.id != laneId) continue;
        int ptId = nextId++;
        auto it = std::lower_bound(lane.points.begin(), lane.points.end(),
            beat, [](const ParamPoint& p, float b) { return p.beat < b; });
        lane.points.insert(it, {ptId, beat, std::clamp(value, 0, data.paramMax(lane.instrumentId, lane.type)), false});
        notify();
        return ptId;
    }
    return -1;
}

void ObservableSong::removeParamPoint(int pointId)
{
    for (auto& lane : data.paramLanes) {
        auto it = std::find_if(lane.points.begin(), lane.points.end(),
            [pointId](const ParamPoint& p) { return p.id == pointId; });
        if (it != lane.points.end() && !it->anchor) {
            lane.points.erase(it);
            notify();
            return;
        }
    }
}

void ObservableSong::moveParamPoint(int pointId, float beat, int value)
{
    for (auto& lane : data.paramLanes) {
        for (auto& pt : lane.points) {
            if (pt.id != pointId) continue;
            if (!pt.anchor)
                pt.beat  = std::max(0.0f, beat);
            pt.value = std::clamp(value, 0, data.paramMax(lane.instrumentId, lane.type));
            std::stable_sort(lane.points.begin(), lane.points.end(),
                [](const ParamPoint& a, const ParamPoint& b) { return a.beat < b.beat; });
            notify();
            return;
        }
    }
}

namespace {

// Whether the instrument has a lane named `name`, in the Song Editor or in one of
// its patterns.
bool instrumentHasLaneNamed(const Timeline& tl, int instrumentId, const std::string& name)
{
    for (const auto& l : tl.paramLanes)
        if (l.instrumentId == instrumentId && l.type == name) return true;
    for (const auto& p : tl.patterns) {
        if (p.instrumentId != instrumentId) continue;
        for (const auto& l : p.paramLanes)
            if (l.type == name) return true;
    }
    return false;
}

} // namespace

std::string ObservableSong::paramForOutput(int instrumentId, ParamOutKind kind, int cc)
{
    const ParamDef want{{}, kind, cc, ParamRest::Min};
    const Instrument* in = data.instrument(instrumentId);
    const StandardParam* std_ = standardParamFor(kind, cc);
    if (!in) return std_ ? std_->name : std::string{};

    for (const auto& d : in->paramDefs)
        if (d.sameOutput(want)) return d.name;
    ParamDef resolved;
    if (std_ && data.paramDef(instrumentId, std_->name, resolved) && resolved.sameOutput(want))
        return std_->name;

    // A new parameter, under a name nothing on the instrument answers to yet.
    auto taken = [&](const std::string& n) {
        ParamDef d;
        return data.paramDef(instrumentId, n, d) || instrumentHasLaneNamed(data, instrumentId, n);
    };
    std::string name = defaultParamName(kind, cc);
    if (taken(name)) name = describeParamOutput(kind, cc);
    for (int n = 2; taken(name); n++)
        name = describeParamOutput(kind, cc) + " " + std::to_string(n);

    ParamDef def = want;
    def.name = name;
    def.rest = kind == ParamOutKind::PitchBend ? ParamRest::Centre : ParamRest::Min;
    for (auto& i : data.instruments)
        if (i.id == instrumentId) i.paramDefs.push_back(def);
    notify();
    return name;
}

bool ObservableSong::setParamDef(int instrumentId, const std::string& oldName, const ParamDef& def)
{
    Instrument* in = nullptr;
    for (auto& i : data.instruments)
        if (i.id == instrumentId) in = &i;
    if (!in || def.name.empty()) return false;

    const bool renamed = def.name != oldName;
    if (renamed) {
        // A standard name the instrument has not used yet is free to take over.
        for (const auto& d : in->paramDefs)
            if (d.name == def.name) return false;
        if (instrumentHasLaneNamed(data, instrumentId, def.name)) return false;
    }

    const int oldMax = data.paramMax(instrumentId, oldName);

    // Kept where it was in the instrument's list, or added at the end. A standard
    // parameter set back exactly as standard needs no entry at all.
    const StandardParam* s = standardParam(def.name);
    const bool asStandard  = s && toParamDef(*s) == def;
    auto it = std::find_if(in->paramDefs.begin(), in->paramDefs.end(),
                           [&](const ParamDef& d) { return d.name == oldName; });
    if (it != in->paramDefs.end()) {
        if (asStandard) in->paramDefs.erase(it);
        else            *it = def;
    } else if (!asStandard) {
        in->paramDefs.push_back(def);
    }

    if (renamed) {
        for (auto& l : data.paramLanes)
            if (l.instrumentId == instrumentId && l.type == oldName) l.type = def.name;
        for (auto& p : data.patterns) {
            if (p.instrumentId != instrumentId) continue;
            for (auto& l : p.paramLanes)
                if (l.type == oldName) l.type = def.name;
        }
    }

    // A lane moving between 7-bit and 14-bit keeps its shape: its values are
    // rescaled to the new range.
    const int newMax = paramMaxValue(def);
    auto rescaleLane = [oldMax, newMax](ParamLane& l) {
        if (oldMax == newMax) return;
        for (auto& pt : l.points)
            pt.value = std::clamp((int)std::lround(pt.value * (double)newMax / oldMax), 0, newMax);
    };
    for (auto& l : data.paramLanes)
        if (l.instrumentId == instrumentId && l.type == def.name) rescaleLane(l);
    for (auto& p : data.patterns) {
        if (p.instrumentId != instrumentId) continue;
        for (auto& l : p.paramLanes)
            if (l.type == def.name) rescaleLane(l);
    }
    notify();
    return true;
}

void ObservableSong::pruneUnusedParamDefs()
{
    for (auto& in : data.instruments)
        in.paramDefs.erase(
            std::remove_if(in.paramDefs.begin(), in.paramDefs.end(), [&](const ParamDef& d) {
                return !instrumentHasLaneNamed(data, in.id, d.name);
            }),
            in.paramDefs.end());
}

std::set<std::string> ObservableSong::paramLaneNames() const
{
    return laneNamesOf(data);
}

