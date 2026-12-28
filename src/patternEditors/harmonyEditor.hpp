// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef HARMONY_EDITOR_HPP
#define HARMONY_EDITOR_HPP

#include "basePatternEditor.hpp"
#include "harmonyGrid.hpp"
#include "harmonyLabels.hpp"
#include "noteContextPopup.hpp"
#include "noteAuditioner.hpp"
#include <vector>

class HarmonyEditor : public BasePatternEditor {
    static constexpr int labelsW      = 70;
    // A tuned pattern's labels add a column for the ratio each step makes with the
    // root, as wide as its longest ratio needs, and a little more room for names
    // that carry their distance from a 12-TET note ("14  G#6-16c").
    int labelsTunedW() const {
        return labelsW + 6 + harmonyLabels.ratioColW() + HarmonyLabels::kRatioGap;
    }

    HarmonyLabels  harmonyLabels;
    HarmonyGrid harmonyGrid;
public:
    ISelectionHost* selectionHost() { return &harmonyGrid; }
private:
    int         rootPitch       = 0;
    int         chordIndex      = 0;   // resolved from the pattern's chord hash
    Tuning      tuning;                // not 12-TET: rows are the tuning's steps

    int  computeDefaultOffset(int patId) const;

    int  labelsWidth()      const override { return tuning.isTwelveTet() ? labelsW : labelsTunedW(); }
    int  totalRows()        const override { return harmonyLabels.getTotalTones(); }
    int  gridNumRows()      const override { return harmonyGrid.numRows; }
    int  gridNumCols()      const override { return harmonyGrid.numCols; }
    int  gridRowHeight()    const override { return harmonyGrid.rowHeight; }
    int  gridColWidth()     const override { return harmonyGrid.colWidth; }
    int  gridWidgetW()      const override { return harmonyGrid.w(); }
    int  currentRowOffset() const override { return harmonyLabels.getRowOffset(); }
    void gridSetRowOffset(int off) override { harmonyGrid.setRowOffset(off); }
    void gridSetColOffset(int off) override { harmonyGrid.setColOffset(off); }
    void gridSetColWidth(int cw)   override { harmonyGrid.colWidth = cw; }
    void gridSetNumRows(int n)     override { harmonyGrid.setNumRows(n); }
    void gridSetNumCols(int n)     override { harmonyGrid.numCols = n; }
    void gridResize(int x, int y, int w, int h) override { harmonyGrid.resize(x, y, w, h); }
    void labelsSetRowOffset(int off) override { harmonyLabels.setRowOffset(off); }
    void labelsSetNumRows(int n)     override { harmonyLabels.setNumRows(n); }
    void labelsResize(int x, int y, int w, int h) override { harmonyLabels.resize(x, y, w, h); }
    void labelsSetOnRightClick(std::function<void()> fn) override { harmonyLabels.onRightClick = std::move(fn); }
    void labelsSetOnRowClicked(std::function<void(int)> fn) override {
        harmonyLabels.onRowClicked = std::move(fn);
        // A tuned row is auditioned at its exact pitch, on a port that can send it.
        harmonyLabels.onTunedRowClicked = [this](int midi, int32_t pitch79) {
            if (auditioner && midi >= 0)
                auditioner->play(currentInstrumentId(), midi, 100, 0.5f, pitch79);
        };
    }
    LiveNoteLights& labelsLiveNotes() override { return harmonyLabels.liveNotes; }

    void setGridPattern(int patId) override;

public:
    HarmonyEditor(int x, int y, int visibleW, int numRows, int numCols,
                  int rowHeight, int colWidth, float snap, NoteContextPopup& popup);
    ~HarmonyEditor();

    void setNoteParams(int rootPitch, std::string_view chordHash, bool useSharp,
                       const Tuning& tuning = {});
    int  numPatternBeats() const { return harmonyGrid.numCols; }
    void focusPattern() override;
    void setSnap(float s) override { harmonyGrid.setSnap(s); BasePatternEditor::setSnap(s); }
    void setDivisions(int d) override { harmonyGrid.setDivisions(d); }
    void setRapidMode(bool r)      { harmonyGrid.setRapidMode(r); }
};

#endif
