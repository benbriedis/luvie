// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "timelineIO.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

using json = nlohmann::json;

// AppState::sceneTriggers: the scenes' own triggers, saved as the "sceneTriggers"
// array, then the navigation ones, saved by name under "sceneNavTriggers" in the
// order SceneTriggerMap keeps them, then the transport's, by name under
// "transportTriggers".
static constexpr int   kSceneTriggerCount     = AppState::kUserScenes + 1;
static const char*     kSceneNavNames[3]      = {"next", "previous", "first"};
static constexpr int   kTransportTriggerFirst = kSceneTriggerCount + 3;
static const char*     kTransportNames[2]     = {"playPause", "rewind"};

// ── Note ─────────────────────────────────────────────────────────────────────

static json noteToJson(const Note& n) {
    return {
        {"id",          n.id},
        {"row",         n.row},
        {"beat",        n.beat},
        {"length",      n.length},
        {"velocity",    n.velocity},
        {"bonus",       n.bonus},
        {"bonusDegree", n.bonusDegree},
    };
}

static Note noteFromJson(const json& j) {
    Note n;
    n.id          = j.at("id");
    n.row         = j.at("row");
    n.beat        = j.at("beat");
    n.length      = j.at("length");
    n.velocity    = j.value("velocity", 0.0f);
    n.bonus       = j.value("bonus", false);
    n.bonusDegree = j.value("bonusDegree", -1);
    return n;
}

// ── DrumNote ─────────────────────────────────────────────────────────────────

static json drumNoteToJson(const DrumNote& d) {
    return {
        {"id",       d.id},
        {"note",     d.note},
        {"beat",     d.beat},
        {"velocity", d.velocity},
    };
}

static DrumNote drumNoteFromJson(const json& j) {
    DrumNote d;
    d.id       = j.at("id");
    d.note     = j.at("note");
    d.beat     = j.at("beat");
    d.velocity = j.value("velocity", 0.8f);
    return d;
}

// ── Pattern ───────────────────────────────────────────────────────────────────

// A tuned pattern writes its tuning in full, not just a hash, so a song plays the
// same after a built-in is renamed or retuned, and an imported .scl travels with
// the song rather than staying behind as a path. 12-TET writes nothing.
static json tuningToJson(const Tuning& t) {
    json j = {
        {"kind",       (int)t.kind},
        {"hash",       t.hash},
        {"name",       t.name},
        {"groupSteps", t.groupSteps},
    };
    if (t.kind == Tuning::Kind::Equal) j["stepCents"] = t.stepCents;
    if (t.kind == Tuning::Kind::Scale) j["cents"]     = t.cents;
    if (tuningBaseOctave(t) != 4)      j["baseOctave"] = tuningBaseOctave(t);
    return j;
}

static Tuning tuningFromJson(const json& j) {
    Tuning t;
    const int kind = j.value("kind", 0);
    if (kind == (int)Tuning::Kind::Equal) {
        t.kind      = Tuning::Kind::Equal;
        t.stepCents = j.value("stepCents", 100.0);
        if (!(t.stepCents > 0.0)) return Tuning{};
    } else if (kind == (int)Tuning::Kind::Scale) {
        t.kind  = Tuning::Kind::Scale;
        t.cents = j.value("cents", std::vector<double>{});
        if (t.cents.empty() || !(t.cents.back() > 0.0)) return Tuning{};
    } else {
        return Tuning{};
    }
    t.hash       = j.value("hash", std::string{});
    t.name       = j.value("name", std::string{});
    t.groupSteps = std::max(1, j.value("groupSteps", 12));
    if (t.kind == Tuning::Kind::Scale) t.groupSteps = (int)t.cents.size();
    t.baseOctave = std::clamp(j.value("baseOctave", 4), kMinBaseOctave, kMaxBaseOctave);
    return t;
}

// Written in full, like a tuning; the default map writes nothing.
static json keyMapToJson(const KeyMap& m) {
    return {
        {"name",         m.name},
        {"firstKey",     m.firstKey},
        {"lastKey",      m.lastKey},
        {"middleKey",    m.middleKey},
        {"refKey",       m.refKey},
        {"refFreq",      m.refFreq},
        {"octaveDegree", m.octaveDegree},
        {"degrees",      m.degrees},
    };
}

