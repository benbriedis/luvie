// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef PATTERN_DATA_HPP
#define PATTERN_DATA_HPP

#include "chords.hpp"        // noteToneIndex, rowToMidi
#include "keyMap.hpp"
#include "timeSettings.hpp"  // BeatUnit
#include "tuning.hpp"
#include <cmath>
#include <algorithm>
#include <iterator>   // std::size
#include <set>
#include <string>
#include <vector>

// Contents of a single pattern: the notes, drum hits and automation that the
// pattern editors manipulate. The song-level arrangement structs that aggregate
// these (Pattern instances, Lanes, Tracks, Timeline) live in songEditor/timeline.hpp.

enum class PatternType { HARMONY = 0, DRUM = 1, PIANOROLL = 2 };

// Short tag naming a pattern's kind, drawn faintly under the pattern name in the
// song editor's track labels and in the loop editor's pattern blocks.
inline const char* patternKindLabel(PatternType type)
{
	switch (type) {
		case PatternType::PIANOROLL: return "pianoroll";
		case PatternType::DRUM:      return "drums";
		default:                     return "harmony";
	}
}

// How the kind tag is drawn, in both places: its point size, and how far its colour
// sits from the background towards the text colour (fl_color_average's weight).
inline constexpr int   patternKindSize  = 9;
inline constexpr float patternKindBlend = 0.6f;

// What the pattern editors label a row with when the instrument has no name of its
// own for that note. Auto is the pattern type's default: MIDI numbers for drums, note
// names (C4) for the others. Cents is for tuned patterns, and shows a ratio instead
// for a step that is exactly one. See patternRowLabels() for what each type offers.
enum class RowLabels { Auto = 0, Numbers = 1, NoteNames = 2, Cents = 3 };

struct DrumNote {
	int   id;
	int   note;        // MIDI note number (0–127)
	float beat;
	float velocity = 0.8f;
};

struct Note {
	int   id;
	int   row;          // abs_row in current chord encoding; for a bonus note: the pitch group only
	float beat;
	float length;
	float velocity    = 0.0f;
	// A bonus note is one whose degree no longer fits the pattern's chord — it sits
	// in a greyed "bonus row" above the chord's degrees within its pitch group, and
	// keeps its own degree so a later switch back to a bigger chord restores it.
	// Bonus notes play like any other; see noteToneIndex() in chords.hpp.
	bool  bonus       = false;
	int   bonusDegree = -1;  // degree the note kept (>= chord size); -1 when not a bonus note
};

struct ParamPoint {
	int   id;
	float beat;
	int   value   = 63;    // 0-127 for CC, 0-16383 for pitch bend
	bool  anchor  = false; // can't be deleted or moved horizontally
};

struct ParamLane {
	int                      id;
	std::string              type;    // the parameter it automates: "Pitch", "Cutoff", ... (see paramDefs.hpp)
	std::vector<ParamPoint>  points;  // sorted by beat
	int                      instrumentId = 0;  // owning instrument; routes to its port only
};

struct Pattern {
	int   id;
	float lengthBeats;
	PatternType            type = PatternType::HARMONY;
	std::vector<Note>      notes;
	std::vector<DrumNote>  drumNotes;
	std::set<int>          drumSolo;   // MIDI notes to solo (empty = all play)
	std::set<int>          drumMute;   // MIDI notes to silence
	std::vector<ParamLane> paramLanes;
	int  instrumentId = 0;             // 0 = no routing assigned
	std::string name;                  // display name; empty = auto ("InstrumentName N")
	int timeSigTop    = 4;
	int timeSigBottom = 4;
	timeSettings::BeatUnit beat = timeSettings::beatUnitDefault;
	int  rootPitch = 0;      // base note index (matches rootChoice)
	std::string chordHash;   // stable ChordDef hash; empty = "major" (see chords.hpp)
	bool useSharp  = false;  // #/b display spelling
	int  divisions = 0;      // index into kPatternDivisors; 0 = None
	bool snapEnabled = true; // snap new notes and resized edges to the divisions
	int  zoomPct   = 200;    // horizontal zoom, % of the x1 column width (kZoomPercents in patternPanel.cpp)
	RowLabels rowLabels = RowLabels::Auto;  // unnamed rows' labels
	// Harmony and pianoroll. In a harmony pattern anything but 12-TET makes the rows
	// every step of the tuning, and chordHash is then not used (see tuning.hpp). A
	// pianoroll pattern's rows stay the keys of the keyboard: the tuning and the key
	// map decide what each key sounds (see keyMap.hpp).
	Tuning tuning;
	KeyMap keyMap;           // pianoroll only
};

// The beat subdivisions the Div control offers, indexed by Pattern::divisions.
inline constexpr int kPatternDivisors[]  = { 1, 2, 3, 4, 5, 6, 7 };
inline constexpr int kDivisionsDefault   = 0;  // None

// Parts per beat for a Pattern::divisions index, falling back to the default for
// an index out of range.
inline int patternDivisor(int divisionsIdx)
{
	if (divisionsIdx < 0 || divisionsIdx >= (int)std::size(kPatternDivisors))
		divisionsIdx = kDivisionsDefault;
	return kPatternDivisors[divisionsIdx];
}

