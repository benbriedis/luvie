// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "drumPatternEditor.hpp"
#include "inlineEditDispatch.hpp"
#include "cursors.hpp"
#include "modern/accidentalText.hpp"
#include <FL/Fl.H>
#include <FL/fl_draw.H>
#include <algorithm>

static constexpr Fl_Color colBtnOff  = 0x29354800;
static constexpr Fl_Color colSoloOn  = 0x22C55E00;
static constexpr Fl_Color colMuteOn  = 0xEF444400;
static constexpr Fl_Color colTextOn  = FL_WHITE;
static constexpr Fl_Color colTextOff = 0x64748B00;
static constexpr Fl_Color colFlash   = 0x3B82F600;   // briefly lit on click

// ---------------------------------------------------------------------------
// DrumNoteLabels
// ---------------------------------------------------------------------------

DrumNoteLabels::DrumNoteLabels(int x, int y, int w, int numRows, int rowHeight)
    : Fl_Widget(x, y, w, numRows * rowHeight),
      numRows(numRows), rowHeight(rowHeight)
{}

DrumNoteLabels::~DrumNoteLabels() { Fl::remove_timeout(clearFlashCb, this); }

void DrumNoteLabels::flash(int midi)
{
    flashMidi = midi;
    Fl::remove_timeout(clearFlashCb, this);
    Fl::add_timeout(0.15, clearFlashCb, this);
    redraw();
}

void DrumNoteLabels::clearFlashCb(void* self)
{
    auto* dl = static_cast<DrumNoteLabels*>(self);
    dl->flashMidi = -1;
    dl->redraw();
}

void DrumNoteLabels::draw()
{
    static constexpr Fl_Color bgCol     = 0x1F293700;
    static constexpr Fl_Color borderCol = 0x37415100;

    fl_color(bgCol);
    fl_rectf(x(), y(), w(), h());
    fl_color(borderCol);
    fl_rectf(x() + w() - 1, y(), 1, h());

    static constexpr const char* noteNames[] = {
        "C","C#","D","D#","E","F","F#","G","G#","A","A#","B"
    };
    fl_font(FL_HELVETICA, 10);
    for (int r = 0; r < numRows; r++) {
        int midiNote = rowOffset + numRows - 1 - r;
        if (midiNote < 0 || midiNote > 127) continue;
        int ry = y() + r * rowHeight;
        if (midiNote == flashMidi || liveNotes.lit(midiNote)) {
            fl_color(colFlash);
            fl_rectf(x(), ry, w() - 1, rowHeight);
        }
        fl_color(FL_WHITE);
        std::string label;
        auto it = drumMap.find(midiNote);
        if (it != drumMap.end()) {
            label = it->second;
        } else if (fallbackNoteNames) {
            label = std::string(noteNames[midiNote % 12]) + std::to_string(midiNote / 12 - 1);
        } else {
            label = std::to_string(midiNote);
        }
        fl_push_clip(x() + 4, ry, w() - 8, rowHeight);
        accidentalText::draw(label.c_str(), x() + 4, ry, w() - 8, rowHeight, FL_ALIGN_LEFT,
                             FL_WHITE, FL_HELVETICA, 10, accidentalText::typedSignAt);
        fl_pop_clip();
    }
}

bool DrumNoteLabels::rowAt(int ey, int& midiNote, int& rowY, int& rowH) const
{
    int r = (ey - y()) / rowHeight;
    if (r < 0 || r >= numRows) return false;
    int m = rowOffset + numRows - 1 - r;
    if (m < 0 || m > 127) return false;
    midiNote = m;
    rowY     = y() + r * rowHeight;
    rowH     = rowHeight;
    return true;
}

int DrumNoteLabels::handle(int event)
{
    if (int r = contextMenuCursorHandle(this, event); r >= 0) return r;
    if (event == FL_PUSH) {
        if (Fl::event_button() == FL_RIGHT_MOUSE) {
            if (onRightClick) onRightClick();
            return 1;
        }
        int midiNote, rowY, rowH;
        if (rowAt(Fl::event_y(), midiNote, rowY, rowH)) {
            flash(midiNote);
            if (onRowClicked) onRowClicked(midiNote);
        }
        return 1;
    }
    return Fl_Widget::handle(event);
}