static KeyMap keyMapFromJson(const json& j) {
    KeyMap m;
    m.refFreq = j.value("refFreq", 0.0);
    if (!(m.refFreq > 0.0)) return KeyMap{};
    m.name         = j.value("name", std::string{});
    m.firstKey     = std::clamp(j.value("firstKey",    0), 0, 127);
    m.lastKey      = std::clamp(j.value("lastKey",   127), 0, 127);
    m.middleKey    = std::clamp(j.value("middleKey",  60), 0, 127);
    m.refKey       = std::clamp(j.value("refKey",     60), 0, 127);
    m.octaveDegree = std::max(0, j.value("octaveDegree", 0));
    m.degrees      = j.value("degrees", std::vector<int>{});
    for (int& d : m.degrees) d = std::max<int>(KeyMap::kUnmapped, d);
    return m;
}

static json patternToJson(const Pattern& p) {
    json jnotes = json::array();
    for (const auto& n : p.notes)     jnotes.push_back(noteToJson(n));
    json jdrum = json::array();
    for (const auto& d : p.drumNotes) jdrum.push_back(drumNoteToJson(d));
    json jdrumSolo = json::array();
    for (int n : p.drumSolo) jdrumSolo.push_back(n);
    json jdrumMute = json::array();
    for (int n : p.drumMute) jdrumMute.push_back(n);
    json j = {
        {"id",           p.id},
        {"lengthBeats",  p.lengthBeats},
        {"type",         (int)p.type},
        {"notes",        jnotes},
        {"drumNotes",    jdrum},
        {"drumSolo",     jdrumSolo},
        {"drumMute",     jdrumMute},
        {"instrumentId", p.instrumentId},
        {"name",         p.name},
        {"timeSigTop",   p.timeSigTop},
        {"timeSigBottom",p.timeSigBottom},
        {"beat",         (int)p.beat},
        {"rootPitch",    p.rootPitch},
        {"chordHash",    p.chordHash},
        {"useSharp",     p.useSharp},
        {"divisions",    p.divisions},
        {"snapEnabled",  p.snapEnabled},
        {"zoomPct",      p.zoomPct},
        {"rowLabels",    (int)p.rowLabels},
    };
    if (!p.tuning.isTwelveTet()) j["tuning"] = tuningToJson(p.tuning);
    if (!p.keyMap.isDefault())   j["keyMap"] = keyMapToJson(p.keyMap);
    else if (p.keyMap != KeyMap{}) j["tuningRoot"] = p.keyMap.middleKey;
    return j;
}

static Pattern patternFromJson(const json& j) {
    Pattern p;
    p.id           = j.at("id");
    p.lengthBeats  = j.at("lengthBeats");
    p.type         = (PatternType)j.value("type", 0);
    p.instrumentId = j.value("instrumentId", 0);
    p.name         = j.value("name", "");
    p.timeSigTop   = j.value("timeSigTop",    4);
    p.timeSigBottom= j.value("timeSigBottom", 4);
    p.beat         = timeSettings::beatUnitAt(j.value("beat", timeSettings::beatUnitDefaultIndex));
    p.rootPitch    = j.value("rootPitch", 0);
    p.chordHash    = j.value("chordHash", std::string{});
    p.useSharp     = j.value("useSharp",  false);
    p.divisions    = j.value("divisions",   0);
    p.snapEnabled  = j.value("snapEnabled", true);
    p.rowLabels    = (RowLabels)std::clamp(j.value("rowLabels", 0), 0, 3);
    if (j.contains("tuning")) p.tuning = tuningFromJson(j.at("tuning"));
    if (j.contains("keyMap")) p.keyMap = keyMapFromJson(j.at("keyMap"));
    else if (j.contains("tuningRoot")) p.keyMap = standardKeyMap(j.value("tuningRoot", 60));
    // Zoom was once stored as an index into the panel's dropdown, which adding
    // x0.5 and x0.2 reordered. A song saved before that carries "zoom" instead,
    // so map its index back to the percentage it stood for.
    if (j.contains("zoomPct")) {
        p.zoomPct = j.value("zoomPct", 200);
    } else {
        static constexpr int legacyZoomPct[] = { 100, 200, 400 };
        int idx = j.value("zoom", 1);
        p.zoomPct = legacyZoomPct[(idx >= 0 && idx < 3) ? idx : 1];
    }
    for (const auto& jn : j.value("notes",     json::array())) p.notes.push_back(noteFromJson(jn));
    for (const auto& jd : j.value("drumNotes", json::array())) p.drumNotes.push_back(drumNoteFromJson(jd));
    for (int n : j.value("drumSolo", json::array())) p.drumSolo.insert(n);
    for (int n : j.value("drumMute", json::array())) p.drumMute.insert(n);
    return p;
}

