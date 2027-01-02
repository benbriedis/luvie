// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "basePatternEditor.hpp"
#include "noteAuditioner.hpp"
#include <FL/Fl.H>
#include <algorithm>
#include <cmath>

BasePatternEditor::BasePatternEditor(int x, int y, int visibleW, int numRows, int numCols,
                                     int rowHeight, int colWidth, float snap, int lw)
    : Editor(x, y, visibleW, rulerH + numRows * rowHeight + hScrollH, numCols, colWidth),
      gridPane(x, y + rulerH, visibleW, numRows * rowHeight + hScrollH),
      paramLabels(x + scrollbarW, y + rulerH + numRows * rowHeight, lw),
      paramGrid(x + scrollbarW + lw, y + rulerH + numRows * rowHeight,
                visibleW - scrollbarW - lw, colWidth, snap)
{
    rulerOffsetX = scrollbarW + lw;
    seekingEnabled = false;
    playhead.onTick = [this]() { followPlayhead(); };
    baseColWidth   = colWidth;
    sliceCtl.setSnap(snap);
    paramGrid.setSliceController(&sliceCtl);
    sliceCtl.addView(&paramGrid);

    const int gridH        = numRows * rowHeight;
    const int paramY       = y + rulerH + gridH;
    const int visibleGridW = visibleW - scrollbarW - lw;

    scrollbar = new GridScrollPane(x, y + rulerH, scrollbarW, gridH);
    scrollbar->linesize(1);
    scrollbar->callback([](Fl_Widget* w, void* d) {
        auto* self = static_cast<BasePatternEditor*>(d);
        auto* sb   = static_cast<GridScrollPane*>(w);
        int maxOff = std::max(0, self->totalRows() - self->gridNumRows());
        self->setRowOffset(maxOff - (int)sb->value());
    }, this);

    paramScrollbar = new GridScrollPane(x, paramY, scrollbarW, kParamAreaH);
    paramScrollbar->linesize(1);
    paramScrollbar->callback([](Fl_Widget* w, void* d) {
        auto* self = static_cast<BasePatternEditor*>(d);
        auto* sb   = static_cast<GridScrollPane*>(w);
        self->paramLaneOffset = (int)sb->value();
        self->paramGrid.setLaneOffset(self->paramLaneOffset);
        self->paramLabels.setLaneOffset(self->paramLaneOffset);
    }, this);
    paramScrollbar->hide();

    hScrollbar = new GridScrollPane(x + scrollbarW + lw, paramY,
                                    visibleGridW, hScrollH, GridScrollPane::HORIZONTAL);
    hScrollbar->linesize(1);
    hScrollbar->callback([](Fl_Widget* w, void* d) {
        auto* self = static_cast<BasePatternEditor*>(d);
        auto* sb   = static_cast<GridScrollPane*>(w);
        self->setColOffset((int)sb->value());
    }, this);
    hScrollbar->hide();

    if (numCols * colWidth > visibleGridW) {
        hScrollbar->value(0, visibleGridW / colWidth, 0, numCols);
        hScrollbar->show();
    }

    paramLabels.hide();
    paramGrid.hide();
    paramGrid.setNumCols(numCols);

    // The scrolling body lives in gridPane (sized to content in relayout()).
    // Establish child ordering; subclass ctors append their own widgets after these.
    gridPane.add(*scrollbar);
    gridPane.add(*paramScrollbar);
    gridPane.add(*hScrollbar);
}

BasePatternEditor::~BasePatternEditor()
{
    swapObserver(pattern, nullptr, this);
}

void BasePatternEditor::setPatternPlayhead(ITransport* t, ObservablePattern* pat, int trackIndex)
{
    swapObserver(pattern, pat, this);
    playhead.setTransport(t, pat ? pat->song() : nullptr);
    playhead.setPatternTrack(trackIndex);
}

double BasePatternEditor::currentConcertShift() const
{
    return pattern ? concertShift(pattern->get(), currentInstrumentId()) : 0.0;
}

void BasePatternEditor::auditionPitch(double pitch)
{
    if (auditioner && pitch >= 0.0)
        auditioner->play(currentInstrumentId(), (int)std::lround(pitch), 100, 0.5f,
                         (int32_t)std::lround(pitch * 512.0));
}