// ---------------------------------------------------------------------------
// DrumRowControls
// ---------------------------------------------------------------------------

DrumRowControls::DrumRowControls(int x, int y, int w, int numRows, int rowHeight)
    : Fl_Widget(x, y, w, numRows * rowHeight),
      numRows(numRows), rowHeight(rowHeight)
{}

void DrumRowControls::draw()
{
    static constexpr Fl_Color bgCol     = 0x1F293700;
    static constexpr Fl_Color borderCol = 0x37415100;

    const std::set<int>* solo = nullptr;
    const std::set<int>* mute = nullptr;
    bool anySolo = false;
    if (pattern && patternId >= 0) {
        for (const auto& p : pattern->get().patterns) {
            if (p.id != patternId) continue;
            solo    = &p.drumSolo;
            mute    = &p.drumMute;
            anySolo = !p.drumSolo.empty();
            break;
        }
    }

    int pad  = 1;
    int half = w() / 2;

    for (int i = 0; i < numRows; i++) {
        int midiNote = rowOffset + numRows - 1 - i;
        int ry       = y() + i * rowHeight;
        int bh       = rowHeight - 2 * pad;

        bool isSolo = solo && solo->count(midiNote);
        bool isMute = mute && mute->count(midiNote);

        fl_color(bgCol);
        fl_rectf(x(), ry, w(), rowHeight);
        fl_color(borderCol);
        fl_line(x(), ry + rowHeight - 1, x() + w() - 1, ry + rowHeight - 1);

        fl_font(FL_HELVETICA_BOLD, 9);

        // S (solo) — left half
        int sx = x() + pad;
        int sw = half - pad - pad;
        fl_color(isSolo ? colSoloOn : colBtnOff);
        fl_rectf(sx, ry + pad, sw, bh);
        fl_color(isSolo ? colTextOn : colTextOff);
        fl_draw("S", sx, ry + pad, sw, bh, FL_ALIGN_CENTER);

        // M (mute) — right half
        int mx = x() + half + pad;
        int mw = w() - half - pad - pad;
        fl_color(isMute ? colMuteOn : colBtnOff);
        fl_rectf(mx, ry + pad, mw, bh);
        fl_color(isMute ? colTextOn : colTextOff);
        fl_draw("M", mx, ry + pad, mw, bh, FL_ALIGN_CENTER);
    }
}