// ── PatternInstance ───────────────────────────────────────────────────────────

static json instanceToJson(const PatternInstance& inst) {
    return {
        {"id",          inst.id},
        {"patternId",   inst.patternId},
        {"startBar",    inst.startBar},
        {"length",      inst.length},
        {"startOffset", inst.startOffset},
    };
}

static PatternInstance instanceFromJson(const json& j) {
    PatternInstance inst;
    inst.id          = j.at("id");
    inst.patternId   = j.at("patternId");
    inst.startBar    = j.at("startBar");
    inst.length      = j.at("length");
    inst.startOffset = j.value("startOffset", 0.0f);
    return inst;
}

// ── Track ─────────────────────────────────────────────────────────────────────

static json laneToJson(const Lane& l) {
    json jinsts = json::array();
    for (const auto& inst : l.patterns) jinsts.push_back(instanceToJson(inst));
    return {{"id", l.id}, {"patternId", l.patternId},
            {"solo", l.solo}, {"mute", l.mute}, {"patterns", jinsts}};
}

static json trackToJson(const Track& t) {
    json jlanes = json::array();
    for (const auto& l : t.lanes) jlanes.push_back(laneToJson(l));
    json jinsts = json::array();
    if (!t.lanes.empty())
        for (const auto& inst : t.lanes[0].patterns) jinsts.push_back(instanceToJson(inst));
    json jloopLanes = json::array();
    for (int id : t.loopLanes) jloopLanes.push_back(id);
    return {
        {"id",           t.id},
        {"instrumentId", t.instrumentId},
        {"patternId",    t.lanes.empty() ? 0 : t.lanes[0].patternId},
        {"stackedLanes", t.stackedLanes},
        {"patterns",     jinsts},
        {"lanes",        jlanes},
        {"loopLanes",    jloopLanes},
    };
}

static Track trackFromJson(const json& j) {
    Track t;
    t.id           = j.at("id");
    t.instrumentId = j.value("instrumentId", 0);
    // Older songs kept solo/mute on the track; they now belong to each lane.
    const bool trackSolo = j.value("solo", false);
    const bool trackMute = j.value("mute", false);
    t.stackedLanes = j.value("stackedLanes", false);

    if (j.contains("lanes") && j.at("lanes").is_array() && !j.at("lanes").empty()) {
        for (const auto& jl : j.at("lanes")) {
            Lane lane;
            lane.id        = jl.value("id", 0);
            lane.patternId = jl.value("patternId", 0);
            lane.solo      = jl.value("solo", false) || trackSolo;
            lane.mute      = jl.value("mute", false) || trackMute;
            for (const auto& jinst : jl.value("patterns", json::array()))
                lane.patterns.push_back(instanceFromJson(jinst));
            t.lanes.push_back(std::move(lane));
        }
    } else {
        Lane lane;
        lane.id        = 0;
        lane.patternId = j.value("patternId", 0);
        lane.solo      = trackSolo;
        lane.mute      = trackMute;
        for (const auto& jinst : j.value("patterns", json::array()))
            lane.patterns.push_back(instanceFromJson(jinst));
        t.lanes.push_back(std::move(lane));
    }
    for (const auto& jl : j.value("loopLanes", json::array()))
        t.loopLanes.push_back(jl.get<int>());
    return t;
}

// ── ParamLane ─────────────────────────────────────────────────────────────────

static json paramPointToJson(const ParamPoint& p) {
    return {{"id", p.id}, {"beat", p.beat}, {"value", p.value}, {"anchor", p.anchor}};
}
static ParamPoint paramPointFromJson(const json& j) {
    return {j.at("id"), j.at("beat"), j.value("value", 63), j.value("anchor", false)};
}
// An instrument's parameter: {"name", "out": "cc"|"bend"|"pressure", "num" (CC
// only), "rest": "min"|"centre"|"max", "min"/"max" (the output range, only when
// narrowed)}.
static json paramDefToJson(const ParamDef& d) {
    json j = {{"name", d.name}};
    switch (d.kind) {
        case ParamOutKind::PitchBend: j["out"] = "bend";     break;
        case ParamOutKind::Pressure:  j["out"] = "pressure"; break;
        default:                      j["out"] = "cc"; j["num"] = d.cc; break;
    }
    j["rest"] = d.rest == ParamRest::Centre ? "centre" : d.rest == ParamRest::Max ? "max" : "min";
    if (paramOutMin(d) != 0)                 j["min"] = paramOutMin(d);
    if (paramOutMax(d) != paramMaxValue(d)) j["max"] = paramOutMax(d);
    return j;
}