int BasePatternEditor::currentInstrumentId() const
{
    if (!pattern) return 0;
    const auto& tl    = pattern->get();
    int         patId = tl.patternIdForSelectedLane();
    for (const auto& p : tl.patterns)
        if (p.id == patId) return p.instrumentId;
    return 0;
}

void BasePatternEditor::followGrowth(int patId, float headBeat)
{
    if (patId != lastPatId) return;
    const int colW = gridColWidth();
    if (colW <= 0) return;
    const int visibleCols = gridWidgetW() / colW;
    const int headCol     = (int)headBeat;
    if (visibleCols > 1 && headCol >= colOffset + visibleCols - 1)
        setColOffset(headCol - visibleCols + 2);
}

void BasePatternEditor::followPlayhead()
{
    // Only while playing and on screen, so a stopped or hidden editor keeps
    // wherever the user scrolled it.
    if (!playhead.transportPlaying() || !visible_r()) { wasFollowing = false; return; }
    const int colW = gridColWidth();
    if (colW <= 0) return;
    const int   visibleW    = gridWidgetW();
    const int   visibleCols = visibleW / colW;
    const int   headX       = playhead.xOffset();
    const float headBeat    = (float)headX / colW;
    const int   headPx      = headX - colOffset * colW;

    if (!wasFollowing || headBeat < lastHeadBeat) {
        // Just started, became visible, or the pattern wrapped (or was seeked)
        // back: if the head is off screen, bring it to the left edge.
        if (headPx < 0 || headPx >= visibleW)
            setColOffset((int)headBeat);
    } else if (headPx >= visibleW && visibleCols > 0) {
        // Page forward the moment the head crosses the visible right edge.
        setColOffset(colOffset + visibleCols);
    }
    wasFollowing = true;
    lastHeadBeat = headBeat;
}

void BasePatternEditor::setAuditioner(NoteAuditioner* a)
{
    auditioner = a;
    labelsSetOnRowClicked([this](int midi) {
        if (!auditioner || midi < 0) return;
        if (const double shift = currentConcertShift(); shift != 0.0)
            auditionPitch(std::clamp(midi + shift, 0.0, 127.0));
        else
            auditioner->play(currentInstrumentId(), midi, 100, 0.5f);
    });
}

void BasePatternEditor::setNoteLabelsContextPopup(NoteLabelsContextPopup* popup)
{
    labelsSetOnRightClick([this, popup]() {
        if (!popup || !pattern || lastSelectedTrack < 0) return;
        if (lastSelectedTrack >= (int)pattern->get().tracks.size()) return;
        int patId = pattern->get().patternIdForSelectedLane();
        setParamTarget(popup, patId);
        // Offer the next thing the rows can be labelled with, if there is another.
        std::function<void()> onNextLabels;
        RowLabels next = RowLabels::NoteNames;
        if (const Pattern* p = pattern->song()->patternById(patId)) {
            next = patternNextRowLabels(*p);
            if (next != patternRowLabels(*p))
                onNextLabels = [this, patId, next]() { pattern->setPatternRowLabels(patId, next); };
        }
        popup->setNextLabels(std::move(onNextLabels), next);
        popup->setResetName(labelsResetNameHandler());
        popup->open(
            Fl::event_x(), Fl::event_y(),
            [this, patId](const char* type) { return pattern->hasPatternParamLane(patId, type); },
            [this, patId](const char* type) { pattern->addPatternParamLane(patId, type); },
            {},                       // no "Remove automation" from the note labels
            labelsRenameHandler()
        );
    });
}

// The pattern's instrument, whose parameters its lanes are.
void BasePatternEditor::setParamTarget(NoteLabelsContextPopup* popup, int patId) const
{
    int instrId = 0;
    for (const auto& p : pattern->get().patterns)
        if (p.id == patId) instrId = p.instrumentId;
    popup->setParamTarget(instrId, ParameterSubmenu::ownParamNames(&pattern->get(), instrId));
}

