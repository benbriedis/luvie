// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "harmonyLabels.hpp"
#include "chords.hpp"
#include "cursors.hpp"
#include "modern/accidentalText.hpp"
#include <FL/fl_draw.H>
#include <FL/Fl_Window.H>
#include <algorithm>
#include <cmath>

static constexpr Fl_Color flashCol     = 0x3B82F600;   // briefly lit on click
static constexpr double   flashSeconds = 0.15;

static const char* sharpNames[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
static const char* flatNames[]  = {"C","Db","D","Eb","E","F","Gb","G","Ab","A","Bb","B"};

std::string noteName(int n, int rootPitch, int chordIndex, bool useSharp)
{
    // The pitch the row plays (rowToMidi, before its clamp), named in scientific
    // pitch notation like every other note name in Luvie: MIDI 60 is C4.
    int rootMidi0    = 12 + (rootPitch + 9) % 12;
    int midi         = rootMidi0 + chordToneOffset(chordDefs[chordIndex], n);
    int noteOct      = midi / 12 - 1;
    int semitone     = midi % 12;
    const char* name = useSharp ? sharpNames[semitone] : flatNames[semitone];
    return std::string(name) + std::to_string(noteOct);
}

HarmonyLabels::HarmonyLabels(int x, int y, int w, int numRows, int rowHeight)
    : Fl_Widget(x, y, w, numRows * rowHeight), numRows(numRows), rowHeight(rowHeight)
{}

HarmonyLabels::~HarmonyLabels() { Fl::remove_timeout(clearFlashCb, this); }

void HarmonyLabels::flash(int virtualPos)
{
    flashVPos = virtualPos;
    Fl::remove_timeout(clearFlashCb, this);
    Fl::add_timeout(flashSeconds, clearFlashCb, this);
    redraw();
}

void HarmonyLabels::clearFlashCb(void* self)
{
    auto* nl = static_cast<HarmonyLabels*>(self);
    nl->flashVPos = -1;
    nl->redraw();
}

// Fractional MIDI pitch of tone index n, as playback resolves it (rowToMidi for a
// chord or scale, tuningTonePitch for a tuning).
double HarmonyLabels::tonePitch(int n) const {
    if (!tuning.isTwelveTet()) return tuningTonePitch(tuning, rootPitch, n);
    return rowToMidi(n, rootPitch, chordIndex);
}

// How near a tuning step must come to a 12-TET note, or to the quarter tone
// halfway between two, to be named as it.
static constexpr double kNoteMatchCents = 10.0;

static bool isNatural(int semitone)
{
    static constexpr bool natural[12] = {true,false,true,false,true,true,
                                         false,true,false,true,false,true};
    return natural[((semitone % 12) + 12) % 12];
}

static std::string spell(int midi, bool useSharp, const char* suffix = "")
{
    const int semitone = ((midi % 12) + 12) % 12;
    const char* nm = useSharp ? sharpNames[semitone] : flatNames[semitone];
    return std::string(nm) + suffix + std::to_string(midi / 12 - 1);
}

// The note a fractional label pitch lands on, or "" if it is near neither a
// 12-TET note nor a quarter tone. A quarter tone is spelt one way only, as the
// pattern's sharp/flat setting spells its semitones: with sharps, up from the
// natural below, with a half sharp ("C+4", C + 50 cents) or a sharp and a half
// ("C^4", C + 150); with flats, down from the natural above, with a half flat
// ("D~4", D - 50) or a flat and a half ("D=4", D - 150). accidentalText draws
// "+", "^", "~" and "=" after a note letter as those signs.
std::string tuningNoteMatch(double pitch, bool useSharp)
{
    const int nearest = (int)std::lround(pitch);
    if (std::fabs(pitch - nearest) * 100.0 <= kNoteMatchCents)
        return spell(nearest, useSharp);
    const int lower = (int)std::floor(pitch), upper = lower + 1;
    if (std::fabs(pitch - lower - 0.5) * 100.0 > kNoteMatchCents) return {};
    if (useSharp)
        return isNatural(lower) ? spell(lower, true, "+") : spell(lower - 1, true, "^");
    return isNatural(upper) ? spell(upper, false, "~") : spell(upper + 1, false, "=");
}

// A row's label. A chord or scale tone is named as a note. A tuning's step is
// named by the 12-TET note or quarter tone it matches, or, if it matches neither,
// by the nearest 12-TET note and how far off it is ("C5+16\u00a2"), so every row
// says where it sits against the keyboard. (Its step number is drawn apart, in a
// column of its own: see draw().)
std::string HarmonyLabels::toneName(int n) const {
    if (tuning.isTwelveTet()) return noteName(n, rootPitch, chordIndex, useSharp);
    return tunedPitchName(tonePitch(n), useSharp);
}

std::string tunedPitchName(double pitch, bool useSharp)
{
    std::string name = tuningNoteMatch(pitch, useSharp);
    if (name.empty()) {
        const int nearest = (int)std::lround(pitch);
        const int dev     = (int)std::lround((pitch - nearest) * 100.0);
        name = spell(nearest, useSharp) + (dev > 0 ? "+" : "\xe2\x88\x92")
             + std::to_string(std::abs(dev)) + "\xc2\xa2";
    }
    return name;
}

int HarmonyLabels::computeTotalTones() const {
    int size         = chordSize;
    int enabledTotal = 0;
    for (int n = 0; n < 128 * size; n++) {
        // Only the tones playback can reach: past MIDI 127 a row would only
        // repeat 127, under a name it does not play.
        const bool fits = tuning.isTwelveTet()
            ? 12 + (rootPitch + 9) % 12 + chordToneOffset(chordDefs[chordIndex], n) <= 127
            : tuningTonePitch(tuning, rootPitch, n) <= 127.0 + 1e-9;
        if (!fits || (tuning.isTwelveTet() && n >= 10 * size)) break;
        enabledTotal++;
    }
    // Convert to virtual-row count: each pitch group is pitchGroupSize rows
    int numPitchGroups = (enabledTotal + size - 1) / size;
    return numPitchGroups * pitchGroupSize;
}

void HarmonyLabels::setParams(int root, std::string_view chordHash, bool sharp,
                              const Tuning& t) {
    rootPitch  = root;
    chordIndex = chordIndexForHash(chordHash);
    tuning     = t;
    chordSize  = t.isTwelveTet() ? chordDefs[chordIndex].size : tuningGroupSteps(t);
    useSharp   = sharp;
    totalTones = computeTotalTones();
    // Room for the longest ratio, as 10pt Helvetica sets it: a figure is 5.6px, the
    // slash 2.8. (Measured with fl_width this would need the display open.)
    ratioColW_ = kRatioColW;
    if (!tuning.isTwelveTet())
        for (int n = 0; n < totalTones; ++n)
            if (const SimpleRatio r = tuningRootRatio(tuning, rootPitch, n)) {
                const int figures = (int)(std::to_string(r.p).size() + std::to_string(r.q).size());
                ratioColW_ = std::max(ratioColW_, (int)std::ceil(figures * 5.6 + 2.8) + 3);
            }
    redraw();
}

void HarmonyLabels::setBonusDegrees(const std::vector<int>& bd, int gs) {
    bonusDegrees   = bd;
    pitchGroupSize = gs;
    totalTones     = computeTotalTones();
    redraw();
}

void HarmonyLabels::setRowOffset(int offset) {
    rowOffset = offset;
    redraw();
}

// virtualPos → the tone index that row sounds, bonus rows included; -1 if none
int HarmonyLabels::toneForRow(int virtualPos) const {
    if (pitchGroupSize <= 0) return -1;
    int gs         = pitchGroupSize;
    int pos        = ((virtualPos % gs) + gs) % gs;
    int pitchGroup = virtualPos / gs;
    if (pos >= chordSize) {
        // bonus row: the degree it kept
        int bIdx = pos - chordSize;
        if (bIdx >= (int)bonusDegrees.size()) return -1;
        return pitchGroup * chordSize + bonusDegrees[bIdx];
    }
    return pitchGroup * chordSize + pos;
}

// virtualPos → the note name that row sounds
std::string HarmonyLabels::noteForRow(int virtualPos) const {
    const int n = toneForRow(virtualPos);
    return n < 0 ? std::string() : toneName(n);
}

// virtualPos → the simple ratio a tuned row makes with the root, as "p/q"
std::string HarmonyLabels::ratioForRow(int virtualPos) const {
    const int n = toneForRow(virtualPos);
    if (n < 0 || tuning.isTwelveTet()) return {};
    const SimpleRatio r = tuningRootRatio(tuning, rootPitch, n);
    return r ? std::to_string(r.p) + "/" + std::to_string(r.q) : std::string();
}

// visual row → fractional MIDI pitch, matching playback; -1 if empty
double HarmonyLabels::pitchForRow(int r) const {
    if (pitchGroupSize <= 0) return -1;
    int virtualPos = rowOffset + (numRows - 1 - r);
    if (virtualPos < 0 || virtualPos >= totalTones) return -1;
    int gs = pitchGroupSize, pos = ((virtualPos % gs) + gs) % gs, pitchGroup = virtualPos / gs;
    int n;
    if (pos >= chordSize) {
        int bIdx = pos - chordSize;
        if (bIdx >= (int)bonusDegrees.size()) return -1;
        n = pitchGroup * chordSize + bonusDegrees[bIdx];
    } else {
        n = pitchGroup * chordSize + pos;
    }
    return std::clamp(tonePitch(n), 0.0, 127.0);
}

// visual row → MIDI pitch (canonical rowToMidi, matching playback); -1 if empty
int HarmonyLabels::midiForRow(int r) const {
    if (pitchGroupSize <= 0) return -1;
    int virtualPos = rowOffset + (numRows - 1 - r);
    if (virtualPos < 0 || virtualPos >= totalTones) return -1;
    int gs         = pitchGroupSize;
    int pos        = ((virtualPos % gs) + gs) % gs;
    int pitchGroup = virtualPos / gs;
    int n;
    if (pos >= chordSize) {
        int bIdx = pos - chordSize;
        if (bIdx >= (int)bonusDegrees.size()) return -1;
        n = pitchGroup * chordSize + bonusDegrees[bIdx];
    } else {
        n = pitchGroup * chordSize + pos;
    }
    if (!tuning.isTwelveTet())
        return std::clamp((int)std::lround(tonePitch(n)), 0, 127);
    return rowToMidi(n, rootPitch, chordIndex);
}

void HarmonyLabels::draw() {
    static constexpr Fl_Color    bgCol     = 0x1F293700;
    static constexpr Fl_Color    borderCol = 0x37415100;
    static constexpr Fl_Font     font      = FL_HELVETICA;
    static constexpr Fl_Fontsize fontSize  = 10;
    static constexpr Fl_Color    ratioCol  = 0xA5B4FC00;   // set apart from the names

    fl_color(bgCol);
    fl_rectf(x(), y(), w(), h());
    fl_color(borderCol);
    fl_rectf(x() + w() - 1, y(), 1, h());

    fl_font(font, fontSize);
    fl_color(FL_WHITE);

    for (int r = 0; r < numRows; r++) {
        int virtualPos = rowOffset + (numRows - 1 - r);
        if (virtualPos < 0 || virtualPos >= totalTones) continue;
        int ry = y() + r * rowHeight;

        // grey background on every bonus row, matching HarmonyGrid::rowBgColor
        if (pitchGroupSize > 0 && virtualPos % pitchGroupSize >= chordSize) {
            fl_color(0xCCCCCC00);
            fl_rectf(x(), ry, w() - 1, rowHeight);
        }
        if (virtualPos == flashVPos || liveNotes.lit(midiForRow(r))) {
            fl_color(flashCol);
            fl_rectf(x(), ry, w() - 1, rowHeight);
        }

        // Drawn with accidentalText, not fl_draw, so that the "#" and "b" in a
        // note name come out as the signs themselves. It has no clipping of its
        // own, so a name too wide for the strip is clipped here.
        // A tuned pattern's row reads step, name, ratio: the step number at the
        // left edge (none on a group's first step), the name right-aligned, and the
        // ratio the row makes with the root in a column on the right, left-aligned
        // so the ratios line up.
        if (!tuning.isTwelveTet()) {
            const int n = toneForRow(virtualPos);
            if (n >= 0 && n % chordSize != 0) {
                fl_font(font, fontSize);
                fl_color(FL_WHITE);
                fl_draw(std::to_string(n % chordSize).c_str(), x() + kStepIndent, ry,
                        w(), rowHeight, FL_ALIGN_LEFT);
            }
        }
        std::string label = noteForRow(virtualPos);
        const int   nameW = tuning.isTwelveTet() ? w() - 3 : w() - 3 - ratioColW_ - kRatioGap;
        fl_push_clip(x(), ry, nameW, rowHeight);
        accidentalText::draw(label.c_str(), x(), ry, nameW, rowHeight,
                             FL_ALIGN_RIGHT, FL_WHITE, font, fontSize);
        fl_pop_clip();
        if (!tuning.isTwelveTet()) {
            const std::string ratio = ratioForRow(virtualPos);
            if (!ratio.empty()) {
                fl_font(font, fontSize);
                fl_color(ratioCol);
                fl_push_clip(x() + nameW + kRatioGap, ry, ratioColW_, rowHeight);
                fl_draw(ratio.c_str(), x() + nameW + kRatioGap, ry, ratioColW_, rowHeight,
                        FL_ALIGN_LEFT);
                fl_pop_clip();
            }
        }
    }

}

int HarmonyLabels::handle(int event) {
    if (int r = contextMenuCursorHandle(this, event); r >= 0) return r;
    if (event == FL_PUSH) {
        if (Fl::event_button() == FL_RIGHT_MOUSE) {
            if (onRightClick) onRightClick();
        } else if (Fl::event_button() == FL_LEFT_MOUSE) {
            int r = (Fl::event_y() - y()) / rowHeight;
            if (r >= 0 && r < numRows) {
                flash(rowOffset + (numRows - 1 - r));
                if (onTunedRowClicked && !tuning.isTwelveTet()) {
                    const double pitch = pitchForRow(r);
                    if (pitch >= 0)
                        onTunedRowClicked((int)std::lround(pitch),
                                          (int32_t)std::lround(pitch * 512.0));
                } else if (onRowClicked) {
                    onRowClicked(midiForRow(r));
                }
            }
        }
        return 1;
    }
    return Fl_Widget::handle(event);
}
