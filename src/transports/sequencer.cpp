// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "sequencer.hpp"
#include "chords.hpp"
#include "loopFiring.hpp"
#include "paramLaneTypes.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <thread>

// Largest clock move on the cycle playback stops that is still read as the stop
// itself rather than a seek (see renderCycle). Well above any host period.
static constexpr double kStopSlipSecs = 0.5;

// ── Construction / destruction ────────────────────────────────────────────────

Sequencer::Sequencer()
{
    // Pre-reserve every RT-thread scratch buffer so renderCycle() never allocates,
    // not even on its first call. The bounds match the worst dense window a JACK
    // cycle (up to ~90 ms at 4096 frames @ 44.1 kHz) can produce; param-ramp
    // densification is capped per segment. Exceeding a bound would reallocate (an
    // RT-safety violation) but would not crash.
    activeNotes.reserve(2048);
    paramScratch.reserve(4096);
    resetScratch.reserve(64);
}

Sequencer::~Sequencer()
{
    if (loopMgr)      loopMgr->removeObserver(this);
    if (timeline) { timeline->removeObserver(this); timeline->removeTempoObserver(this); }
    // Every backend stops its RT thread before this runs, so both queues are ours.
    Command c;
    while (commands.pop(c)) freeCommand(c);
    collectRetired();
}

// ── Owner -> RT commands ──────────────────────────────────────────────────────

void Sequencer::attachRt(bool on)
{
    if (on == rtAttached.load()) return;
    rtAttached.store(on);
    if (!on) {
        // The RT thread has stopped: whatever it had not got to is ours to apply.
        Command c;
        while (commands.pop(c)) { applyCommand(c); consumed.fetch_add(1); }
        collectRetired();
    }
}