void BasePatternEditor::setParamLabelsContextPopup(NoteLabelsContextPopup* popup)
{
    paramLabels.onRightClick = [this, popup](int laneId) {
        if (!popup || !pattern || lastSelectedTrack < 0) return;
        if (lastSelectedTrack >= (int)pattern->get().tracks.size()) return;
        int patId = pattern->get().patternIdForSelectedLane();
        std::function<void()> onRemove;
        std::string laneType;   // for MIDI learn, which binds the type, not this lane
        if (laneId >= 0) {
            onRemove = [this, laneId]() { pattern->removePatternParamLane(laneId); };
            for (const auto& p : pattern->get().patterns)
                for (const auto& l : p.paramLanes)
                    if (l.id == laneId) laneType = l.type;
        }
        setParamTarget(popup, patId);
        popup->setResetName({});
        popup->setNextLabels({}, RowLabels::NoteNames);   // nor a row label style
        popup->open(
            Fl::event_x(), Fl::event_y(),
            [this, patId](const char* type) { return pattern->hasPatternParamLane(patId, type); },
            [this, patId](const char* type) { pattern->addPatternParamLane(patId, type); },
            std::move(onRemove),
            {},                       // no "Rename" for a param lane
            std::move(laneType)
        );
    };
}

void BasePatternEditor::onTimelineChanged()
{
    if (!pattern) return;
    const auto& tl       = pattern->get();
    int         sel      = tl.selectedTrackIndex;
    int         selLane  = tl.selectedLaneId;
    bool trackChanged = (sel != lastSelectedTrack) || (selLane != lastSelectedLaneId);
    lastSelectedTrack  = sel;
    lastSelectedLaneId = selLane;

    if (sel < 0 || sel >= (int)tl.tracks.size()) {
        sliceCtl.setPattern(pattern, -1);
        afterTimelineChanged(-1);
        return;
    }
    int patId = tl.patternIdForSelectedLane();
    bool patChanged = (patId != lastPatId);

    lastPatId = patId;
    // Drops the slice when the pattern changes, trims it when it shrinks.
    sliceCtl.setPattern(pattern, patId);

    if (trackChanged) playhead.setPatternTrack(sel);
    if (trackChanged || patChanged) {
        setGridPattern(patId);
        paramGrid.setPattern(pattern, patId);
        lastLengthBeats = -1.0f;
    } else {
        paramGrid.update(pattern, patId);
    }
    applyPatternLength(patId);
    paramLabels.setPattern(pattern, patId);
    updateParamScrollbar();
    afterTimelineChanged(patId);
}

// Keep the visible column count in step with the pattern's length (the Bars
// control edits lengthBeats; every editor renders one column per beat).
void BasePatternEditor::applyPatternLength(int patId)
{
    if (patId <= 0 || !pattern) return;
    float lb = 0.0f;
    for (const auto& p : pattern->get().patterns)
        if (p.id == patId) { lb = p.lengthBeats; break; }

    if (lb <= 0.0f || lb == lastLengthBeats) return;
    lastLengthBeats = lb;

    gridSetNumCols((int)lb);
    paramGrid.setNumCols((int)lb);
    playhead.setNumCols((int)lb);

    // setColOffset() shows and hides the horizontal scrollbar, but the strip it
    // occupies is reserved by relayout(), so a length that crosses the overflow
    // threshold has to re-run the layout or the scrollbar appears over the bottom
    // row of notes. Flexible-bars recording crosses it mid-take; the Bars spinner
    // has always been able to cross it too.
    const bool hadHScroll = hScrollbar && hScrollbar->visible();
    setColOffset(colOffset);
    if (hScrollbar && hScrollbar->visible() != hadHScroll) {
        relayout();
        setColOffset(colOffset);
    }
    redraw();
}

void BasePatternEditor::setZoom(float factor)
{
    // A column narrower than a pixel would divide by zero in the column-offset
    // arithmetic, so zooming out bottoms out rather than collapsing.
    int cw = std::max(1, (int)std::lround(baseColWidth * factor));
    if (cw == gridColWidth()) return;
    gridSetColWidth(cw);
    paramGrid.setColWidth(cw);
    playhead.setColWidth(cw);
    relayout();
    redraw();
}

void BasePatternEditor::setRowOffset(int offset)
{
    int total  = totalRows();
    int maxOff = std::max(0, total - gridNumRows());
    offset = std::clamp(offset, 0, maxOff);
    labelsSetRowOffset(offset);
    gridSetRowOffset(offset);
    if (scrollbar)
        scrollbar->value(maxOff - offset, gridNumRows(), 0, total);
}