// The Snap quantum in beats for a pattern's own Div and Snap settings, or 0 when
// Snap is off. What the panel sends the editors for the pattern on screen.
inline float patternSnapBeats(const Pattern& p)
{
	return p.snapEnabled ? 1.0f / (float)patternDivisor(p.divisions) : 0.0f;
}

// Degrees per pitch group of a harmony pattern: its chord or scale's size, or for a
// tuned pattern the tuning's steps per group. What every harmony note is encoded
// against (see encodeHarmonyNote in observablePattern.cpp).
inline int patternHarmonySize(const Pattern& pat)
{
	if (!pat.tuning.isTwelveTet()) return tuningGroupSteps(pat.tuning);
	return chordDefForHash(pat.chordHash).size;
}

// Pitch of a note in a tuned (not 12-TET) harmony pattern, as a fractional MIDI
// note, clamped to the MIDI range. Allocation-free.
inline double tunedNotePitch(const Pattern& pat, const Note& note)
{
	const int size = tuningGroupSteps(pat.tuning);
	const int tone = note.bonus ? note.row * size + note.bonusDegree : note.row;
	return std::clamp(tuningTonePitch(pat.tuning, pat.rootPitch, tone), 0.0, 127.0);
}

// Whether a pattern's notes sound anywhere but on the 12-TET keys.
inline bool patternIsTuned(const Pattern& pat)
{
	if (pat.type == PatternType::PIANOROLL) return keysRetuned(pat.tuning, pat.keyMap);
	return pat.type == PatternType::HARMONY && !pat.tuning.isTwelveTet();
}

// What a pattern's unnamed rows show: its setting, or the default where the setting is
// not one the pattern can use. (Cents say nothing in an untuned pattern, but the
// setting is kept for when it is tuned again.) Never Auto.
inline RowLabels patternRowLabels(const Pattern& p)
{
	const bool drum = p.type == PatternType::DRUM;
	switch (p.rowLabels) {
	case RowLabels::Numbers:
		if (p.type != PatternType::HARMONY) return RowLabels::Numbers;
		break;
	case RowLabels::Cents:
		if (patternIsTuned(p)) return RowLabels::Cents;
		break;
	case RowLabels::NoteNames: return RowLabels::NoteNames;
	case RowLabels::Auto:      break;
	}
	return drum ? RowLabels::Numbers : RowLabels::NoteNames;
}

// What the label menu switches to next: note names, cents if the pattern is tuned,
// MIDI numbers if its rows are MIDI notes, and round again. The same as now when
// there is nothing else to show.
inline RowLabels patternNextRowLabels(const Pattern& p)
{
	const bool numbers = p.type != PatternType::HARMONY;
	switch (patternRowLabels(p)) {
	case RowLabels::NoteNames:
		if (patternIsTuned(p)) return RowLabels::Cents;
		return numbers ? RowLabels::Numbers : RowLabels::NoteNames;
	case RowLabels::Cents:
		return numbers ? RowLabels::Numbers : RowLabels::NoteNames;
	default:
		return RowLabels::NoteNames;
	}
}

// MIDI pitch a stored note sounds at. A pianoroll pattern keeps the MIDI key
// number itself in `row`; a harmony pattern keeps a chord-tone index that only
// becomes a pitch once resolved against the pattern's root and chord. Every
// playback path (Sequencer's RT snapshot, the soft Playhead output) must go
// through here, else pianoroll rows get read as chord tones and land far above
// the top of the MIDI range. chordIndex is pre-resolved from pat.chordHash by
// the caller (chordIndexForHash) as it is loop-invariant. For a tuned pattern
// this is the nearest key to patternNotePitch(), which also says if the note is
// silent. Allocation-free, so it is safe
// to call from the RT thread.
inline int patternNoteMidi(const Pattern& pat, const Note& note, int chordIndex)
{
	if (pat.type == PatternType::PIANOROLL)
		return std::clamp((int)std::lround(keyPitch(pat.tuning, pat.keyMap, note.row)), 0, 127);
	if (!pat.tuning.isTwelveTet())
		return std::clamp((int)std::lround(tunedNotePitch(pat, note)), 0, 127);
	int tone = noteToneIndex(note.row, note.bonus, note.bonusDegree, chordIndex);
	return rowToMidi(tone, pat.rootPitch, chordIndex);
}

// Fractional MIDI pitch a stored note sounds at (69.0 = A4), clamped to the MIDI
// range. Every note of an untuned pattern is a whole number; a tuned one's lie
// between. -1 for a pianoroll note that makes no sound: its key is left out of the
// key map, or tuned out of range. chordIndex as for patternNoteMidi(), shift as for
// keyPitch(). Allocation-free.
inline double patternNotePitch(const Pattern& pat, const Note& note, int chordIndex,
                               double shift = 0.0)
{
	if (pat.type == PatternType::PIANOROLL)
		return keyPitch(pat.tuning, pat.keyMap, note.row, shift);
	const double pitch = pat.tuning.isTwelveTet() ? patternNoteMidi(pat, note, chordIndex)
	                                              : tunedNotePitch(pat, note);
	return std::clamp(pitch + shift, 0.0, 127.0);
}

#endif