static ParamDef paramDefFromJson(const json& j) {
    ParamDef d;
    d.name = j.value("name", std::string{});
    const std::string out = j.value("out", std::string{"cc"});
    d.kind = out == "bend" ? ParamOutKind::PitchBend
           : out == "pressure" ? ParamOutKind::Pressure : ParamOutKind::CC;
    d.cc   = std::clamp(j.value("num", 0), 0, 127);
    const std::string rest = j.value("rest", std::string{"min"});
    d.rest = rest == "centre" ? ParamRest::Centre : rest == "max" ? ParamRest::Max : ParamRest::Min;
    d.outMin = std::clamp(j.value("min", 0), 0, paramMaxValue(d));
    if (j.contains("max")) d.outMax = std::clamp(j.value("max", 0), 0, paramMaxValue(d));
    return d;
}

static json paramLaneToJson(const ParamLane& lane) {
    json jpts = json::array();
    for (const auto& p : lane.points) jpts.push_back(paramPointToJson(p));
    return {{"id", lane.id}, {"type", lane.type}, {"points", jpts},
            {"instrumentId", lane.instrumentId}};
}
static ParamLane paramLaneFromJson(const json& j) {
    ParamLane lane;
    lane.id           = j.at("id");
    lane.type         = j.at("type").get<std::string>();
    lane.instrumentId = j.value("instrumentId", 0);
    for (const auto& jp : j.value("points", json::array()))
        lane.points.push_back(paramPointFromJson(jp));
    return lane;
}

// ── Timeline ──────────────────────────────────────────────────────────────────

static json timelineToJson(const Timeline& tl) {
    json jbpms = json::array();
    for (size_t i = 0; i < tl.bpms.size(); i++) {
        const BpmMarker& b = tl.bpms[i];
        // The ramp fields are written only for a ramp, so an ordinary tempo
        // marker keeps the shape it has always had in the file.
        json jb = {{"bar", b.bar}};
        // A ramp's start tempo is derived from the marker before it, so it is
        // redundant here — except on the first marker, which has none.
        if (!b.isRamp() || i == 0) jb["bpm"] = b.bpm;
        if (b.isRamp()) {
            jb["curve"]      = (int)b.curve;
            jb["lengthBars"] = b.lengthBars;
            jb["endBpm"]     = b.endBpm;
        }
        jbpms.push_back(std::move(jb));
    }

    json jsigs = json::array();
    for (const auto& s : tl.timeSigs)
        jsigs.push_back({{"bar", s.bar}, {"top", s.top}, {"bottom", s.bottom}, {"beat", (int)s.beat}});

    json jpats = json::array();
    for (const auto& p : tl.patterns) jpats.push_back(patternToJson(p));

    json jtracks = json::array();
    for (const auto& t : tl.tracks) jtracks.push_back(trackToJson(t));

    json jinstrs = json::array();
    for (const auto& i : tl.instruments) {
        json ji = {{"id", i.id}, {"name", i.name}, {"isDrum", i.isDrum}};
        if (!i.paramDefs.empty()) {
            json jdefs = json::array();
            for (const auto& d : i.paramDefs) jdefs.push_back(paramDefToJson(d));
            ji["params"] = jdefs;
        }
        jinstrs.push_back(ji);
    }

    json jparams = json::array();
    for (const auto& lane : tl.paramLanes) jparams.push_back(paramLaneToJson(lane));

    json jrows = json::array();
    for (const auto& r : tl.rowOrder)
        if (r.kind != RowKind::Header)
            jrows.push_back({{"isTrack", r.kind == RowKind::Lane}, {"id", r.id}});

    json jloop = json::array();
    for (int id : tl.loopOrder) jloop.push_back(id);

    json jscales = json::array();
    for (const auto& t : tl.customScales) jscales.push_back(tuningToJson(t));
    json jmaps = json::array();
    for (const auto& m : tl.customKeyMaps) jmaps.push_back(keyMapToJson(m));

    return {
        {"bpms",               jbpms},
        {"timeSigs",           jsigs},
        {"patterns",           jpats},
        {"tracks",             jtracks},
        {"instruments",        jinstrs},
        {"paramLanes",         jparams},
        {"rowOrder",           jrows},
        {"loopOrder",          jloop},
        {"customScales",       jscales},
        {"customKeyMaps",      jmaps},
        {"concertPitch",       tl.concertPitch},
        {"selectedTrackIndex", tl.selectedTrackIndex},
        {"selectedLaneId",     tl.selectedLaneId},
    };
}