void BasePatternEditor::setColOffset(int offset)
{
    if (!hScrollbar) return;
    int visibleCols = gridWidgetW() / gridColWidth();
    colOffset = std::clamp(offset, 0, std::max(0, gridNumCols() - visibleCols));
    hScrollPixel = colOffset * gridColWidth();
    gridSetColOffset(colOffset);
    paramGrid.setColOffset(colOffset);
    hScrollbar->value(colOffset, visibleCols, 0, gridNumCols());

    if (gridNumCols() * gridColWidth() > gridWidgetW())
        hScrollbar->show();
    else
        hScrollbar->hide();
    redraw();
}

void BasePatternEditor::updateParamScrollbar()
{
    int total = paramGrid.numLanes();
    if (total > kMaxVisParams) {
        int maxOff = total - kMaxVisParams;
        paramLaneOffset = std::clamp(paramLaneOffset, 0, maxOff);
        if (paramScrollbar)
            paramScrollbar->value(paramLaneOffset, kMaxVisParams, 0, total);
    } else {
        paramLaneOffset = 0;
    }
    paramGrid.setLaneOffset(paramLaneOffset);
    paramLabels.setLaneOffset(paramLaneOffset);
    relayout();
}

void BasePatternEditor::relayout()
{
    const int bx = x(), gy = y(), bw = w(), bh = h();
    const int lanes        = paramGrid.numLanes();
    const int visRows      = std::min(lanes, kMaxVisParams);
    const int paramAreaH   = visRows * kParamRowH;
    const int lw           = labelsWidth();
    const int visibleGridW = std::max(1, bw - scrollbarW - lw);
    const int rowH         = gridRowHeight();
    // The ruler's grid area starts where the grid does. The labels can change width
    // (a tuned harmony pattern adds a column), so this follows them; set once in the
    // constructor, the ruler's playhead triangle was left behind the grid's line.
    rulerOffsetX = scrollbarW + lw;

    // Reserve the horizontal-scrollbar strip only when it is actually shown
    // (i.e. the columns overflow the visible width). When the pattern fits, the
    // note area extends all the way down to the control bar instead of leaving a
    // permanent empty strip. Only whole rows are interactive.
    const int hScrollReserve = (gridNumCols() * gridColWidth() > visibleGridW) ? hScrollH : 0;
    const int  availNoteH   = std::max(rowH, bh - rulerH - paramAreaH - hScrollReserve);
    const int  contentNoteH = totalRows() * rowH;
    const bool needsVScroll = contentNoteH > availNoteH;
    const int  noteAreaH    = std::max(rowH, needsVScroll ? (availNoteH / rowH) * rowH
                                                          : contentNoteH);
    const int newNumRows = std::max(1, noteAreaH / rowH);
    const int noteTop    = gy + rulerH;
    const int paramY     = noteTop + noteAreaH;

    scrollbar->resize(bx, noteTop, scrollbarW, noteAreaH);
    labelsSetNumRows(newNumRows);
    labelsResize(bx + scrollbarW, noteTop, lw, noteAreaH);
    gridSetNumRows(newNumRows);
    gridResize(bx + scrollbarW + lw, noteTop, visibleGridW, noteAreaH);

    if (paramAreaH > 0) {
        paramLabels.resize(bx + scrollbarW, paramY, lw, paramAreaH);
        paramGrid.resize(bx + scrollbarW + lw, paramY, visibleGridW, paramAreaH);
        paramLabels.show();
        paramGrid.show();
        if (lanes > kMaxVisParams) {
            paramScrollbar->resize(bx, paramY, scrollbarW, paramAreaH);
            paramScrollbar->show();
        } else {
            paramScrollbar->hide();
        }
    } else {
        paramLabels.hide();
        paramGrid.hide();
        paramScrollbar->hide();
    }

    hScrollbar->resize(bx + scrollbarW + lw, paramY + paramAreaH, visibleGridW, hScrollH);

    // The scrolling body pane is sized to the content (plus the horizontal-scrollbar
    // strip when one is shown); any gap below it down to the control bar is painted
    // as clean background by Editor::draw().
    gridPane.resize(bx, noteTop, bw, noteAreaH + paramAreaH + hScrollReserve);

    setRowOffset(currentRowOffset());
    setColOffset(colOffset);
}
