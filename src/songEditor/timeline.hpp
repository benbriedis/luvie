// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef TIMELINE_HPP
#define TIMELINE_HPP

#include "patternData.hpp"   // Note, DrumNote, ParamLane, Pattern, PatternType
#include "timeSettings.hpp"  // BeatUnit
#include "paramDefs.hpp"     // ParamDef
#include <cmath>
#include <string>
#include <vector>

// Song-level arrangement: how patterns are placed on tracks/lanes over time,
// plus tempo/time-signature markers and the overall Timeline aggregate. The
// per-pattern content structs live in patternEditors/patternData.hpp.

inline constexpr double kStandardConcertPitch = 440.0;
inline constexpr double kMinConcertPitch      = 380.0;
inline constexpr double kMaxConcertPitch      = 480.0;

struct Instrument {
    int         id;
    std::string name;
    bool        isDrum = false;
    // Parameters this instrument's synth has, or standard ones it overrides. A
    // standard parameter left as it is has no entry. See paramDefs.hpp.
    std::vector<ParamDef> paramDefs;
};

// Tempo in beats per minute, where a beat is the BeatUnit of the time signature
// in force. Crotchets per minute — what the timing math runs on — is derived:
// see ObservableSong::cpmAt().
//
// A Linear marker is a ramp rather than a point: the tempo goes from bpm to
// endBpm over the bars [bar, bar + lengthBars), stepping once per beat, and
// endBpm is the tempo in force from bar + lengthBars onwards. The ramp therefore
// ends flush with the end of bar (bar + lengthBars - 1). The three ramp fields
// are ignored — and not written to the song file — when curve is Immediate.
//
// A ramp's bpm is derived, not chosen: it is the tempo already in force where
// the ramp starts, so ObservableSong::sortBpms() recomputes it from the previous
// marker and the song file leaves it out. The one exception is the very first
// marker, which has no earlier tempo to inherit and so owns its bpm outright.
struct BpmMarker {
	int   bar;
	float bpm;
	timeSettings::TempoCurve curve = timeSettings::TempoCurve::Immediate;
	int   lengthBars = 1;      // Linear only; >= 1
	float endBpm     = 0.0f;   // Linear only

	bool  isRamp()    const { return curve == timeSettings::TempoCurve::Linear; }
	// One past the last bar the ramp covers; == bar for an immediate marker.
	int   rampEndBar() const { return isRamp() ? bar + lengthBars : bar; }
};

struct TimeSigMarker {
	int bar;
	int top;
	int bottom;
	timeSettings::BeatUnit beat = timeSettings::beatUnitDefault;
};

struct PatternInstance {
	int   id;
	int   patternId;
	float startBar;
	float length;          // instance length in bars
	float startOffset = 0.0f;  // beat offset into the pattern to start playing from
};

// A single row of pattern instances within a Track (instrument).
// Phase 1: each Track has exactly one Lane.
struct Lane {
	int id;
	int patternId = 0;   // the pattern displayed in the pattern editor for this lane
	bool solo     = false;
	bool mute     = false;
	std::vector<PatternInstance> patterns;
};

struct Track {
	int  id;
	int  instrumentId    = 0;
	bool stackedLanes    = false;
	std::vector<Lane> lanes;
	std::vector<int>  loopLanes;  // lane IDs in loop-editor order (independent of lanes[])
};

// Discriminates the three kinds of visible row in the song grid.
enum class RowKind { Lane, Header, Param };

// One entry per visible row; determines display order.
// Lane  → id is a Lane ID (holds pattern instances)
// Header→ id is a Track ID (instrument name row, holds no instances)
// Param → id is a ParamLane ID (automation lane)
struct RowRef {
	RowKind kind;
	int     id;
};

struct Timeline {
	std::vector<BpmMarker>     bpms;
	std::vector<TimeSigMarker> timeSigs;
	std::vector<Pattern>       patterns;  // pattern definitions
	std::vector<Track>         tracks;
	std::vector<Instrument>    instruments;
	std::vector<ParamLane>     paramLanes;
	std::vector<RowRef>        rowOrder;  // interleaved display order (song editor)
	std::vector<int>           loopOrder; // track IDs in loop editor display order
	// Scales imported from .scl files (Settings > Custom tunings), offered in every
	// harmony pattern's scale menu and pianoroll's tuning menu, under Custom. A
	// pattern keeps its own copy of the tuning it uses, so removing one here leaves
	// its patterns as they are. Keyboard maps (.kbm) work the same way.
	std::vector<Tuning>        customScales;
	std::vector<KeyMap>        customKeyMaps;
	// What A4 is tuned to, in Hz. See concertShift().
	double                     concertPitch       = kStandardConcertPitch;
	int                        selectedTrackIndex = -1;
	int                        selectedLaneId     = -1;

	std::string instrumentName(int id) const {
		for (const auto& i : instruments)
			if (i.id == id) return i.name;
		return {};
	}

	// Solo and mute belong to each pattern lane. A lane sounds unless it is muted,
	// or some other lane is soloed and it is not.
	bool anyLaneSolo() const {
		for (const auto& t : tracks)
			for (const auto& l : t.lanes)
				if (l.solo) return true;
		return false;
	}
	static bool laneAudible(const Lane& l, bool anySolo) {
		return !l.mute && (!anySolo || l.solo);
	}

	bool instrumentIsDrum(int id) const {
		for (const auto& i : instruments)
			if (i.id == id) return i.isDrum;
		return false;
	}

	const Instrument* instrument(int id) const {
		for (const auto& i : instruments)
			if (i.id == id) return &i;
		return nullptr;
	}

	// What the instrument's `name` parameter sends; false when neither the
	// instrument nor the standard set defines it, and the lane is not sent.
	bool paramDef(int instrumentId, const std::string& name, ParamDef& out) const {
		static const std::vector<ParamDef> none;
		const Instrument* in = instrument(instrumentId);
		return resolveParamDef(in ? in->paramDefs : none, name, out);
	}
	// A lane's value range and starting value. An undefined parameter is taken
	// as a CC resting at 0, so its lane can still be drawn and edited.
	int paramMax(int instrumentId, const std::string& name) const {
		ParamDef d;
		return paramDef(instrumentId, name, d) ? paramMaxValue(d) : 127;
	}
	int paramDefault(int instrumentId, const std::string& name) const {
		ParamDef d;
		return paramDef(instrumentId, name, d) ? paramDefaultValue(d) : 0;
	}

	int patternIdForSelectedLane() const {
		if (selectedTrackIndex < 0 || selectedTrackIndex >= (int)tracks.size()) return 0;
		const auto& track = tracks[selectedTrackIndex];
		if (track.lanes.empty()) return 0;
		for (const auto& l : track.lanes)
			if (l.id == selectedLaneId) return l.patternId;
		return track.lanes[0].patternId;
	}
};

// How far the song's concert pitch moves instrument `instrId`'s notes, in semitones.
// None for a drumkit, whose keys are drums rather than pitches. Allocation-free.
inline double concertShift(const Timeline& tl, int instrId)
{
	if (tl.concertPitch == kStandardConcertPitch) return 0.0;
	for (const auto& i : tl.instruments)
		if (i.id == instrId && i.isDrum) return 0.0;
	return 12.0 * std::log2(tl.concertPitch / kStandardConcertPitch);
}

#endif