static Timeline timelineFromJson(const json& j) {
    Timeline tl;
    for (const auto& jb : j.value("bpms", json::array())) {
        // A ramp other than the first marker has no "bpm": loadTimeline() derives
        // it from the marker before. Older files that still carry one are simply
        // overwritten there.
        BpmMarker m{jb.at("bar"), jb.value("bpm", (float)timeSettings::bpmDefault)};
        // Absent in files written before tempo ramps existed: an immediate marker.
        if (jb.value("curve", 0) == (int)timeSettings::TempoCurve::Linear) {
            m.curve      = timeSettings::TempoCurve::Linear;
            m.lengthBars = std::max(1, jb.value("lengthBars", 1));
            m.endBpm     = jb.value("endBpm", m.bpm);
        }
        tl.bpms.push_back(m);
    }
    for (const auto& js : j.value("timeSigs", json::array()))
        tl.timeSigs.push_back({js.at("bar"), (int)js.at("top"), (int)js.at("bottom"),
                               timeSettings::beatUnitAt(js.value("beat", timeSettings::beatUnitDefaultIndex))});
    for (const auto& jp : j.value("patterns", json::array()))
        tl.patterns.push_back(patternFromJson(jp));
    for (const auto& jt : j.value("tracks", json::array()))
        tl.tracks.push_back(trackFromJson(jt));
    for (const auto& ji : j.value("instruments", json::array())) {
        Instrument in{ji.at("id"), ji.at("name").get<std::string>(), ji.value("isDrum", false)};
        // Absent in files written before instruments had parameters of their own.
        for (const auto& jd : ji.value("params", json::array()))
            in.paramDefs.push_back(paramDefFromJson(jd));
        tl.instruments.push_back(std::move(in));
    }
    for (const auto& jp : j.value("paramLanes", json::array()))
        tl.paramLanes.push_back(paramLaneFromJson(jp));
    for (const auto& jr : j.value("rowOrder", json::array()))
        tl.rowOrder.push_back({jr.at("isTrack").get<bool>() ? RowKind::Lane : RowKind::Param, jr.at("id").get<int>()});
    for (const auto& jl : j.value("loopOrder", json::array()))
        tl.loopOrder.push_back(jl.get<int>());
    // Absent in files written before scales could be imported into the song.
    for (const auto& js : j.value("customScales", json::array())) {
        Tuning t = tuningFromJson(js);
        if (!t.isTwelveTet()) tl.customScales.push_back(std::move(t));
    }
    for (const auto& jm : j.value("customKeyMaps", json::array())) {
        KeyMap m = keyMapFromJson(jm);
        if (!m.isDefault()) tl.customKeyMaps.push_back(std::move(m));
    }
    tl.concertPitch = std::clamp(j.value("concertPitch", kStandardConcertPitch),
                                 kMinConcertPitch, kMaxConcertPitch);
    tl.selectedTrackIndex = j.value("selectedTrackIndex", -1);
    tl.selectedLaneId     = j.value("selectedLaneId", -1);
    return tl;
}

static const char* keySplitToString(KeySplit s) {
    switch (s) {
        case KeySplit::Upper: return "upper";
        case KeySplit::Lower: return "lower";
        default:              return "none";
    }
}

// Anything unrecognised, including a project saved before splits, is unsplit.
static KeySplit keySplitFromString(const std::string& s) {
    if (s == "upper") return KeySplit::Upper;
    if (s == "lower") return KeySplit::Lower;
    return KeySplit::None;
}

// ── Public API ────────────────────────────────────────────────────────────────

