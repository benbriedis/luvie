// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef HARMONY_LABELS_HPP
#define HARMONY_LABELS_HPP

#include <FL/Fl_Widget.H>
#include <FL/Fl.H>
#include "liveNoteLights.hpp"
#include "tuning.hpp"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

std::string noteName(int n, int rootPitch, int chordIndex, bool useSharp);
// The 12-TET note or quarter tone a fractional label pitch matches, or "".
std::string tuningNoteMatch(double pitch, bool useSharp);
// That, or failing one the nearest 12-TET note and how far off it is ("C5+16\u00a2").
std::string tunedPitchName(double pitch, bool useSharp);

class HarmonyLabels : public Fl_Widget {
public:
    // A tuned pattern's ratio column, and the gap before it.
    static constexpr int kRatioColW  = 28;   // the narrowest; wider for long ratios
    static constexpr int kRatioGap   = 6;
    static constexpr int kStepIndent = 4;   // the step number, from the left edge
private:
    int              numRows;
    int              rowHeight;
    int              rootPitch      = 0;
    int              chordIndex     = 0;   // resolved from the pattern's chord hash
    bool             useSharp       = true;
    int              rowOffset      = 0;
    int              totalTones     = 30;   // in virtual-row units
    std::vector<int> bonusDegrees;           // sorted ascending
    int              pitchGroupSize     = 3;    // chordSize + bonusDegrees.size()
    int              chordSize          = 3;
    int              flashVPos          = -1;   // virtual position briefly lit after a click
    Tuning           tuning;                  // not 12-TET: rows are the tuning's steps
    int              ratioColW_ = kRatioColW;

    int         computeTotalTones() const;
    int         toneForRow(int virtualPos) const;   // tone index; -1 for none
    std::string noteForRow(int virtualPos) const;
    std::string ratioForRow(int virtualPos) const;  // "3/2", or "" (tuned only)
    std::string toneName(int n) const;   // tone index -> label
    double      tonePitch(int n) const;  // tone index -> fractional MIDI note
    int         midiForRow(int r) const;
    double      pitchForRow(int r) const;   // fractional MIDI note; -1 if empty
    void        flash(int virtualPos);
    static void clearFlashCb(void* self);
    void        draw() override;
    int         handle(int event) override;

public:
    std::function<void()>    onRightClick;
    std::function<void(int)> onRowClicked;   // visual row clicked → MIDI pitch
    // As onRowClicked, for a tuned pattern's row: the nearest key and the exact
    // pitch as Pitch 7.9. Used instead of onRowClicked when set and tuned.
    std::function<void(int, int32_t)> onTunedRowClicked;
    // Notes arriving on the MIDI input, lit on every row that sounds that pitch.
    // A pitch outside the chord has no row, so it is heard but not shown.
    LiveNoteLights           liveNotes{this};

    HarmonyLabels(int x, int y, int w, int numRows, int rowHeight);
    ~HarmonyLabels();

    void setParams(int rootPitch, std::string_view chordHash, bool useSharp,
                   const Tuning& tuning = {});
    void setRowOffset(int offset);
    void setNumRows(int n) { numRows = n; }
    void setBonusDegrees(const std::vector<int>& bd, int gs);
    int  getTotalTones() const { return totalTones; }
    // The ratio column's width for this pattern: room for its longest ratio.
    int  ratioColW() const { return ratioColW_; }
    int  getRowOffset()  const { return rowOffset; }
};

#endif