void Sequencer::post(const Command& c)
{
    if (!rtAttached.load() || std::this_thread::get_id() == rtThread.load()) {
        // Nothing is rendering (or this is the RT thread, between cycles), so the
        // RT state may be touched here.
        applyCommand(c);
        collectRetired();
        return;
    }
    for (;;) {
        collectRetired();
        if (posted - consumed.load(std::memory_order_acquire) < kMaxInFlight
            && commands.push(c))
            break;
        // The RT thread is behind; it applies everything queued at the top of its
        // next cycle, so this waits a cycle at most — unless it is gone for good.
        if (!rtAlive()) {
            attachRt(false);
            applyCommand(c);
            collectRetired();
            return;
        }
        wakeRt();
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    posted++;
    wakeRt();
}

void Sequencer::postCustom(void* payload, void (*apply)(Sequencer&, void*),
                           void (*del)(void*))
{
    Command c;
    c.type    = Command::Type::Custom;
    c.payload = payload;
    c.apply   = apply;
    c.del     = del;
    post(c);
}

void Sequencer::collectRetired()
{
    Retired r;
    while (retired.pop(r)) if (r.p && r.del) r.del(r.p);
}

void Sequencer::freeCommand(const Command& c)
{
    delete c.snapPtr;
    delete c.segsA;
    delete c.segsB;
    if (c.payload && c.del) c.del(c.payload);
}

void Sequencer::drainCommands()
{
    rtThread.store(std::this_thread::get_id(), std::memory_order_relaxed);
    Command c;
    while (commands.pop(c)) {
        applyCommand(c);
        consumed.fetch_add(1, std::memory_order_release);
    }
}

void Sequencer::applyCommand(const Command& c)
{
    // Whether the command was posted for the switch that is still armed. If the RT
    // thread has landed (or dropped) it since, content meant for the parked snapshot
    // belongs to the live one — it is what is playing now.
    const bool forArmed = pendingKind != Pending::None && c.seq != 0 && c.seq == rtArmSeq;
    switch (c.type) {
    case Command::Type::Content:
        swapContent(forArmed ? pendingSnap : snap, *c.snapPtr);
        retire(c.snapPtr);
        break;
    case Command::Type::Retempo:
        if (forArmed && (pendingKind == Pending::ToSong || pendingKind == Pending::ToLoop)) {
            // A mode hand-off: the parked snapshot is what the switch will land on and
            // carries a *different* map from the live one, so only it takes the new
            // segments. The clock offset is the seam's to compute, against that very
            // map, so it is not touched here.
            pendingSnap.segs.swap(*c.segsA);
        } else {
            // A scene change runs on the same map either side, so the parked snapshot
            // takes the new segments too (its own copy) — and unlike a hand-off its
            // seam recomputes no offset, so the offset is stored here as usual.
            if (forArmed && pendingKind == Pending::Scene && c.segsB)
                pendingSnap.segs.swap(*c.segsB);
            snap.segs.swap(*c.segsA);
            secsOffset.store(c.offset, std::memory_order_relaxed);
            // musicalPos is deliberately left alone: it is a bar number, and a tempo
            // change alters how fast bars pass, not which bar you are in.
        }
        retire(c.segsA);
        retire(c.segsB);
        break;
    case Command::Type::Arm:
        swapContent(pendingSnap, *c.snapPtr);
        retire(c.snapPtr);
        pendingKind      = c.kind;
        pendingAtPhase   = c.phase;
        pendingResumeBar = c.resumeBar;
        rtArmSeq         = c.seq;
        break;
    case Command::Type::Cancel:
        pendingKind = Pending::None;
        landedSeq.store(rtArmSeq, std::memory_order_release);
        break;
    case Command::Type::Skip: {
        SkipNote* slot = nullptr;
        for (auto& e : skipNotes)
            if (!e.live) { slot = &e; break; }
        if (!slot) {
            slot = &skipNotes[0];
            for (auto& e : skipNotes)
                if (e.bar < slot->bar) slot = &e;
        }
        *slot = c.skip;
        break;
    }
    case Command::Type::Custom:
        if (c.apply) c.apply(*this, c.payload);
        if (c.payload && c.del) retired.push({c.payload, c.del});
        break;
    }
}

void Sequencer::syncOwnerView()
{
    if (ownerPendingKind == Pending::None) return;
    if (landedSeq.load(std::memory_order_acquire) != ownerArmSeq) return;
    // Landed or cancelled. A landed hand-off made the parked map the live one; a
    // cancelled one left the live map alone, and the scene case carries the same map
    // either side — so only a landed hand-off moves it, and a cancel has already put
    // ownerPendingKind back to None before we got here.
    if (ownerPendingKind == Pending::ToSong || ownerPendingKind == Pending::ToLoop)
        ownerLiveSegs = ownerParkedSegs;
    ownerPendingKind = Pending::None;
}

// ── Owner-thread setters ──────────────────────────────────────────────────────

void Sequencer::setTimeline(ObservableSong* tl)
{
    if (timeline) { timeline->removeObserver(this); timeline->removeTempoObserver(this); }
    timeline = tl;
    if (timeline) { timeline->addObserver(this); timeline->addTempoObserver(this); }
    rebuildSnapshot();
}

void Sequencer::setLoopManager(LoopManager* a)
{
    if (loopMgr) loopMgr->removeObserver(this);
    loopMgr = a;
    if (loopMgr) loopMgr->addObserver(this);
    rebuildSnapshot();
}

void Sequencer::setInstruments(const std::vector<InstrumentRouting>& routings)
{
    instrumentMap_.clear();
    for (const auto& r : routings)
        instrumentMap_[r.instrumentId] = r;
    rebuildSnapshot();
}

void Sequencer::setLoopMode(bool mode)
{
    // Already in it: nothing to switch, and nothing to cancel — a hand-off armed for
    // this mode is still wanted. The guard earns its keep in plugin mode, where the
    // whole loop-state message is re-sent for changes that have nothing to do with the
    // mode (a tempo edit, the song-loop region); without it each of those would cancel
    // a pending hand-off and republish the snapshot under playback.
    if (mode == loopMode) return;
    // Entering a mode supersedes a hand-off out of one that has not landed yet — the
    // user clicked back into Loop Mode mid-transition.
    cancelPending();
    loopMode = mode;
    rebuildSnapshot();
}

double Sequencer::barAtSeconds(double secs)
{
    syncOwnerView();
    return timeSettings::mapSecondsToBar(ownerLiveSegs, secs - secsOffsetSecs());
}

const std::vector<timeSettings::TempoSegment>& Sequencer::activeTempoMap() const
{
    return loopMode ? timeline->tempoMap() : timeline->songTempoMap();
}

void Sequencer::retempoSnapshot(std::vector<timeSettings::TempoSegment> segs,
                                double newSecsOffset)
{
    Command c;
    c.type   = Command::Type::Retempo;
    c.offset = newSecsOffset;
    if (ownerPending()) {
        c.seq = ownerArmSeq;
        ownerParkedSegs = segs;
        if (ownerPendingKind == Pending::Scene) {
            ownerLiveSegs = segs;
            c.segsB = new std::vector<timeSettings::TempoSegment>(segs);
        }
    } else {
        ownerLiveSegs = segs;
    }
    c.segsA = new std::vector<timeSettings::TempoSegment>(std::move(segs));
    post(c);
}

void Sequencer::skipNoteOnce(int instrumentId, int midiPitch, double bar, double tolBars)
{
    // Resolved here, off the RT thread, to the same port/channel the snapshot's
    // instances carry. Unresolved leaves both as wildcards: matching the pitch and
    // the bar alone is still specific enough.
    Command c;
    c.type = Command::Type::Skip;
    SkipNote& sn = c.skip;
    sn.live      = true;
    sn.midiPitch = midiPitch;
    sn.bar       = bar;
    sn.tol       = tolBars;
    if (instrumentId != 0) {
        auto it = instrumentMap_.find(instrumentId);
        if (it != instrumentMap_.end()) {
            std::strncpy(sn.portName, it->second.portName.c_str(), sizeof(sn.portName) - 1);
            sn.channel = it->second.midiChannel - 1;
        }
    }
    post(c);
}

bool Sequencer::consumeSkip(const std::string& port, int channel, int midiPitch, double onBar)
{
    for (auto& e : skipNotes) {
        if (!e.live || e.midiPitch != midiPitch) continue;
        if (e.channel >= 0 && e.channel != channel) continue;
        if (e.portName[0] && std::strcmp(e.portName, port.c_str()) != 0) continue;
        if (std::fabs(onBar - e.bar) > e.tol) continue;
        e.live = false;
        return true;
    }
    return false;
}

void Sequencer::onGlobalTempoChanged()
{
    if (!timeline || rebuildsSuspended) return;
    // The clock offset is not ours to compute here: the standalone backends re-anchor
    // through ITransport::reanchor (ObservableSong::reanchoringTempo calls it straight
    // after this), and the plugin's DSP does it from the host frame in applyLoopState.
    // Carry the current one through so this publication changes only the map.
    retempoSnapshot(activeTempoMap(), secsOffsetSecs());
}

void Sequencer::endLoopMode(float resumeBar)
{
    loopMode = false;
    auto* newSnap = new Snapshot;
    if (!buildSnapshot(*newSnap)) { delete newSnap; return; }

    // Park the song content next to the live one and arm the switch. `snap` is left
    // alone: the loops must keep playing until the RT thread reaches the seam, and it
    // is the one that decides where that is (see the header). Both halves travel in
    // one command, so no cycle can see one without the other.
    Command c;
    c.type      = Command::Type::Arm;
    c.kind      = Pending::ToSong;
    c.seq       = ++ownerArmSeq;
    c.resumeBar = resumeBar;
    // An integer resume bar puts the landing on a bar line, which is what
    // beginTransition() picks; a fractional one lands on the matching phase.
    c.phase     = resumeBar - std::floor(resumeBar);
    c.snapPtr   = newSnap;
    ownerPendingKind = Pending::ToSong;
    ownerParkedSegs  = newSnap->segs;
    post(c);
}

void Sequencer::beginLoopMode(float atBar)
{
    if (loopMode) return;
    cancelPending();
    // The order here is load-bearing. The caller has already pinned the tempo map
    // (ObservableSong::holdTempo), and loopMode has to flip *before* the build so
    // activeTempoMap() hands back that held map rather than the song's — the parked
    // snapshot must carry the map the loops will run on, exactly as endLoopMode()'s
    // carries the song's.
    loopMode = true;
    auto* newSnap = new Snapshot;
    if (!buildSnapshot(*newSnap)) { delete newSnap; return; }

    Command c;
    c.type      = Command::Type::Arm;
    c.kind      = Pending::ToLoop;
    c.seq       = ++ownerArmSeq;
    c.resumeBar = atBar;
    c.phase     = atBar - std::floor(atBar);
    c.snapPtr   = newSnap;
    ownerPendingKind = Pending::ToLoop;
    ownerParkedSegs  = newSnap->segs;
    post(c);
}

void Sequencer::cancelPending()
{
    ownerPendingKind = Pending::None;
    Command c;
    c.type = Command::Type::Cancel;
    post(c);
}

void Sequencer::armScene(float atBar)
{
    if (!loopMode || !loopMgr) return;
    // Build the scene being switched to, not the one still sounding. Off the RT
    // thread, as every build is: the RT side then only swaps it in.
    buildingPendingScene = true;
    auto* newSnap = new Snapshot;
    const bool ok = buildSnapshot(*newSnap);
    buildingPendingScene = false;
    if (!ok) { delete newSnap; return; }

    Command c;
    c.type    = Command::Type::Arm;
    c.kind    = Pending::Scene;
    c.seq     = ++ownerArmSeq;
    c.phase   = 0.0f;   // a scene change always lands on a bar line
    // Deliberately no resume bar: a scene change does not reposition anything.
    // See the Pending enum — the clock runs straight through it.
    c.snapPtr = newSnap;
    ownerPendingKind = Pending::Scene;
    ownerParkedSegs  = newSnap->segs;
    post(c);
}

void Sequencer::swapContent(Snapshot& a, Snapshot& b)
{
    a.segs.swap      (b.segs);
    a.tracks.swap    (b.tracks);
    a.paramInsts.swap(b.paramInsts);
    std::swap(a.loopMode, b.loopMode);
}

void Sequencer::setSongLoop(bool enabled, float startBar, float endBar)
{
    // Store the region before flipping the flag on so the RT thread never sees a
    // stale region with a fresh "enabled". A rare one-cycle mismatch the other way
    // (region updated while enabled stays true) is self-correcting.
    songLoopStart.store(startBar, std::memory_order_relaxed);
    songLoopEnd.store(endBar,     std::memory_order_relaxed);
    songLoopOn.store(enabled,     std::memory_order_relaxed);
}

// ── Snapshot building (owner thread) ──────────────────────────────────────────

void Sequencer::rebuildSnapshot()
{
    if (rebuildsSuspended) return;

    // An edit arriving while a scene is armed belongs to the scene being switched to,
    // so it has to be built from that one rather than the one still sounding. The
    // LoopManager's own pending flag is the authority: once it has committed, the
    // incoming scene *is* patterns() and its pending map has been emptied — building
    // from that map then would park an empty snapshot.
    const bool pending = ownerPending();
    buildingPendingScene = pending && ownerPendingKind == Pending::Scene
                        && loopMgr && loopMgr->scenePending();

    auto* newSnap = new Snapshot;
    const bool ok = buildSnapshot(*newSnap);
    buildingPendingScene = false;
    if (!ok) { delete newSnap; return; }

    // While a switch is armed the old content is still the thing playing, so an edit
    // arriving in the meantime belongs to the snapshot the switch will land on. If the
    // RT thread lands it before this arrives, the command goes to `snap` instead —
    // which is what it should be by then (see applyCommand).
    Command c;
    c.type    = Command::Type::Content;
    c.seq     = pending ? ownerArmSeq : 0;
    c.snapPtr = newSnap;
    if (pending) ownerParkedSegs = newSnap->segs;
    else         ownerLiveSegs   = newSnap->segs;
    post(c);
}

// Returns false if there is nothing to publish, in which case the caller must leave
// the live snapshot alone rather than commit an empty one.
bool Sequencer::buildSnapshot(Snapshot& newSnap)
{
    if (!timeline) return false;

    const Timeline& tl = timeline->get();
    newSnap.loopMode = loopMode;

    // The tempo table is built by the data model, so the RT thread and the UI
    // cannot disagree about where a bar falls in time. Loop Mode takes the held map
    // — the global tempo pinned at the bar the song playhead stopped on, so a jam
    // cannot drift into markers further down the song. Song content always takes the
    // marker-bounded map, including the snapshot endLoopMode() parks while the clock
    // is still held: those markers are exactly what playback is about to need again.
    newSnap.segs = activeTempoMap();

    // Build per-track note data.
    auto buildNotes = [&](InstanceSnap& is, const Pattern* pat, int trackIdx, int trackInstrument) {
        is.portName    = "";
        is.midiChannel = trackIdx % 16;
        // A pattern's own instrument is authoritative; fall back to the track's
        // instrument when unset (0) so patterns placed on a track still route.
        int instrId = pat->instrumentId != 0 ? pat->instrumentId : trackInstrument;
        if (instrId != 0) {
            auto it = instrumentMap_.find(instrId);
            if (it != instrumentMap_.end()) {
                is.portName    = it->second.portName;
                is.midiChannel = it->second.midiChannel - 1;
                is.midi2       = it->second.midi2;
            }
        }
        if (pat->type == PatternType::DRUM) {
            bool anySolo = !pat->drumSolo.empty();
            for (const DrumNote& dn : pat->drumNotes) {
                bool isSolo = pat->drumSolo.count(dn.note) > 0;
                bool isMute = pat->drumMute.count(dn.note) > 0;
                if (isMute || (anySolo && !isSolo)) continue;
                int midi = std::clamp(dn.note, 0, 127);
                is.notes.push_back({midi, dn.beat, drumNoteLen, dn.velocity});
            }
        } else {
            int chordIndex = chordIndexForHash(pat->chordHash);
            // Off the 12-TET keys, by its own tuning or the song's concert pitch.
            const double shift = concertShift(tl, instrId);
            const bool   tuned = patternIsTuned(*pat) || shift != 0.0;
            for (const Note& note : pat->notes) {
                int32_t pitch79 = -1;
                int     midi    = 0;
                if (tuned) {
                    const double pitch = patternNotePitch(*pat, note, chordIndex, shift);
                    if (pitch < 0.0) continue;   // a pianoroll key with no note on it
                    pitch79 = static_cast<int32_t>(
                        std::clamp(std::lround(pitch * 512.0), 0L, 65535L));
                    midi = static_cast<int>(std::lround(pitch));
                } else {
                    midi = patternNoteMidi(*pat, note, chordIndex);
                }
                is.notes.push_back({midi, note.beat, note.length, note.velocity, pitch79});
            }
        }
    };

    // Pre-compute all firing events (point values + half-integer crossings) for a lane,
    // in the parameter's output range.
    auto buildParamEvents = [](const ParamLane& lane, const ParamDef& def)
                                -> std::vector<ParamEventSnap> {
        std::vector<ParamEventSnap> evts;
        auto sink = [&](float beat, int value) { evts.push_back({beat, paramOutValue(def, value)}); };
        for (int i = 0; i < (int)lane.points.size(); i++) {
            sink(lane.points[i].beat, lane.points[i].value);
            if (i + 1 < (int)lane.points.size())
                densifyParamRamp(lane.points[i].beat,  lane.points[i+1].beat,
                                 lane.points[i].value, lane.points[i+1].value, sink);
        }
        std::sort(evts.begin(), evts.end(),
                  [](const ParamEventSnap& a, const ParamEventSnap& b) { return a.beat < b.beat; });
        return evts;
    };

    const bool anySolo = tl.anyLaneSolo();

    auto findPattern = [&](int patId) -> const Pattern* {
        for (const auto& p : tl.patterns)
            if (p.id == patId) return &p;
        return nullptr;
    };

    // Build a forever-looping instance (+ its param lanes) for an active pattern
    // and append it to `ts`. Shared by loop mode and by manual Loop-Editor
    // switches layered over song mode, so both funnel through LoopManager.
    auto emitLoopInstance = [&](TrackSnap& ts, const Pattern* pat, float anchorBar,
                                int trackIdx, int trackInstrument) {
        if (!pat || pat->lengthBeats <= 0.0f) return;
        InstanceSnap is;
        is.startBar     = anchorBar;
        is.length       = 1.0e9f;
        is.startOffset  = 0.0f;
        is.patternBeats = pat->lengthBeats;
        is.loop         = true;
        float beatsPerBar = timeline->patternBeatsPerBar((int)std::max(0.0f, anchorBar), *pat);
        is.beatsPerBar    = beatsPerBar;
        buildNotes(is, pat, trackIdx, trackInstrument);

        // Param lanes. Build BEFORE moving `is` below — moving leaves portName empty.
        const int instrId = pat->instrumentId != 0 ? pat->instrumentId : trackInstrument;
        for (const auto& lane : pat->paramLanes) {
            ParamDef def;
            if (!tl.paramDef(instrId, lane.type, def)) continue;
            auto evts = buildParamEvents(lane, def);
            if (evts.empty()) continue;
            ParamInstSnap pis;
            pis.startBar     = anchorBar;
            pis.length       = 1.0e9f;
            pis.startOffset  = 0.0f;
            pis.beatsPerBar  = beatsPerBar;
            pis.patternBeats = pat->lengthBeats;
            pis.loop         = true;
            pis.portName     = is.portName;
            pis.midiChannel  = is.midiChannel;
            pis.priority     = trackIdx + 1;
            pis.ccNumber     = paramOutCode(def);
            pis.events       = std::move(evts);
            newSnap.paramInsts.push_back(std::move(pis));
        }

        if (!is.notes.empty())
            ts.instances.push_back(std::move(is));
    };

    if (loopMode) {
        if (!loopMgr) return false;
        // While a scene is armed this builds the snapshot the switch will land on, so
        // it reads the scene being switched to rather than the one still sounding.
        const auto& actives = buildingPendingScene ? loopMgr->pendingPatterns()
                                                   : loopMgr->patterns();
        int trackIdx = 0;
        for (const Track& track : tl.tracks) {
            TrackSnap ts;
            // Each stacked lane loops its own displayed pattern independently when
            // that pattern is active; layer them all on the track's instrument.
            for (const Lane& laneRef : track.lanes) {
                if (!Timeline::laneAudible(laneRef, anySolo)) continue;
                auto it = actives.find(laneRef.patternId);
                if (it == actives.end()) continue;
                emitLoopInstance(ts, findPattern(laneRef.patternId), it->second,
                                 trackIdx, track.instrumentId);
            }
            newSnap.tracks.push_back(std::move(ts));
            ++trackIdx;
        }
    } else {
        int trackIdx = 0;
        for (const Track& track : tl.tracks) {
            TrackSnap ts;
            if (track.lanes.empty()) { newSnap.tracks.push_back(std::move(ts)); ++trackIdx; continue; }
            // Iterate every lane: a track can have stacked lanes that layer
            // independent patterns on the same instrument simultaneously.
            for (const Lane& lane : track.lanes)
            for (const PatternInstance& inst : lane.patterns) {
                if (!Timeline::laneAudible(lane, anySolo)) continue;
                const Pattern* pat = timeline->patternForInstance(inst.id);
                if (!pat || pat->lengthBeats <= 0.0f) continue;

                // Defer to the LoopManager (LoopManager): a manual disable
                // silences this pattern's song instances for the current placement,
                // and a manual loop of the same pattern takes over entirely, so the
                // two never double-trigger. Timeline placement still drives timing.
                if (loopMgr && (loopMgr->isManuallyDisabled(inst.patternId) ||
                            loopMgr->isManual(inst.patternId)))
                    continue;

                InstanceSnap is;
                is.startBar     = inst.startBar;
                is.length       = inst.length;
                is.startOffset  = inst.startOffset;
                is.patternBeats = pat->lengthBeats;
                float beatsPerBar = timeline->patternBeatsPerBar((int)inst.startBar, *pat);
                is.beatsPerBar    = beatsPerBar;
                buildNotes(is, pat, trackIdx, track.instrumentId);

                // Param lanes for this pattern instance. Build BEFORE moving `is`
                // into ts.instances below — moving leaves is.portName empty.
                if (!is.portName.empty()) {
                    const int instrId = pat->instrumentId != 0 ? pat->instrumentId
                                                               : track.instrumentId;
                    for (const auto& lane : pat->paramLanes) {
                        ParamDef def;
                        if (!tl.paramDef(instrId, lane.type, def)) continue;
                        auto evts = buildParamEvents(lane, def);
                        if (evts.empty()) continue;
                        ParamInstSnap pis;
                        pis.startBar     = inst.startBar;
                        pis.length       = inst.length;
                        pis.startOffset  = inst.startOffset;
                        pis.beatsPerBar  = beatsPerBar;
                        pis.patternBeats = pat->lengthBeats;
                        pis.portName     = is.portName;
                        pis.midiChannel  = is.midiChannel;
                        pis.priority     = trackIdx + 1;
                        pis.ccNumber     = paramOutCode(def);
                        pis.events       = std::move(evts);
                        newSnap.paramInsts.push_back(std::move(pis));
                    }
                }
                ts.instances.push_back(std::move(is));
            }

            // Manual Loop-Editor switches layer forever-looping patterns on top of
            // song playback, funnelled through the same LoopManager the soft
            // playhead reads. Song-originated actives are already covered by the
            // timeline instances above, so only manual ones are added here.
            if (loopMgr)
                for (const Lane& lane : track.lanes) {
                    if (!Timeline::laneAudible(lane, anySolo)) continue;
                    if (!loopMgr->isManual(lane.patternId)) continue;
                    auto it = loopMgr->patterns().find(lane.patternId);
                    if (it == loopMgr->patterns().end()) continue;
                    emitLoopInstance(ts, findPattern(lane.patternId), it->second,
                                     trackIdx, track.instrumentId);
                }

            newSnap.tracks.push_back(std::move(ts));
            ++trackIdx;
        }

        // Song-level param lanes: each routes only to its owning instrument's port,
        // priority 0 (lowest). Beat field stores bar position (1 unit = 1 bar).
        for (const auto& lane : tl.paramLanes) {
            if (lane.instrumentId == 0) continue;
            auto rit = instrumentMap_.find(lane.instrumentId);
            if (rit == instrumentMap_.end() || rit->second.portName.empty()) continue;
            ParamDef def;
            if (!tl.paramDef(lane.instrumentId, lane.type, def)) continue;
            auto evts = buildParamEvents(lane, def);
            if (evts.empty()) continue;
            ParamInstSnap pis;
            pis.startBar     = 0.0f;
            pis.length       = 1.0e9f;
            pis.startOffset  = 0.0f;
            pis.beatsPerBar  = 1.0f;  // 1 beat = 1 bar at song level
            pis.patternBeats = 0.0f;  // sentinel: song-level, no loop
            pis.portName     = rit->second.portName;
            pis.midiChannel  = rit->second.midiChannel - 1;  // store 0-based
            pis.priority     = 0;
            pis.ccNumber     = paramOutCode(def);
            pis.events       = std::move(evts);
            newSnap.paramInsts.push_back(std::move(pis));
        }
    }

    return true;
}

// ── RT-safe bar/seconds conversion ────────────────────────────────────────────

double Sequencer::snapBarToSeconds(double bar) const
{
    return timeSettings::mapBarToSeconds(snap.segs, bar);
}

double Sequencer::snapSecondsToBar(double secs) const
{
    return timeSettings::mapSecondsToBar(snap.segs, secs);
}

// ── Cycle rendering (RT thread) ───────────────────────────────────────────────

// Seconds from the current cycle's first frame to musical position `bar`, in the
// active sub-segment's time base. A plain snapBarToSeconds(bar) - cycleStart would
// be wrong for a segment rendered after a loop wrap (its bars map to an *earlier*
// wall-clock than the cycle start); segCycleStartSecs / segMusicalStart carry the
// per-segment offset so the arithmetic stays correct across the seam. The clock's
// seconds offset needs no mention here: this is a difference of two map lookups, and
// a shift of the whole timeline cancels out of it.
long Sequencer::segFrameOffset(double bar) const
{
    double secs = segCycleStartSecs
                + snapBarToSeconds(bar)
                - snapBarToSeconds(segMusicalStart);
    return (long)std::llround(secs * sampleRateHz);
}

bool Sequencer::handoffPoint(double prevBars, double curBars, double& at) const
{
    // Bars are a uniform domain (1.0 == one bar whatever the time signature), so the
    // crossing is just the next position with the resume bar's fractional part.
    const double ph   = (double)pendingAtPhase;
    double       cand = std::floor(prevBars) + ph;
    if (cand < prevBars) cand += 1.0;
    if (cand >= curBars) return false;
    at = cand;
    return true;
}

void Sequencer::renderCycle(bool nowPlaying, bool jumped,
                            double cycleStartSecs, double cycleEndSecs)
{
    // A clock jump — our own seek, or a relocate that came from outside — puts the
    // playhead at an absolute point on the clock, which re-establishes the identity
    // frame<->bar mapping: whatever offset a Loop -> Song hand-off or a tempo
    // re-anchor left behind goes with it. The standalone backend also clears it in
    // seek(), where the seek is ours to intercept; in plugin mode it is the host's
    // to make and reaches the DSP only as a new frame, while the UI converted the
    // clicked bar to that frame through the plain tempo map. Left in place, the
    // offset would land the playhead short by however long the last Loop-mode
    // stretch ran — pinned at bar 0 whenever that exceeds the target, which reads
    // as the ruler having stopped seeking.
    if (jumped) secsOffset.store(0.0, std::memory_order_relaxed);

    // Whatever the owner changed since the last cycle — new content, a tempo map, an
    // armed or cancelled switch — lands here, in the order it was made, before any
    // of it is read. This cycle then owns the snapshot outright.
    drainCommands();

    const double dtSecs = cycleEndSecs - cycleStartSecs;

    // How far this cycle's clock landed from where the previous one ended. Only
    // meaningful when the previous cycle rolled (a stopped one parks the clock).
    const double clockSlipSecs = cycleStartSecs - prevCycleEndSecs;
    prevCycleEndSecs = cycleEndSecs;

    // The clock read against the song's own timeline. Everything below works in that
    // musical domain, so the offset appears here and in nothing but the reverse
    // conversions back to wall-clock seconds.
    double curSecsOffset = secsOffset.load(std::memory_order_relaxed);

    double linPrev = snapSecondsToBar(cycleStartSecs - curSecsOffset);
    double linCur  = snapSecondsToBar(cycleEndSecs   - curSecsOffset);

    // A transport break resets controllers; a purely musical one (the hand-off below,
    // and the loop seam) only releases what is still held.
    Reset cycleReset = (jumped || (!nowPlaying && wasPlaying)) ? Reset::Hard
                                                              : Reset::None;

    // Seconds from this cycle's first frame to where the window rendered below starts.
    // Non-zero only when a hand-off has already consumed the head of the cycle.
    double baseSegOff = 0.0;

    // ── Mode hand-off, either direction ───────────────────────────────────────
    // Armed by endLoopMode() (Loop -> Song) or beginLoopMode() (Song -> Loop); this is
    // where it lands. Waiting for the matching bar phase here rather than applying it
    // on arrival is what keeps the switch on the beat however long the message took to
    // reach us.
    //
    // One branch serves both directions because everything that differs between them
    // travels *in the parked snapshot* — its content and its tempo map — so the seam
    // arithmetic below is the same either way: play the outgoing content out to the
    // seam, release what it still holds, adopt the incoming snapshot, and slide the
    // incoming timeline so the resume bar falls exactly on the seam frame.
    if (pendingKind == Pending::ToSong || pendingKind == Pending::ToLoop) {
        double at = 0.0;
        // Stopped or already jumping: there is no phase to align to, so take it now.
        const bool immediate = !nowPlaying || jumped;
        if (immediate) at = linPrev;

        if (immediate || handoffPoint(linPrev, linCur, at)) {
            if (!immediate) {
                // Play the outgoing content out to the seam, from the live snapshot.
                segCycleStartSecs = 0.0;
                segMusicalStart   = linPrev;
                renderWindow(true, cycleReset, linPrev, at);
                cycleReset = Reset::None;          // consumed by the pre-seam window
                baseSegOff = snapBarToSeconds(at) - snapBarToSeconds(linPrev);
                if (baseSegOff < 0.0) baseSegOff = 0.0;
            }

            // Release what the outgoing content still holds, exactly at the seam. A
            // musical break, so notes off and nothing else — unless the transport
            // broke too.
            const Reset seamReset = cycleReset == Reset::Hard ? Reset::Hard : Reset::Soft;
            segCycleStartSecs = baseSegOff;
            segMusicalStart   = at;
            renderWindow(nowPlaying, seamReset, at, at);
            cycleReset = Reset::None;

            // Adopt the song content and the re-anchored mapping together. The new
            // snapshot brings the song's own tempo map with it — Loop Mode ran on a
            // frozen one — so the offset is recomputed against that map rather than
            // nudged: slide the song timeline until the resume bar falls on the seam
            // frame. handoffPoint() put the seam a whole number of bars from the
            // resume bar, so the beat lands exactly where the loops left it.
            const double seamSecs = cycleStartSecs + baseSegOff;
            swapSnapshots();
            pendingKind     = Pending::None;
            landedSeq.store(rtArmSeq, std::memory_order_release);
            curSecsOffset   = seamSecs - snapBarToSeconds((double)pendingResumeBar);
            secsOffset.store(curSecsOffset, std::memory_order_relaxed);
            loopCursorValid = false;

            linPrev = pendingResumeBar;
            linCur  = snapSecondsToBar(cycleEndSecs - curSecsOffset);
        }
    }

    // ── Loop-mode scene change ────────────────────────────────────────────────
    // Armed by armScene(); this is where it lands. Much cheaper than the hand-off
    // above: the mode, the tempo map and the clock are all unchanged, so the only
    // thing that happens at the seam is that a different set of patterns starts
    // firing. In particular the clock offset is NOT recomputed — the loops run
    // straight through a scene change, and sliding the timeline under them would
    // jump the very phase the swap exists to preserve.
    //
    // No reset either. activeNotes is RT-thread state and survives swapSnapshots(),
    // and each entry carries its own off bar, channel and port name — so a pattern in
    // both scenes keeps sustaining across the seam untouched, and one that is leaving
    // rings out to its already-scheduled note-off instead of being cut. A blanket
    // Reset::Soft here would clip the kept patterns too, which is exactly what
    // keeping their phase is meant to avoid.
    if (pendingKind == Pending::Scene) {
        double at = 0.0;
        const bool immediate = !nowPlaying || jumped;
        if (immediate) at = linPrev;

        if (immediate || handoffPoint(linPrev, linCur, at)) {
            if (!immediate) {
                // Play the outgoing scene out to the seam, from the live snapshot.
                segCycleStartSecs = 0.0;
                segMusicalStart   = linPrev;
                renderWindow(true, cycleReset, linPrev, at);
                cycleReset = Reset::None;
                baseSegOff = snapBarToSeconds(at) - snapBarToSeconds(linPrev);
                if (baseSegOff < 0.0) baseSegOff = 0.0;
            }
            // Both snapshots carry the same tempo map here, so baseSegOff — measured
            // on the outgoing one above — stays valid across the swap.
            swapSnapshots();
            pendingKind = Pending::None;
            landedSeq.store(rtArmSeq, std::memory_order_release);
            linPrev     = at;
        }
    }

    const float ls         = songLoopStart.load(std::memory_order_relaxed);
    const float le         = songLoopEnd.load(std::memory_order_relaxed);
    // The region belongs to the song timeline: in Loop mode the patterns free-run
    // against a linear clock, so wrapping there would restart their phase. snap
    // carries the mode so the gate flips in step with the content.
    const bool  haveRegion = songLoopOn.load(std::memory_order_relaxed)
                             && !snap.loopMode
                             && (le - ls) > 1.0e-4f;

    if (!haveRegion || !nowPlaying) {
        if (haveRegion) {
            // Stopped with the region armed. The position is the wrapped cursor, not
            // the clock: the clock ran past the seam any number of times, and it
            // crosses whatever tempo and time-signature markers lie beyond the region
            // while the cursor never leaves it, so the two do not even advance at the
            // same rate. Settle it once per clock move — the cycle playback stopped
            // on, or a seek made while stopped — and leave it alone after that,
            // collapsing the wrap into the clock offset so the frame the transport is
            // parked at reads as exactly that bar. Re-deriving it every cycle instead
            // would step the playhead off the bar the loops left it on the moment they
            // stopped, and would walk it around the ruler while the Start/End markers
            // are dragged — the position is settled, the region is not. Nothing is
            // folded here either: a stopped playhead belongs where playback left it or
            // where the user seeked, even when that is outside the region. Folding is
            // playback's, and happens below when the transport rolls again.
            // A host may also nudge the frame on the very cycle it stops (seen as
            // a "relocate" of a cycle or so), which would otherwise throw the
            // wrapped cursor away for the raw clock bar — somewhere past the End
            // marker once the loop has wrapped. A small slip on the stop cycle is
            // the stop itself, not a seek; keep the cursor and re-anchor to the
            // parked frame below. A seek once stopped still lands as normal.
            const bool stopSlip = jumped && wasPlaying && loopCursorValid
                                  && std::fabs(clockSlipSecs) < kStopSlipSecs;
            if ((jumped && !stopSlip) || !loopCursorValid) {
                musicalPos      = linPrev;
                loopCursorValid = true;
            }
            if (jumped || wasPlaying) {
                curSecsOffset = cycleStartSecs - snapBarToSeconds(musicalPos);
                secsOffset.store(curSecsOffset, std::memory_order_relaxed);
            }
            linPrev = musicalPos;
            linCur  = snapSecondsToBar(cycleEndSecs - curSecsOffset);
        } else {
            loopCursorValid = false;
        }
        segCycleStartSecs = baseSegOff;
        segMusicalStart   = linPrev;
        renderWindow(nowPlaying, cycleReset, linPrev, linCur);
        loopedBar.store((float)(nowPlaying ? linCur : linPrev), std::memory_order_relaxed);
        return;
    }

    // Sync the musical cursor to the linear clock on the first looped cycle and
    // after any jump (seek / host relocate).
    if (!loopCursorValid || jumped) {
        musicalPos      = linPrev;
        loopCursorValid = true;
    }

    // Fold a cursor sitting past the loop end back into the region. That covers the
    // position playback starts from (it may be anywhere the user seeked or dragged
    // the End marker below, both allowed while stopped) as well as one the toggle was
    // switched on behind. Rendering a window from beyond the end would run it
    // backwards; folding it here means every window below starts inside the region.
    if (musicalPos >= le)
        musicalPos = ls + std::fmod(musicalPos - ls, (double)le - ls);

    // Musical bars to advance this cycle, evaluated at the *musical* position so a
    // tempo change inside the loop region is honoured (rather than reusing the
    // linear delta, which is sampled at a different point on the tempo map).
    const double remainSecs = dtSecs - baseSegOff;
    const double s0         = snapBarToSeconds(musicalPos);
    double remaining        = snapSecondsToBar(s0 + remainSecs) - snapSecondsToBar(s0);
    if (remaining < 0.0) remaining = 0.0;

    double segOff   = baseSegOff;   // seconds from the cycle's first frame to segStart
    double segStart = musicalPos;
    Reset  segReset = cycleReset;

    for (int guard = 0; guard < 128 && remaining > 1.0e-9; ++guard) {
        const double barsToEnd = (double)le - segStart;
        const double take      = barsToEnd < remaining ? barsToEnd : remaining;
        const double segEnd    = segStart + take;

        segCycleStartSecs = segOff;
        segMusicalStart   = segStart;
        renderWindow(true, segReset, segStart, segEnd);

        remaining -= take;
        segOff += snapBarToSeconds(segEnd) - snapBarToSeconds(segStart);

        if ((double)le - segEnd <= 1.0e-4) {
            // Reached the loop end: wrap. The next renderWindow() gets a soft
            // reset, which releases any note still held across the seam (a note-off
            // one frame before the seam) before the post-seam window's note-ons. The
            // seam is a musical move, not a transport one, so controller state — CC
            // automation, pitch bend — carries across it untouched.
            segStart = ls;
            segReset = Reset::Soft;
            if (remaining <= 1.0e-9) {
                // Cycle ends exactly on the seam: still flush held notes now with a
                // zero-width window, so nothing rings into the next cycle.
                segCycleStartSecs = segOff;
                segMusicalStart   = ls;
                renderWindow(true, Reset::Soft, ls, ls);
            }
        } else {
            segStart = segEnd;
            segReset = Reset::None;
        }
    }

    musicalPos = segStart;
    loopedBar.store((float)musicalPos, std::memory_order_relaxed);
}

void Sequencer::renderWindow(bool nowPlaying, Reset reset,
                             double prevBars, double curBars)
{
    // Release notes still sounding, at the window start (prevBars -> frame 0). A hard
    // reset additionally resets controllers on every instrument channel; a soft one
    // must not, since the transport itself has not moved.
    if (reset != Reset::None) {
        for (auto& an : activeNotes) {
            uint8_t msg[3] = {
                static_cast<uint8_t>(0x80 | (an.channel & 0x0F)),
                static_cast<uint8_t>(an.midiPitch), 0
            };
            emit(an.portName, prevBars, msg, 3);
        }
        activeNotes.clear();
        // The position moved, so a pending skip's bar no longer says which firing
        // it meant. Losing one only lets that note be heard again.
        for (auto& e : skipNotes) e.live = false;
    }

    if (reset == Reset::Hard) {
        // Dedup (port, channel) without a std::set: instance counts are tiny, so a
        // linear scan over the reused resetScratch vector allocates nothing.
        resetScratch.clear();
        for (const auto& track : snap.tracks)
            for (const auto& inst : track.instances) {
                if (inst.portName.empty()) continue;
                bool dup = false;
                for (const auto& [p, c] : resetScratch)
                    if (*p == inst.portName && c == inst.midiChannel) { dup = true; break; }
                if (!dup) resetScratch.push_back({&inst.portName, inst.midiChannel});
            }
        for (const auto& [port, ch] : resetScratch) {
            uint8_t base = static_cast<uint8_t>(0xB0 | (ch & 0x0F));
            uint8_t resetMsg[3]  = { base, 121, 0 };  // Reset All Controllers
            uint8_t allOffMsg[3] = { base, 123, 0 };  // All Notes Off
            emit(*port, prevBars, resetMsg,  3);
            emit(*port, prevBars, allOffMsg, 3);
        }
    }

    if (nowPlaying) {
        // Fire note-offs for notes ending in this window.
        for (auto it = activeNotes.begin(); it != activeNotes.end(); ) {
            if (it->offBar <= curBars) {
                uint8_t msg[3] = {
                    static_cast<uint8_t>(0x80 | (it->channel & 0x0F)),
                    static_cast<uint8_t>(it->midiPitch), 0
                };
                emit(it->portName, it->offBar, msg, 3);
                it = activeNotes.erase(it);
            } else {
                ++it;
            }
        }

        fireNoteEvents (prevBars, curBars);
        fireParamEvents(prevBars, curBars);
    }
}

// ── Note event generation (RT thread) ─────────────────────────

void Sequencer::fireNoteEvents(double prevBars, double curBars)
{
    // A skip the window has already gone past was never matched (the note was
    // removed, or went somewhere else); left live it could catch a later pass.
    for (auto& e : skipNotes)
        if (e.live && e.bar + e.tol < prevBars) e.live = false;

    for (const TrackSnap& track : snap.tracks) {
        for (const InstanceSnap& inst : track.instances) {
            if (inst.patternBeats <= 0.0f) continue;
            if (inst.notes.empty())        continue;
            // Loop instances play forever; the anchor bar is only a phase reference.
            // Finite (song) instances are clamped to their placement.
            if (!inst.loop) {
                if (inst.startBar + inst.length <= prevBars) continue;
                if (inst.startBar >= curBars)                continue;
            }

            double windowStart = inst.loop ? prevBars : std::max(prevBars, (double)inst.startBar);
            double windowEnd   = inst.loop ? curBars  : std::min(curBars,  (double)inst.startBar + inst.length);
            if (windowEnd <= windowStart) continue;
            double beatStart   = inst.startOffset + (windowStart - inst.startBar) * inst.beatsPerBar;
            double beatEnd     = inst.startOffset + (windowEnd   - inst.startBar) * inst.beatsPerBar;

            for (const NoteSnap& note : inst.notes) {
                forEachFiring(note.beat, inst.patternBeats, beatStart, beatEnd,
                              [&](double firstFire) {
                    double onBar = inst.startBar
                                 + (firstFire - inst.startOffset) / inst.beatsPerBar;
                    // Already heard: the recorder played it live (skipNoteOnce).
                    if (consumeSkip(inst.portName, inst.midiChannel, note.midiPitch, onBar))
                        return;
                    // The same pitch still sounding on this port and channel ends here.
                    // Left alone, its note-off would land after this note-on and cut
                    // it dead. Float beats make that routine rather than rare: a
                    // triplet at 1/3 ends a hair after the next one at 2/3 starts, and
                    // when a buffer boundary falls between the two, the note-off can
                    // no longer be pulled back the one frame that orders them.
                    //
                    // On a MIDI 2.0 port the key only names the note; its pitch rides
                    // along. Two different microtonal pitches can round to one key, and
                    // there the second takes the nearest free key instead, so both sound.
                    auto findActive = [&](int key) {
                        for (auto it = activeNotes.begin(); it != activeNotes.end(); ++it)
                            if (it->midiPitch == key && it->channel == inst.midiChannel &&
                                std::strcmp(it->portName, inst.portName.c_str()) == 0)
                                return it;
                        return activeNotes.end();
                    };
                    int key = note.midiPitch;
                    auto same = findActive(key);
                    if (same != activeNotes.end() && inst.midi2 && note.pitch79 >= 0 &&
                        same->pitch79 != note.pitch79) {
                        for (int d = 1; d < 128; ++d) {
                            if (key + d <= 127 && findActive(key + d) == activeNotes.end()) {
                                key += d; break;
                            }
                            if (key - d >= 0 && findActive(key - d) == activeNotes.end()) {
                                key -= d; break;
                            }
                        }
                        same = findActive(key);
                    }
                    if (same != activeNotes.end()) {
                        uint8_t offMsg[3] = {
                            static_cast<uint8_t>(0x80 | (same->channel & 0x0F)),
                            static_cast<uint8_t>(same->midiPitch), 0
                        };
                        emit(inst.portName, onBar, offMsg, 3);
                        activeNotes.erase(same);
                    }
                    uint8_t vel = static_cast<uint8_t>(
                        std::clamp(static_cast<int>(note.velocity * 127), 1, 127));
                    uint8_t onMsg[3] = {
                        static_cast<uint8_t>(0x90 | (inst.midiChannel & 0x0F)),
                        static_cast<uint8_t>(key), vel
                    };
                    emit(inst.portName, onBar, onMsg, 3, inst.midi2 ? note.pitch79 : -1);

                    double offBar = inst.startBar
                                  + (firstFire + note.length - inst.startOffset) / inst.beatsPerBar;
                    ActiveNote an{key, inst.midiChannel, offBar, {}, note.pitch79};
                    std::strncpy(an.portName, inst.portName.c_str(), sizeof(an.portName) - 1);
                    activeNotes.push_back(an);
                });
            }
        }
    }
}

// ── Param event generation (RT thread) ────────────────────────

void Sequencer::fireParamEvents(double prevBars, double curBars)
{
    paramScratch.clear();

    for (const ParamInstSnap& inst : snap.paramInsts) {
        if (inst.events.empty()) continue;

        if (inst.patternBeats == 0.0f) {
            // Song-level: event.beat is a bar position; no looping.
            for (const ParamEventSnap& evt : inst.events) {
                if (evt.beat < prevBars || evt.beat >= curBars) continue;
                paramScratch.push_back({evt.beat, &inst.portName, inst.midiChannel,
                                        inst.ccNumber, evt.value, inst.priority});
            }
        } else {
            // Pattern-level: event.beat is a within-pattern beat; wraps with patternBeats.
            if (!inst.loop) {
                if (inst.startBar + inst.length <= prevBars) continue;
                if (inst.startBar >= curBars)                continue;
            }

            double windowStart = inst.loop ? prevBars : std::max(prevBars, (double)inst.startBar);
            double windowEnd   = inst.loop ? curBars  : std::min(curBars,  (double)inst.startBar + inst.length);
            if (windowEnd <= windowStart) continue;
            double beatStart   = inst.startOffset + (windowStart - inst.startBar) * inst.beatsPerBar;
            double beatEnd     = inst.startOffset + (windowEnd   - inst.startBar) * inst.beatsPerBar;

            for (const ParamEventSnap& evt : inst.events) {
                forEachFiring(evt.beat, inst.patternBeats, beatStart, beatEnd,
                              [&](double firstFire) {
                    double onBar = inst.startBar + (firstFire - inst.startOffset) / inst.beatsPerBar;
                    paramScratch.push_back({onBar, &inst.portName, inst.midiChannel,
                                            inst.ccNumber, evt.value, inst.priority});
                });
            }
        }
    }

    if (paramScratch.empty()) return;

    // Sort by (portName, channel, cc, bar) then priority descending so the
    // highest-priority entry for each combination comes first.
    std::sort(paramScratch.begin(), paramScratch.end(), [](const PendingParam& a, const PendingParam& b) {
        if (a.portName    != b.portName)    return *a.portName    < *b.portName;
        if (a.midiChannel != b.midiChannel) return a.midiChannel  < b.midiChannel;
        if (a.ccNumber    != b.ccNumber)    return a.ccNumber      < b.ccNumber;
        if (a.bar         != b.bar)         return a.bar           < b.bar;
        return a.priority > b.priority;   // higher priority first within same slot
    });

    for (int i = 0; i < (int)paramScratch.size(); ) {
        const PendingParam& p = paramScratch[i];
        // Advance past lower-priority duplicates for the same (port,ch,cc,bar).
        int j = i + 1;
        while (j < (int)paramScratch.size()              &&
               *paramScratch[j].portName == *p.portName  &&
               paramScratch[j].midiChannel == p.midiChannel &&
               paramScratch[j].ccNumber    == p.ccNumber    &&
               paramScratch[j].bar         == p.bar)
            ++j;

        uint8_t msg[3];
        const int len = encodeParamMessage(p.ccNumber, p.midiChannel, p.value, msg);
        emit(*p.portName, p.bar, msg, len);
        i = j;
    }
}