std::string appStateToJsonString(const AppState& state) {
    json jconns = json::array();
    for (const auto& c : state.jackOutputs) {
        json jc = {{"portName", c.portName}, {"backend", backendToString(c.backend)}};
        if (c.midi2) jc["midi2"] = true;
        jconns.push_back(jc);
    }
    json jinstrs = json::array();
    for (const auto& c : state.jackInstruments) {
        json jmap;
        for (const auto& [note, name] : c.drumMap)
            jmap[std::to_string(note)] = name;
        jinstrs.push_back({{"id", c.id}, {"name", c.name}, {"portName", c.portName},
                           {"midiChannel", c.midiChannel}, {"drumMap", jmap},
                           {"isDrum", c.isDrum},
                           {"programNumber", c.programNumber},
                           {"bankMsb", c.bankMsb}, {"bankLsb", c.bankLsb},
                           {"gm1Instrument", c.gm1Instrument},
                           {"inputName", c.inputName}, {"inputChannel", c.inputChannel},
                           {"split", keySplitToString(c.split)}, {"splitNote", c.splitNote},
                           {"passThrough", c.passThrough},
                           {"transposeOctaves", c.transposeOctaves},
                           {"transposeNotes", c.transposeNotes}});
    }
    json jins = json::array();
    for (const auto& in : state.midiInputs)
        jins.push_back({{"name", in.name}, {"backend", backendToString(in.backend)}});
    json jlearn = json::object();
    for (const auto& [type, src] : state.midiLearn) {
        switch (src.kind) {
        case MidiSrcKind::CC:        jlearn[type] = {{"kind", "cc"}, {"num", src.num}}; break;
        case MidiSrcKind::PitchBend: jlearn[type] = {{"kind", "bend"}};                 break;
        case MidiSrcKind::Pressure:  jlearn[type] = {{"kind", "pressure"}};             break;
        case MidiSrcKind::None:      break;
        }
    }
    auto triggerToJson = [](const MidiTrigger& t) -> json {
        const char* kind = nullptr;
        switch (t.kind) {
        case MidiTriggerKind::Note:    kind = "note";    break;
        case MidiTriggerKind::CC:      kind = "cc";      break;
        case MidiTriggerKind::Program: kind = "program"; break;
        case MidiTriggerKind::None:    break;
        }
        if (!kind) return nullptr;
        json jt = {{"kind", kind}, {"num", t.num}, {"channel", t.channel},
                   {"input", t.input}};
        if (t.value >= 0) jt["value"] = t.value;
        return jt;
    };
    // The scenes' own triggers, then the shared navigation ones by name.
    json jtrig = json::array();
    for (int i = 0; i < kSceneTriggerCount; i++)
        jtrig.push_back(triggerToJson(state.sceneTriggers[i]));
    json jnav = json::object();
    for (int i = 0; i < 3; i++)
        if (state.sceneTriggers[kSceneTriggerCount + i].kind != MidiTriggerKind::None)
            jnav[kSceneNavNames[i]] = triggerToJson(state.sceneTriggers[kSceneTriggerCount + i]);
    json jtransport = json::object();
    for (int i = 0; i < 2; i++)
        if (state.sceneTriggers[kTransportTriggerFirst + i].kind != MidiTriggerKind::None)
            jtransport[kTransportNames[i]] = triggerToJson(state.sceneTriggers[kTransportTriggerFirst + i]);
    json jpat = json::array();
    for (const auto& [patId, t] : state.patternTriggers) {
        json jt = triggerToJson(t);
        if (jt.is_null()) continue;
        jt["pattern"] = patId;
        jpat.push_back(jt);
    }
    json j = {
        {"version",         1},
        {"transport",       state.transport},
        {"transportControl", state.transportControl},
        {"oscPort",         state.oscPort},
        {"carlaOscPort",    state.carlaOscPort},
        {"defaultPortBackend", backendToString(state.defaultPortBackend)},
        {"timeline",        timelineToJson(state.timeline)},
        {"jackOutputs",     jconns},
        {"midiInputs",      jins},
        {"midiLearn",       jlearn},
        {"jackInstruments", jinstrs},
        {"loopMode",           state.loopMode},
        {"activeLoopPatterns", state.activeLoopPatterns},
        {"scenes",             state.scenes},
        {"currentScene",       state.currentScene},
        {"sceneTriggers",      jtrig},
        {"sceneNavTriggers",   jnav},
        {"patternTriggers",    jpat},
        {"transportTriggers",  jtransport},
        {"harmonyRootTrigger", state.harmonyRootTrigger},
        {"loopSigTop",         state.loopSigTop},
        {"loopSigBottom",      state.loopSigBottom},
        {"loopSigBeat",        state.loopSigBeat},
        {"songLoopEnabled",    state.songLoopEnabled},
        {"songLoopStartCol",   state.songLoopStartCol},
        {"songLoopEndCol",     state.songLoopEndCol},
    };
    return j.dump(2);
}