int DrumRowControls::handle(int event)
{
    if (event == FL_PUSH && Fl::event_button() == FL_LEFT_MOUSE && pattern && patternId >= 0) {
        int r = (Fl::event_y() - y()) / rowHeight;
        if (r < 0 || r >= numRows) return 1;
        int midiNote = rowOffset + numRows - 1 - r;
        if (midiNote < 0 || midiNote > 127) return 1;

        bool isSoloBtn = Fl::event_x() < x() + w() / 2;
        for (const auto& p : pattern->get().patterns) {
            if (p.id != patternId) continue;
            if (isSoloBtn)
                pattern->setDrumNoteSolo(patternId, midiNote, !p.drumSolo.count(midiNote));
            else
                pattern->setDrumNoteMute(patternId, midiNote, !p.drumMute.count(midiNote));
            break;
        }
        return 1;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// DrumPatternEditor
// ---------------------------------------------------------------------------

DrumPatternEditor::DrumPatternEditor(int x, int y, int visibleW, int numRows, int numCols,
                                     int rowHeight, int colWidth, float snap, NoteContextPopup& popup)
    : BasePatternEditor(x, y, visibleW, numRows, numCols, rowHeight, colWidth, snap, labelsW + controlsW),
      drumLabels(x + scrollbarW, y + rulerH, labelsW, numRows, rowHeight),
      drumRowControls(x + scrollbarW + labelsW, y + rulerH, controlsW, numRows, rowHeight),
      drumGrid(numRows, numCols, rowHeight, colWidth, snap, popup),
      drumLabelInput(x + scrollbarW, y + rulerH, labelsW, rowHeight)
{
    const int gridH        = numRows * rowHeight;
    const int visibleGridW = visibleW - scrollbarW - labelsW - controlsW;

    drumLabels.position(x + scrollbarW, y + rulerH);
    drumRowControls.position(x + scrollbarW + labelsW, y + rulerH);
    drumGrid.position(x + scrollbarW + labelsW + controlsW, y + rulerH);
    drumGrid.size(visibleGridW, gridH);
    drumGrid.setPlayhead(&playhead);
    drumGrid.setSliceController(&sliceCtl, &paramGrid);
    sliceCtl.addView(&drumGrid);

    // Align the ruler triangle/seek and the param lanes with the grid's left
    // margin before beat 0.
    gridPadX = drumGrid.getPadX();
    paramGrid.setPadX(drumGrid.getPadX());

    drumLabelInput.hide();
    drumLabelInput.box(FL_FLAT_BOX);
    drumLabelInput.color(0x2D374800);
    drumLabelInput.textcolor(FL_WHITE);
    drumLabelInput.cursor_color(FL_WHITE);
    drumLabelInput.when(FL_WHEN_ENTER_KEY);
    drumLabelInput.callback([](Fl_Widget*, void* d) {
        static_cast<DrumPatternEditor*>(d)->commitDrumLabelEdit();
    }, this);
    drumLabelInput.onUnfocus([this]() { commitDrumLabelEdit(); });

    gridPane.add(drumLabels);
    gridPane.add(drumRowControls);
    gridPane.add(drumGrid);
    gridPane.add(drumLabelInput);
    gridPane.add(paramLabels);
    gridPane.add(paramGrid);

    playhead.setOwner(this);

    setRowOffset(24);  // default view around MIDI 36 (bass drum area)

    end();
}

DrumPatternEditor::~DrumPatternEditor() = default;

void DrumPatternEditor::focusPattern()
{
    if (!pattern || lastSelectedTrack < 0) { setRowOffset(24); return; }
    const auto& tracks = pattern->get().tracks;
    if (lastSelectedTrack >= (int)tracks.size()) { setRowOffset(24); return; }
    int patId = tracks[lastSelectedTrack].lanes.empty() ? 0 : tracks[lastSelectedTrack].lanes[0].patternId;
    auto notes = pattern->buildDrumPatternNotes(patId);
    if (notes.empty()) { setRowOffset(24); return; }
    int lowest = 127;
    for (const auto& n : notes) lowest = std::min(lowest, n.note);
    setRowOffset(std::max(0, lowest - 1));
}

void DrumPatternEditor::setAllDrumMaps(const std::map<int, std::map<int, std::string>>& maps)
{
    allDrumMaps = maps;
    applyCurrentDrumMap();
}

void DrumPatternEditor::setDrumLabel(int instrId, int midiNote, const std::string& label)
{
    if (label.empty())
        allDrumMaps[instrId].erase(midiNote);
    else
        allDrumMaps[instrId][midiNote] = label;
    applyCurrentDrumMap();
}

// Right-click "Rename": resolve the row under the cursor now, return a closure
// that opens the inline editor on it when the menu item is chosen.
std::function<void()> DrumPatternEditor::labelsRenameHandler()
{
    int midiNote, rowY, rowH;
    if (!drumLabels.rowAt(Fl::event_y(), midiNote, rowY, rowH))
        return {};
    return [this, midiNote, rowY, rowH]() { startDrumLabelEdit(midiNote, rowY, rowH); };
}

// Right-click "Reset note name": as above, but only on a row that has a name.
std::function<void()> DrumPatternEditor::labelsResetNameHandler()
{
    int midiNote, rowY, rowH;
    const int instrId = currentInstrumentId();
    if (!drumLabels.rowAt(Fl::event_y(), midiNote, rowY, rowH)) return {};
    auto it = allDrumMaps.find(instrId);
    if (it == allDrumMaps.end() || !it->second.count(midiNote)) return {};
    return [this, instrId, midiNote]() { changeDrumLabel(instrId, midiNote, ""); };
}

// The user's own change of a name: shown here, and passed on. Empty clears it.
void DrumPatternEditor::changeDrumLabel(int instrId, int midiNote, const std::string& label)
{
    setDrumLabel(instrId, midiNote, label);
    if (onDrumLabelChanged) onDrumLabelChanged(instrId, midiNote, label);
}

void DrumPatternEditor::startDrumLabelEdit(int midiNote, int rowY, int rowH)
{
    if (editingMidiNote >= 0) commitDrumLabelEdit();

    int instrId = currentInstrumentId();
    if (instrId == 0) return;

    std::string current;
    auto mit = allDrumMaps.find(instrId);
    if (mit != allDrumMaps.end()) {
        auto nit = mit->second.find(midiNote);
        if (nit != mit->second.end()) current = nit->second;
    }

    editingMidiNote = midiNote;
    drumLabelInput.resize(drumLabels.x(), rowY, drumLabels.w(), rowH);
    drumLabelInput.value(current.c_str());
    drumLabelInput.show();
    drumLabelInput.take_focus();
    drumLabelInput.insert_position(drumLabelInput.size(), 0);
    InlineEditDispatch::install(&drumLabelInput, [this]() { commitDrumLabelEdit(); });
}

void DrumPatternEditor::commitDrumLabelEdit()
{
    if (editingMidiNote < 0) return;
    int note = editingMidiNote;
    editingMidiNote = -1;
    InlineEditDispatch::uninstall();
    std::string newLabel = drumLabelInput.value();
    drumLabelInput.hide();

    int instrId = currentInstrumentId();
    if (instrId != 0) changeDrumLabel(instrId, note, newLabel);
    redraw();
}

void DrumPatternEditor::cancelDrumLabelEdit()
{
    if (editingMidiNote < 0) return;
    editingMidiNote = -1;
    InlineEditDispatch::uninstall();
    drumLabelInput.hide();
    redraw();
}

void DrumPatternEditor::applyCurrentDrumMap()
{
    // The pattern on screen: the selected lane's, as the editors and the
    // label menu use.
    const Pattern* pat = nullptr;
    if (pattern) {
        int patId = pattern->get().patternIdForSelectedLane();
        for (const auto& p : pattern->get().patterns)
            if (p.id == patId) { pat = &p; break; }
    }
    if (!pat) { drumLabels.setDrumMap({}); drumLabels.setFallbackNoteNames(false); return; }
    auto mit = allDrumMaps.find(pat->instrumentId);
    drumLabels.setDrumMap(mit != allDrumMaps.end() ? mit->second : std::map<int, std::string>{});
    drumLabels.setFallbackNoteNames(patternRowLabels(*pat) == RowLabels::NoteNames);
}

void DrumPatternEditor::setGridPattern(int patId)
{
    for (const auto& p : pattern->get().patterns) {
        if (p.id == patId && p.type == PatternType::DRUM) {
            drumGrid.setPattern(pattern, patId);
            break;
        }
    }
}

void DrumPatternEditor::afterTimelineChanged(int patId)
{
    applyCurrentDrumMap();
    drumRowControls.setPattern(patId >= 0 ? pattern : nullptr, patId);
}

void DrumPatternEditor::resize(int x, int y, int w, int h)
{
    if (editingMidiNote >= 0) cancelDrumLabelEdit();
    Editor::resize(x, y, w, h);
}

int DrumPatternEditor::handle(int event)
{
    if (event == FL_KEYDOWN && Fl::event_key() == FL_Escape && editingMidiNote >= 0) {
        cancelDrumLabelEdit();
        return 1;
    }
    return Editor::handle(event);
}