bool appStateFromJsonString(const std::string& jsonStr, AppState& state) {
    json j;
    try {
        j = json::parse(jsonStr);
    } catch (...) {
        return false;
    }
    state.transport = j.value("transport", -1);
    state.transportControl = j.value("transportControl", -1);
    state.oscPort          = j.value("oscPort", 3819);
    state.carlaOscPort     = j.value("carlaOscPort", 22752);
    state.defaultPortBackend = backendFromString(j.value("defaultPortBackend", "jack"));
    // Absent in projects saved before loop state was persisted: they load as Song
    // mode with no loops running, which is what those sessions started as anyway.
    state.loopMode = j.value("loopMode", false);
    for (const auto& jp : j.value("activeLoopPatterns", json::array()))
        state.activeLoopPatterns.push_back(jp.get<int>());
    // Absent in projects saved before scenes existed: empty scenes with Scene S
    // shown, which is what the Loop Editor was before it had any.
    state.currentScene = std::clamp(j.value("currentScene", 0), 0, AppState::kUserScenes);
    // Absent in projects saved before scene triggers existed: no scene has one. The
    // navigation triggers came later still, and are absent from those too.
    {
        auto triggerFromJson = [](const json& jt, MidiTrigger& t) {
            if (!jt.is_object()) return;
            const std::string kind = jt.value("kind", "");
            if      (kind == "note")    t.kind = MidiTriggerKind::Note;
            else if (kind == "cc")      t.kind = MidiTriggerKind::CC;
            else if (kind == "program") t.kind = MidiTriggerKind::Program;
            else return;
            t.num     = std::clamp(jt.value("num", 0), 0, 127);
            t.channel = std::clamp(jt.value("channel", 0), 0, 15);
            t.input   = jt.value("input", "");
            // Absent from triggers saved before CC values were kept: any value.
            if (t.kind == MidiTriggerKind::CC && jt.contains("value"))
                t.value = std::clamp(jt.value("value", 0), 0, 127);
        };
        int si = 0;
        for (const auto& jt : j.value("sceneTriggers", json::array())) {
            if (si >= kSceneTriggerCount) break;
            triggerFromJson(jt, state.sceneTriggers[si++]);
        }
        const json jnav = j.value("sceneNavTriggers", json::object());
        for (int i = 0; i < 3; i++)
            if (jnav.contains(kSceneNavNames[i]))
                triggerFromJson(jnav.at(kSceneNavNames[i]), state.sceneTriggers[kSceneTriggerCount + i]);
        // Absent before transport triggers existed: neither button has one.
        const json jtransport = j.value("transportTriggers", json::object());
        for (int i = 0; i < 2; i++)
            if (jtransport.contains(kTransportNames[i]))
                triggerFromJson(jtransport.at(kTransportNames[i]),
                                state.sceneTriggers[kTransportTriggerFirst + i]);
        // Absent before pattern triggers existed: no pattern has one.
        for (const auto& jt : j.value("patternTriggers", json::array())) {
            if (!jt.is_object() || !jt.contains("pattern")) continue;
            MidiTrigger t;
            triggerFromJson(jt, t);
            if (t.kind != MidiTriggerKind::None)
                state.patternTriggers[jt.value("pattern", -1)] = t;
        }
    }
    state.harmonyRootTrigger = j.value("harmonyRootTrigger", -1);
    // Absent before Loop mode had its own meter: -1, "follow the song".
    state.loopSigTop    = j.value("loopSigTop",    -1);
    state.loopSigBottom = j.value("loopSigBottom",  4);
    state.loopSigBeat   = j.value("loopSigBeat",    0);
    {
        int si = 0;
        for (const auto& js : j.value("scenes", json::array())) {
            if (si >= (int)state.scenes.size()) break;
            for (const auto& jp : js) state.scenes[si].push_back(jp.get<int>());
            ++si;
        }
    }
    state.songLoopEnabled  = j.value("songLoopEnabled",  false);
    state.songLoopStartCol = j.value("songLoopStartCol", 0);
    state.songLoopEndCol   = j.value("songLoopEndCol",   -1);
    if (j.contains("timeline"))
        state.timeline = timelineFromJson(j.at("timeline"));
    for (const auto& jc : j.value("jackOutputs", json::array()))
        state.jackOutputs.push_back({jc.value("portName", ""),
                                     backendFromString(jc.value("backend", "jack")),
                                     jc.value("midi2", false)});
    for (const auto& ji : j.value("midiInputs", json::array())) {
        const std::string name = ji.value("name", "");
        if (!name.empty())
            state.midiInputs.push_back({name, backendFromString(ji.value("backend", "jack"))});
    }
    // A project saved when Luvie had a single MIDI input carries "midiInput"
    // instead (and one saved before that, nothing): it becomes that one input,
    // and every instrument listens to it on the channel it used to filter to.
    int legacyChannel = 0;
    if (state.midiInputs.empty()) {
        MidiBackend backend = MidiBackend::Jack;
        if (j.contains("midiInput")) {
            const auto& mi = j.at("midiInput");
            backend       = backendFromString(mi.value("backend", "jack"));
            legacyChannel = std::clamp(mi.value("channel", 0), 0, 16);
        }
        state.midiInputs.push_back({kDefaultMidiInputName, backend});
    }
    // Absent in projects saved before MIDI learn: they keep the defaults AppState
    // starts with. Present but empty means the user cleared them all, so it is
    // honoured rather than refilled.
    if (j.contains("midiLearn")) {
        state.midiLearn.clear();
        for (auto& [type, js] : j.at("midiLearn").items()) {
            const std::string kind = js.value("kind", "");
            MidiSrc src;
            if (kind == "cc")            src = {MidiSrcKind::CC, std::clamp(js.value("num", 0), 0, 127)};
            else if (kind == "bend")     src = {MidiSrcKind::PitchBend, 0};
            else if (kind == "pressure") src = {MidiSrcKind::Pressure, 0};
            else continue;
            state.midiLearn[type] = src;
        }
    }
    auto instrArray = j.contains("jackInstruments") ? j.value("jackInstruments", json::array())
                                                    : j.value("jackChannels",    json::array());
    for (const auto& jc : instrArray) {
        JackInstrument ch;
        ch.id          = jc.value("id", 0);
        ch.name        = jc.value("name", "");
        ch.portName    = jc.value("portName", "");
        ch.midiChannel = jc.value("midiChannel", 1);
        if (jc.contains("drumMap"))
            for (auto& [k, v] : jc["drumMap"].items())
                ch.drumMap[std::stoi(k)] = v.get<std::string>();
        ch.isDrum            = jc.value("isDrum",            false);
        ch.programNumber     = jc.value("programNumber",     -1);
        ch.bankMsb           = jc.value("bankMsb",           -1);
        ch.bankLsb           = jc.value("bankLsb",           -1);
        ch.gm1Instrument     = jc.value("gm1Instrument",     -1);
        ch.inputName         = jc.value("inputName", state.midiInputs[0].name);
        ch.inputChannel      = std::clamp(jc.value("inputChannel", legacyChannel), 0, 16);
        ch.split             = keySplitFromString(jc.value("split", ""));
        ch.splitNote         = std::clamp(jc.value("splitNote", 60), 0, 127);
        ch.passThrough       = jc.value("passThrough", true);
        ch.transposeOctaves  = std::clamp(jc.value("transposeOctaves", 0),
                                          -kMaxTransposeOctaves, kMaxTransposeOctaves);
        ch.transposeNotes    = std::clamp(jc.value("transposeNotes", 0),
                                          -kMaxTransposeNotes, kMaxTransposeNotes);
        state.jackInstruments.push_back(std::move(ch));
    }
    return true;
}

// Crash-safe save: write to a sibling temp file first, then atomically rename it
// over the target. If the temp write fails we abort and leave the existing file
// untouched. std::filesystem::rename replaces an existing destination on both
// POSIX and Windows (MSVC maps it to MoveFileEx with MOVEFILE_REPLACE_EXISTING),
// so a half-written file can never clobber a good project. The temp file lives in
// the same directory as the target so the rename is a same-volume move.
bool saveAppState(const AppState& state, const std::string& filePath) {
    namespace fs = std::filesystem;
    fs::path target(filePath);
    fs::path tmp = target;
    tmp += ".tmp";

    {
        std::ofstream f(tmp);
        if (!f) return false;
        f << appStateToJsonString(state);
        f.flush();
        if (!f.good()) {
            std::error_code ec;
            fs::remove(tmp, ec);   // drop the partial temp file
            return false;
        }
    }

    std::error_code ec;
    fs::rename(tmp, target, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

bool loadAppState(const std::string& filePath, AppState& state) {
    std::ifstream f(filePath);
    if (!f) return false;
    std::string str((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return appStateFromJsonString(str, state);
}
