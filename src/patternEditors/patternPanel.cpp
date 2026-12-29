// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "patternPanel.hpp"
#include "observableInstrument.hpp"
#include "chords.hpp"
#include "timeSettings.hpp"
#include "panelStyle.hpp"
#include "inlineEditDispatch.hpp"
#include "luvieDebug.hpp"
#include "timeSigSection.hpp"   // the Loop Editor's; its constructor lives here
#include <cstdio>
#include <FL/Fl.H>
#include <FL/fl_ask.H>
#include <FL/fl_draw.H>
#include <FL/Fl_Window.H>
#include <algorithm>
#include <cmath>

static constexpr int groupGap      = 12;
static constexpr int labelW        = 55;
static constexpr int nameW         = 150;
static constexpr int recentreBtnW  = 26;
static constexpr int zoomChoiceW   = 58;   // fits "0.5x" beside the chevron
static constexpr int toggleBtnW    = 26;
static constexpr int rootChoiceW   = 110;
static constexpr int choiceW       = 130;
static constexpr int timeSigLabelW = 28;
static constexpr int timeSigNumW   = 40;
static constexpr int slashW        = 12;
static constexpr int timeSigDenW   = 50;
static constexpr int barsLabelW    = 36;
static constexpr int barsInputW    = 40;
static constexpr int outChoiceW    = 155;
static constexpr int rapidBtnW     = 52;
static constexpr int rapidFoldedGap = 20;   // sets Rapid apart from the Out dropdown
static constexpr int colouredRowIndent = 6;  // left inset of the folded coloured row
static constexpr Fl_Color kRapidActiveColor = 0x3B82F600;
static constexpr int      recordBtnW        = 32;
static constexpr Fl_Color kRecordActiveColor = 0xDC262600;   // red while armed
static constexpr int      growBtnW          = 52;
// Amber: next to Record's red without reading as a second record button, and clear
// of the blue the Snap and Rapid toggles use.
static constexpr Fl_Color kGrowActiveColor  = 0xD9770600;
static constexpr Fl_Color kSnapActiveColor  = 0x3B82F600;

// Divisions split one beat (a time-signature denominator unit) into this many
// parts; the choice labels are "1/1" (1), "1/2", "1/3", "1/4", "1/5", "1/6" and
// "1/7".
// Horizontal zoom, as a percentage of the column width the editors were built
// at. Ordered coarsest to finest so the dropdown reads as a scale; the labels
// pair with the percentages by index, and the percentage -- not the index -- is
// what a pattern stores, so this list can be reordered without disturbing songs
// already saved.
static constexpr int     kZoomPercents[] = { 20, 50, 100, 200, 400 };
static const char* const kZoomLabels[]   = { "0.2x", "0.5x", "1x", "2x", "4x" };
static constexpr int     kZoomDefault    = 3;  // 2x

// The dropdown entry showing `pct`, or the default when nothing does.
static int zoomIndexForPct(int pct)
{
    for (int i = 0; i < (int)std::size(kZoomPercents); i++)
        if (kZoomPercents[i] == pct) return i;
    return kZoomDefault;
}

// ---------------------------------------------------------------------------
// Section struct constructors
// ---------------------------------------------------------------------------

KeySection::KeySection(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      baseLabel   (0, 0, kLabelW,  h, "Base"),
      sharpFlatBtn(0, 0, kBtnW,    h),
      rootChoice  (0, 0, kChoiceW, h),
      octaveChoice(0, 0, kOctaveW, h)
{
    gap(kGap);
    fixed(&baseLabel,    kLabelW);
    fixed(&sharpFlatBtn, kBtnW);
    fixed(&rootChoice,   kChoiceW);
    fixed(&octaveChoice, kOctaveW);
    octaveChoice.hide();
    end();
}

ChordSection::ChordSection(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      chordScaleBtn(0, 0, kLabelW,  h, "Chord", "Scale"),
      chordChoice  (0, 0, kChoiceW, h)
{
    gap(kGap);
    fixed(&chordScaleBtn, kLabelW);
    fixed(&chordChoice,   kChoiceW);
    end();
}

TimeSigSection::TimeSigSection(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      timeSigLabel(0, 0, kLabelW, h, "Sig"),
      timeSigNum  (0, 0, kNumW,   h),
      timeSigSlash(0, 0, kSlashW, h, "/"),
      timeSigDen  (0, 0, kDenW,   h)
{
    gap(kGap);
    fixed(&timeSigLabel, kLabelW);
    fixed(&timeSigNum,   kNumW);
    fixed(&timeSigSlash, kSlashW);
    fixed(&timeSigDen,   kDenW);
    end();
}

PatternSigSection::PatternSigSection(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      timeSigLabel(0, 0, kLabelW, h, "Sig"),
      timeSigBtn  (0, 0, kBtnW,   h)
{
    gap(kGap);
    fixed(&timeSigLabel, kLabelW);
    fixed(&timeSigBtn,   kBtnW);
    end();
}

BarsSection::BarsSection(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      barsLabel(0, 0, kLabelW, h, "Bars"),
      barsInput(0, 0, kInputW, h)
{
    gap(kGap);
    fixed(&barsLabel, kLabelW);
    fixed(&barsInput, kInputW);
    end();
}

DivisionsSection::DivisionsSection(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      divLabel (0, 0, kLabelW,  h, "Div"),
      divChoice(0, 0, kChoiceW, h),
      snapBtn  (0, 0, kBtnW,    h, "Snap")
{
    gap(kGap);
    fixed(&divLabel,  kLabelW);
    fixed(&divChoice, kChoiceW);
    fixed(&snapBtn,   kBtnW);
    end();
}

HarmonyControls::HarmonyControls(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      keySec  (0, 0, h),
      chordSec(0, 0, h)
{
    gap(kGap);
    margin(kMargin, 0, kMargin, 0);
    fixed(&keySec,   KeySection::kWidth);
    fixed(&chordSec, ChordSection::kWidth);
    end();
}

bool HarmonyControls::showOctave(bool show)
{
    if ((bool)keySec.octaveChoice.visible() == show) return false;
    if (show) keySec.octaveChoice.show(); else keySec.octaveChoice.hide();
    fixed(&keySec, keySec.width());
    size(width(), h());
    return true;
}

void HarmonyControls::draw()
{
    fl_color(kBg);
    fl_rectf(x(), y(), w(), h());
    draw_children();
}

void HarmonyControls::resize(int x, int y, int w, int h)
{
    int vpad = (h - kCtrlH) / 2;
    margin(kMargin, vpad, kMargin, vpad);
    Fl_Flex::resize(x, y, w, h);
}

TimeControls::TimeControls(int x, int y, int h)
    : Fl_Flex(x, y, kWidth, h, Fl_Flex::HORIZONTAL),
      timeSigSec(0, 0, h),
      barsSec   (0, 0, h),
      divSec    (0, 0, h)
{
    gap(kGap);
    margin(kMargin, 0, kMargin, 0);
    fixed(&timeSigSec, PatternSigSection::kWidth);
    fixed(&barsSec,    BarsSection::kWidth);
    fixed(&divSec,     DivisionsSection::kWidth);
    end();
}

void TimeControls::draw()
{
    fl_color(kBg);
    fl_rectf(x(), y(), w(), h());
    draw_children();
}

void TimeControls::resize(int x, int y, int w, int h)
{
    int vpad = (h - kCtrlH) / 2;
    margin(kMargin, vpad, kMargin, vpad);
    Fl_Flex::resize(x, y, w, h);
}

// ---------------------------------------------------------------------------

int PatternPanel::selectedPatternId() const
{
    if (!pattern) return 0;
    const auto& tl = pattern->get();
    int sel = tl.selectedTrackIndex;
    if (sel < 0 || sel >= (int)tl.tracks.size()) return 0;
    return tl.patternIdForSelectedLane();
}

// The snap quantum in grid beats (one beat = one time-signature denominator
// unit), or 0 when snapping is off. Divisions are fractions of that beat, so
// the time signature itself does not enter into it.
float PatternPanel::computeSnapBeats() const
{
    if (!timeControls.divSec.snapBtn.value()) return 0.0f;
    return 1.0f / (float)patternDivisor(timeControls.divSec.divChoice.value());
}

// How many parts the beat is split into (1 = None).
int PatternPanel::computeDivisions() const
{
    return patternDivisor(timeControls.divSec.divChoice.value());
}

float PatternPanel::computeZoomFactor() const
{
    int idx = zoomChoice.value();
    if (idx < 0 || idx >= (int)std::size(kZoomPercents)) idx = kZoomDefault;
    return kZoomPercents[idx] / 100.0f;
}

int PatternPanel::selectedZoomPct() const
{
    int idx = zoomChoice.value();
    if (idx < 0 || idx >= (int)std::size(kZoomPercents)) idx = kZoomDefault;
    return kZoomPercents[idx];
}

PatternPanel::PatternPanel(int x, int y, int w, int h)
    : ControlBar(x, y, w, h),
      input          (0, 0, nameW,       ctrlH),
      recentreBtn    (0, 0, recentreBtnW,ctrlH),
      zoomChoice     (0, 0, zoomChoiceW, ctrlH),
      patternName    (0, 0, nameW,       ctrlH),
      outChoice      (0, 0, outChoiceW,  ctrlH),
      harmonyControls(0, 0, ctrlH),
      timeControls   (0, 0, ctrlH),
      rapidBtn       (0, 0, rapidBtnW,   ctrlH, "Rapid"),
      growBtn        (0, 0, growBtnW,    ctrlH, "Grow"),
      recordBtn      (0, 0, recordBtnW,  ctrlH)
{
    initControls();
    initPatternName();
    initHarmonyControls();
    initZoomChoice();
    initTimeControls();
    initOutChoice();
    initRapidBtn();
    initGrowBtn();
    initRecordBtn();
    initInput();
    end();
    relayout();
}

void PatternPanel::initControls()
{
    // Move the inline editor to the end of the child list so it renders on top
    // of the control it overlays (z-order).
    remove(&input);
    add(&input);
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

// Which controls go on which row at this width. The controls on the dark panel
// background travel together as one run, the two coloured groups as another;
// when they no longer fit side by side the coloured run moves to its own row
// below the dark one.
std::vector<PanelRow> PatternPanel::buildLayout(int availW)
{
    const std::vector<PanelItem> dark = {
        {&recentreBtn, recentreBtnW},
        {&zoomChoice,  zoomChoiceW},
        {&patternName, nameW},
        {&outChoice,   outChoiceW},
    };
    const std::vector<PanelItem> coloured = {
        {&harmonyControls, harmonyControls.width()},
        {&timeControls,    TimeControls::kWidth},
    };
    const PanelItem rapid{&rapidBtn, rapidBtnW};
    // Record is the one control packed against the right edge rather than flowing
    // with the rest: it is the bar's only destructive action, and keeping it out
    // of the left-hand run means it does not shift about as controls come and go.
    const PanelItem record{&recordBtn, recordBtnW};
    // Grow belongs to Record — it changes what a take does — so it travels with it
    // on the right edge. The right run is laid out from the edge inwards, so
    // pushing Grow first puts it to Record's left.
    const PanelItem grow{&growBtn, growBtnW};

    PanelRow single;
    single.left = dark;
    single.left.insert(single.left.end(), coloured.begin(), coloured.end());
    single.left.push_back(rapid);
    single.right.push_back(grow);
    single.right.push_back(record);

    if (!canFold || rowWidth(single) <= availW)
        return { single };

    // A small inset so a little of the dark panel shows to the left of the
    // coloured background.
    PanelRow colouredRow;
    colouredRow.left   = coloured;
    colouredRow.indent = colouredRowIndent;

    // Rapid keeps company with the instrument dropdown, set apart by a wider gap.
    PanelRow darkRow;
    darkRow.left = dark;
    darkRow.left.push_back({ rapid.widget, rapid.width, rapidFoldedGap });
    darkRow.right.push_back(grow);
    darkRow.right.push_back(record);

    return { darkRow, colouredRow };
}

// The inline name editor overlays the name box, so it has to follow it.
void PatternPanel::afterLayout()
{
    if (editingPatId >= 0)
        input.resize(patternName.x(), patternName.y(), patternName.w(), patternName.h());
}

void PatternPanel::initPatternName()
{
    recentreBtn.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        if (self->onFocus) self->onFocus();
    }, this);

    patternName.box(FL_NO_BOX);
    patternName.labelcolor(panelText);
    patternName.align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
}

void PatternPanel::initHarmonyControls()
{
    auto& ks = harmonyControls.keySec;
    auto& cs = harmonyControls.chordSec;

    ks.baseLabel.box(FL_NO_BOX);
    ks.baseLabel.labelcolor(panelText);
    ks.baseLabel.align(FL_ALIGN_RIGHT | FL_ALIGN_INSIDE);

    ks.sharpFlatBtn.color(HarmonyControls::kBg);
    ks.sharpFlatBtn.labelcolor(panelText);
    ks.sharpFlatBtn.setBorderWidth(1);
    ks.sharpFlatBtn.setBorderColor(panelCtrlBorder);
    ks.sharpFlatBtn.tooltip("Spell notes with sharps or flats");
    ks.sharpFlatBtn.onToggle = [this](bool sharp) {
        int idx  = harmonyControls.keySec.rootChoice.value();
        useSharp = sharp;
        updateRootChoiceLabels(idx);
        commitHarmony();
    };

    updateRootChoiceLabels(0);

    auto paramsCb = [](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        self->commitHarmony();
    };
    for (int o = kMinBaseOctave; o <= kMaxBaseOctave; ++o)
        ks.octaveChoice.add(std::to_string(o).c_str());
    ks.octaveChoice.value(4 - kMinBaseOctave);
    ks.octaveChoice.color(HarmonyControls::kBg);
    ks.octaveChoice.setBorderColor(panelCtrlBorder);
    ks.octaveChoice.tooltip("The octave the base note sits in. This tuning does not "
                            "repeat at the octave, so the base note is the one place "
                            "it meets the 12-note scale exactly");
    ks.octaveChoice.callback(paramsCb, this);
    ks.rootChoice.color(HarmonyControls::kBg);
    ks.rootChoice.setBorderColor(panelCtrlBorder);
    ks.rootChoice.callback(paramsCb, this);
    ks.rootChoice.onRightClick = [this]() {
        if (onRootContextMenu) onRootContextMenu(Fl::event_x(), Fl::event_y());
    };
    refreshRootTooltip();

    cs.chordScaleBtn.color(HarmonyControls::kBg);
    cs.chordScaleBtn.labelcolor(panelText);
    cs.chordScaleBtn.setBorderWidth(1);
    cs.chordScaleBtn.setBorderColor(panelCtrlBorder);
    cs.chordScaleBtn.onToggle = [this](bool chordMode) {
        showScale = !chordMode;
        populateChordChoice();
        commitHarmony();
    };

    populateChordChoice();
    cs.chordChoice.color(HarmonyControls::kBg);
    cs.chordChoice.setBorderColor(panelCtrlBorder);
    cs.chordChoice.callback([](Fl_Widget*, void* d) {
        static_cast<PatternPanel*>(d)->chordChoicePicked();
    }, this);
}

void PatternPanel::initZoomChoice()
{
    for (const char* v : kZoomLabels)
        zoomChoice.add(v);
    zoomChoice.value(kZoomDefault);
    // Sitting first in the row, it would otherwise grab the window's initial
    // keyboard focus; drop it from focus navigation (still fully clickable).
    zoomChoice.clear_visible_focus();
    zoomChoice.color(panelBg);
    zoomChoice.labelcolor(panelText);
    zoomChoice.setBorderColor(panelCtrlBorder);
    zoomChoice.tooltip("Zoom");
    zoomChoice.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        int patId = self->selectedPatternId();
        if (patId != 0 && self->pattern)
            self->pattern->setPatternZoom(patId, self->selectedZoomPct());
        if (self->onZoomChanged) self->onZoomChanged(self->computeZoomFactor());
    }, this);
}

void PatternPanel::initTimeControls()
{
    auto& ts = timeControls.timeSigSec;
    auto& bs = timeControls.barsSec;
    auto& ds = timeControls.divSec;

    ts.timeSigLabel.box(FL_NO_BOX);
    ts.timeSigLabel.labelcolor(panelText);
    ts.timeSigLabel.align(FL_ALIGN_RIGHT | FL_ALIGN_INSIDE);

    ts.timeSigBtn.color(TimeControls::kBg);
    ts.timeSigBtn.labelcolor(panelText);
    ts.timeSigBtn.setBorderWidth(1);
    ts.timeSigBtn.setBorderColor(panelCtrlBorder);
    ts.timeSigBtn.tooltip("Time signature and bars");
    ts.timeSigBtn.callback([](Fl_Widget* w, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        const int patId = self->selectedPatternId();
        if (patId != 0 && self->onTimeSigClicked) self->onTimeSigClicked(patId, w->x(), w->y());
    }, this);

    bs.barsLabel.box(FL_NO_BOX);
    bs.barsLabel.labelcolor(panelText);
    bs.barsLabel.align(FL_ALIGN_RIGHT | FL_ALIGN_INSIDE);

    bs.barsInput.color(TimeControls::kBg);
    bs.barsInput.setBorderColor(panelCtrlBorder);
    bs.barsInput.textcolor(panelText);
    bs.barsInput.cursor_color(panelText);
    bs.barsInput.labelcolor(panelText);
    bs.barsInput.range(1, 64);
    bs.barsInput.step(1);
    bs.barsInput.value(2);
    bs.barsInput.when(FL_WHEN_RELEASE);
    bs.barsInput.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        auto& bs   = self->timeControls.barsSec;
        if (!self->pattern) return;
        const auto& tl = self->pattern->get();
        int sel = tl.selectedTrackIndex;
        if (sel < 0 || sel >= (int)tl.tracks.size()) return;
        int patId = tl.patternIdForSelectedLane();
        int bars = std::max(1, (int)bs.barsInput.value());
        for (const auto& p : tl.patterns) {
            if (p.id != patId) continue;
            self->pattern->setPatternLength(patId, (float)(bars * p.timeSigTop));
            break;
        }
    }, this);

    ds.divLabel.box(FL_NO_BOX);
    ds.divLabel.labelcolor(panelText);
    ds.divLabel.align(FL_ALIGN_RIGHT | FL_ALIGN_INSIDE);

    for (const char* v : {"1\\/1", "1\\/2", "1\\/3", "1\\/4", "1\\/5", "1\\/6", "1\\/7"})
        ds.divChoice.add(v);
    ds.divChoice.value(kDivisionsDefault);
    ds.divChoice.color(TimeControls::kBg);
    ds.divChoice.labelcolor(panelText);
    ds.divChoice.setBorderColor(panelCtrlBorder);
    ds.divChoice.tooltip("Subdivisions of the beat");
    ds.divChoice.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        int patId = self->selectedPatternId();
        if (patId != 0 && self->pattern)
            self->pattern->setPatternDivisions(patId, self->timeControls.divSec.divChoice.value());
        if (self->onSnapChanged)
            self->onSnapChanged(self->computeSnapBeats());
        if (self->onDivisionsChanged)
            self->onDivisionsChanged(self->computeDivisions());
    }, this);

    ds.snapBtn.type(FL_TOGGLE_BUTTON);
    ds.snapBtn.value(1);
    ds.snapBtn.color(kSnapActiveColor);
    ds.snapBtn.labelcolor(panelText);
    ds.snapBtn.setBorderWidth(1);
    ds.snapBtn.setBorderColor(panelCtrlBorder);
    ds.snapBtn.tooltip("Snap new notes and resized edges to the divisions");
    ds.snapBtn.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        auto& ds   = self->timeControls.divSec;
        bool on    = ds.snapBtn.value() != 0;
        ds.snapBtn.color(on ? kSnapActiveColor : TimeControls::kBg);
        ds.snapBtn.redraw();
        int patId = self->selectedPatternId();
        if (patId != 0 && self->pattern)
            self->pattern->setPatternSnapEnabled(patId, on);
        if (self->onSnapChanged)
            self->onSnapChanged(self->computeSnapBeats());
    }, this);
}

void PatternPanel::initOutChoice()
{
    outChoice.value(0);
    outChoice.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        if (!self->pattern || !self->instr_) return;
        const auto& tl = self->pattern->get();
        int sel = tl.selectedTrackIndex;
        if (sel < 0 || sel >= (int)tl.tracks.size()) return;
        int patId = tl.patternIdForSelectedLane();
        PatternType type = PatternType::HARMONY;
        for (const auto& p : tl.patterns)
            if (p.id == patId) { type = p.type; break; }
        // Build the filtered instrument list (same filtering as refreshOutChoice)
        std::vector<int> ids;
        for (const auto& i : tl.instruments)
            if (i.isDrum == (type == PatternType::DRUM)) ids.push_back(i.id);
        int idx = self->outChoice.value();
        int instrId = (idx >= 0 && idx < (int)ids.size()) ? ids[idx] : 0;
        self->instr_->setPatternInstrument(patId, instrId);
    }, this);
}

void PatternPanel::initRapidBtn()
{
    rapidBtn.type(FL_TOGGLE_BUTTON);
    rapidBtn.color(panelBg);
    rapidBtn.labelcolor(panelText);
    rapidBtn.setBorderWidth(1);
    rapidBtn.setBorderColor(panelCtrlBorder);
    rapidBtn.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        bool on = self->rapidBtn.value() != 0;
        self->rapidBtn.color(on ? kRapidActiveColor : panelBg);
        self->rapidBtn.redraw();
        if (self->onRapidChanged) self->onRapidChanged(on);
    }, this);
}

void PatternPanel::initRecordBtn()
{
    recordBtn.type(FL_TOGGLE_BUTTON);
    recordBtn.color(panelBg);
    recordBtn.labelcolor(panelText);
    recordBtn.setBorderWidth(1);
    recordBtn.setBorderColor(panelCtrlBorder);
    recordBtn.tooltip("Record: capture incoming MIDI into this pattern while the transport runs");
    recordBtn.hide();   // shown only for the pattern types that can record
    recordBtn.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        bool on = self->recordBtn.value() != 0;
        self->recordBtn.color(on ? kRecordActiveColor : panelBg);
        self->recordBtn.labelcolor(on ? FL_WHITE : panelText);
        self->recordBtn.redraw();
        if (self->onRecordChanged) self->onRecordChanged(on);
    }, this);
}

void PatternPanel::initGrowBtn()
{
    growBtn.type(FL_TOGGLE_BUTTON);
    growBtn.color(panelBg);
    growBtn.labelcolor(panelText);
    growBtn.setBorderWidth(1);
    growBtn.setBorderColor(panelCtrlBorder);
    growBtn.tooltip("Add a bar whenever recording reaches the end of the pattern, "
                    "instead of looping; empty bars are trimmed when the take ends");
    growBtn.hide();   // shown alongside Record, for the types that can record
    growBtn.callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<PatternPanel*>(d);
        bool on = self->growBtn.value() != 0;
        self->growBtn.color(on ? kGrowActiveColor : panelBg);
        self->growBtn.labelcolor(on ? FL_WHITE : panelText);
        self->growBtn.redraw();
        if (self->onGrowChanged) self->onGrowChanged(on);
    }, this);
}

void PatternPanel::showGrow(bool on)
{
    if ((growBtn.value() != 0) == on) return;
    growBtn.value(on ? 1 : 0);
    growBtn.color(on ? kGrowActiveColor : panelBg);
    growBtn.labelcolor(on ? FL_WHITE : panelText);
    growBtn.redraw();
}

void PatternPanel::showRecord(bool on)
{
    if ((recordBtn.value() != 0) == on) return;
    recordBtn.value(on ? 1 : 0);
    recordBtn.color(on ? kRecordActiveColor : panelBg);
    recordBtn.labelcolor(on ? FL_WHITE : panelText);
    recordBtn.redraw();
}

void PatternPanel::initInput()
{
    input.hide();
    input.box(FL_FLAT_BOX);
    input.color(0x37415100);
    input.textcolor(panelText);
    input.cursor_color(panelText);
    input.when(FL_WHEN_ENTER_KEY);
    input.callback([](Fl_Widget*, void* d) {
        static_cast<PatternPanel*>(d)->commitEdit();
    }, this);
    input.onUnfocus([this]() { commitEdit(); });
}

// Index of the first selectable entry. Item 0 is a submenu header whenever the
// first definition is nested, and a header carries no chordDefs index, so
// selection must skip past it.
static int firstChordItem(const Fl_Menu_& cc)
{
    for (int i = 0; i < cc.size(); ++i) {
        const Fl_Menu_Item& it = cc.menu()[i];
        if (it.label() && !(it.flags & FL_SUBMENU)) return i;
    }
    return 0;
}

void PatternPanel::populateChordChoice()
{
    auto& cc = harmonyControls.chordSec.chordChoice;
    cc.clear();
    for (int i = 0; i < numChordDefs; ++i) {
        if (chordDefs[i].isScale != showScale) continue;
        // A non-empty `submenu` nests the entry under that named submenu ("Sub/name");
        // otherwise it sits at top level. The chordDefs index rides along as the item's
        // user_data so the selection maps back regardless of the submenu structure.
        const char* sub = chordDefs[i].submenu;
        std::string path = (sub && *sub) ? std::string(sub) + "/" + chordDefs[i].name
                                         : chordDefs[i].name;
        cc.add(path.c_str(), 0, nullptr, (void*)(intptr_t)i);
    }
    // Tunings sit with the scales: each makes the rows every step of itself, the
    // way Chromatic does for 12-TET.
    if (showScale) {
        // A name read from a .scl file is escaped the way chordDefs names are.
        auto menuName = [](const std::string& n) {
            std::string out;
            for (char c : n) {
                if (c == '/') out += "\\/";
                else if (c == '&') out += "&&";
                else if (c == '\\') out += "\\\\";
                else out += c;
            }
            return out;
        };
        for (int i = 0; i < numBuiltinTunings; ++i) {
            const BuiltinTuning& b = builtinTunings[i];
            // A built-in sits in Microtonal unless it names a menu of its own.
            const std::string path = std::string(b.submenu ? b.submenu : "Microtonal") + "/";
            cc.add((path + b.name).c_str(), 0, nullptr, (void*)(kTuningItemBase + i));
        }
        const bool customIsScale = customTuning_.kind == Tuning::Kind::Scale;
        if (!customTuning_.isTwelveTet() && !customIsScale)
            cc.add(("Microtonal/" + menuName(customTuning_.name)).c_str(), 0, nullptr,
                   (void*)kCustomTuningItem);
        cc.add("Microtonal/Other EDO\u2026", 0, nullptr, (void*)kNewEdoItem);

        // The song's imported scales (Settings > Custom scales), then a scale this
        // pattern has that the song no longer lists.
        const auto& scales = pattern ? pattern->get().customScales : std::vector<Tuning>{};
        bool nameTaken = false;
        for (int i = 0; i < (int)scales.size(); ++i) {
            cc.add(("Custom/" + menuName(scales[i].name)).c_str(), 0, nullptr,
                   (void*)(kCustomScaleBase + i));
            nameTaken = nameTaken || scales[i].name == customTuning_.name;
        }
        if (customIsScale) {
            std::string name = menuName(customTuning_.name);
            if (nameTaken) name += " (this pattern's)";
            cc.add(("Custom/" + name).c_str(), 0, nullptr, (void*)kCustomTuningItem);
        }
        if (scales.empty() && !customIsScale)
            cc.add("Custom/None yet: Settings \u203a Custom scales", 0, nullptr,
                   (void*)kNoCustomScalesItem, FL_MENU_INACTIVE);
    }
    cc.styleItems();
    cc.value(firstChordItem(cc));
    lastChordItem_ = cc.value();
    cc.redraw();
}

// Select the menu item whose user_data is `data`; leaves the selection alone if
// there is none.
void PatternPanel::selectChordItem(intptr_t data)
{
    auto& cc = harmonyControls.chordSec.chordChoice;
    for (int i = 0; i < cc.size(); ++i) {
        const Fl_Menu_Item& it = cc.menu()[i];
        if (it.label() && !(it.flags & FL_SUBMENU) && (intptr_t)it.user_data() == data) {
            cc.value(i);
            lastChordItem_ = i;
            break;
        }
    }
}

// A pick from the chord/scale menu. The item that asks for more (another EDO) does
// so here; cancelling puts the menu back as it was.
void PatternPanel::chordChoicePicked()
{
    auto& cc = harmonyControls.chordSec.chordChoice;
    const Fl_Menu_Item* m = cc.mvalue();
    const intptr_t data = m ? (intptr_t)m->user_data() : 0;

    auto restore = [&]() { cc.value(lastChordItem_); cc.redraw(); };

    if (data == kNewEdoItem) {
        const char* in = fl_input("Equal divisions of the octave (1-127):", "12");
        const int n = in ? std::atoi(in) : 0;
        if (n < 1 || n > 127) { restore(); return; }
        customTuning_ = edoTuning(n);
        populateChordChoice();
        selectChordItem(kCustomTuningItem);
    } else {
        lastChordItem_ = cc.value();
    }
    commitHarmony();
}

void PatternPanel::setParams(int root, std::string_view chordHash, bool sharp,
                             const Tuning& tuning)
{
    useSharp = sharp;
    harmonyControls.keySec.sharpFlatBtn.set(sharp);
    updateRootChoiceLabels(root);

    int chord = chordIndexForHash(chordHash);
    // A tuned pattern is shown under Scale, where the tunings are.
    showScale = !tuning.isTwelveTet() || chordDefs[chord].isScale;
    harmonyControls.chordSec.chordScaleBtn.set(!showScale);
    const int builtin = builtinTuningIndex(tuning);
    // One of the song's imported scales, if the pattern's tuning is one of them.
    int songScale = -1;
    if (pattern && !tuning.isTwelveTet() && builtin < 0) {
        const auto& scales = pattern->get().customScales;
        for (int i = 0; i < (int)scales.size() && songScale < 0; ++i)
            if (sameScale(scales[i], tuning)) songScale = i;
    }
    if (!tuning.isTwelveTet() && builtin < 0 && songScale < 0) customTuning_ = tuning;
    populateChordChoice();
    // Select the menu item whose user_data carries this chordDefs index, or the
    // pattern's tuning.
    if (tuning.isTwelveTet())  selectChordItem(chord);
    else if (builtin >= 0)     selectChordItem(kTuningItemBase + builtin);
    else if (songScale >= 0)   selectChordItem(kCustomScaleBase + songScale);
    else                       selectChordItem(kCustomTuningItem);
    // An octave-repeating tuning has no octave of its own, so the choice keeps
    // the last one picked, ready for the next tuning that needs one.
    if (!tuningRepeatsAtOctave(tuning))
        harmonyControls.keySec.octaveChoice.value(tuningBaseOctave(tuning) - kMinBaseOctave);
    refreshOctaveChoice(tuning);
    redraw();
}

void PatternPanel::refreshOctaveChoice(const Tuning& t)
{
    if (harmonyControls.showOctave(!t.isTwelveTet() && !tuningRepeatsAtOctave(t)))
        relayout();
}

void PatternPanel::setInstruments(ObservableInstrument* instr)
{
    swapObserver(instr_, instr, this);
    refreshOutChoice();
}

void PatternPanel::refreshOutChoice()
{
    if (!pattern || !instr_) { outChoice.value(0); return; }
    const auto& tl = pattern->get();
    int sel = tl.selectedTrackIndex;
    if (sel < 0 || sel >= (int)tl.tracks.size()) { outChoice.value(0); return; }
    int patId = tl.patternIdForSelectedLane();

    PatternType type        = PatternType::HARMONY;
    int         currentId   = 0;
    for (const auto& p : tl.patterns) {
        if (p.id != patId) continue;
        type      = p.type;
        currentId = p.instrumentId;
        break;
    }

    // Build the filtered instrument list (only same type as pattern)
    bool isDrum = (type == PatternType::DRUM);
    std::vector<int>         ids;
    std::vector<std::string> names;
    for (const auto& i : tl.instruments) {
        if (i.isDrum != isDrum) continue;
        ids.push_back(i.id);
        names.push_back(i.name);
    }

    outChoice.clear();
    for (const auto& n : names) outChoice.add(n.c_str());

    for (int i = 0; i < (int)ids.size(); i++) {
        if (ids[i] == currentId) {
            outChoice.value(i);
            outChoice.redraw();
            return;
        }
    }

    // Current instrument not in the type-filtered list (unset, removed, or the
    // wrong type). Fall back to the track's own instrument, never an arbitrary
    // first entry — that silently re-routed patterns to another instrument.
    const int trackInstr = tl.tracks[sel].instrumentId;
    for (int i = 0; i < (int)ids.size(); i++) {
        if (ids[i] == trackInstr) {
            outChoice.value(i);
            outChoice.redraw();
            if (currentId != trackInstr)
                instr_->setPatternInstrument(patId, trackInstr);
            return;
        }
    }

    // No suitable instrument: show no selection and leave the pattern alone.
    outChoice.value(-1);
    outChoice.redraw();
}

void PatternPanel::refreshBars()
{
    auto& bi = timeControls.barsSec.barsInput;
    if (!pattern) { bi.value(2); return; }
    const auto& tl = pattern->get();
    int sel = tl.selectedTrackIndex;
    if (sel < 0 || sel >= (int)tl.tracks.size()) { bi.value(2); return; }
    int patId = tl.patternIdForSelectedLane();
    for (const auto& p : tl.patterns) {
        if (p.id != patId) continue;
        bi.value(std::max(1, (int)std::round(p.lengthBeats / (float)p.timeSigTop)));
        bi.redraw();
        return;
    }
}

void PatternPanel::refreshTimeSig()
{
    auto& btn = timeControls.timeSigSec.timeSigBtn;
    const int patId = selectedPatternId();
    if (patId != 0) {
        for (const auto& p : pattern->get().patterns) {
            if (p.id != patId) continue;
            btn.set(p.timeSigTop, p.timeSigBottom, p.beat);
            return;
        }
    }
    const auto def = timeSettings::denomBeatAt(timeSettings::denomBeatDefaultIndex);
    btn.set(timeSettings::numeratorDefault, def.denominator, def.beat);
}

void PatternPanel::commitHarmony()
{
    int patId = selectedPatternId();
    if (patId != 0 && pattern) {
        Tuning newTuning = tuning();
        refreshOctaveChoice(newTuning);
        pattern->changePatternHarmony(patId, rootPitch(), chordHash(), useSharp, std::move(newTuning));
    }
    if (onParamsChanged) onParamsChanged();
}

void PatternPanel::refreshHarmony()
{
    if (!pattern) return;
    int patId = selectedPatternId();
    for (const auto& p : pattern->get().patterns) {
        if (p.id != patId) continue;
        setParams(p.rootPitch, p.chordHash, p.useSharp, p.tuning);
        return;
    }
}

void PatternPanel::setRootTrigger(int instrId)
{
    rootTriggerId_ = instrId;
    refreshRootTooltip();
}

void PatternPanel::refreshRootTooltip()
{
    std::string tip = "Base note";
    if (pattern && rootTriggerId_ >= 0)
        for (const auto& in : pattern->get().instruments)
            if (in.id == rootTriggerId_) { tip += "\nMIDI: set by " + in.name; break; }
    tip += "\nRight-click to set it from an instrument";
    harmonyControls.keySec.rootChoice.copy_tooltip(tip.c_str());
}

void PatternPanel::setRootFromMidi(int midiNote)
{
    const int patId = selectedPatternId();
    if (luvieDebug())
        fprintf(stderr, "[luvie] root trigger: note %d -> pattern %d\n", midiNote, patId);
    if (patId == 0 || !pattern) return;
    for (const auto& p : pattern->get().patterns) {
        if (p.id != patId) continue;
        if (p.type != PatternType::HARMONY) {
            if (luvieDebug()) fprintf(stderr, "[luvie] root trigger: pattern %d is not Harmony\n", patId);
            return;
        }
        // The choice lists A first, so A (MIDI 69, or 9 mod 12) is index 0.
        const int root = (midiNote + 3) % 12;
        if (p.rootPitch == root) return;   // repeating the key is not an edit
        auto& rc = harmonyControls.keySec.rootChoice;
        rc.value(root);
        rc.redraw();
        commitHarmony();
        return;
    }
}

void PatternPanel::refreshDivisions()
{
    if (!pattern) return;
    int patId = selectedPatternId();
    auto& ds  = timeControls.divSec;
    for (const auto& p : pattern->get().patterns) {
        if (p.id != patId) continue;
        ds.divChoice.value(p.divisions);
        ds.snapBtn.value(p.snapEnabled ? 1 : 0);
        ds.snapBtn.color(p.snapEnabled ? kSnapActiveColor : TimeControls::kBg);
        ds.divChoice.redraw();
        ds.snapBtn.redraw();
        return;
    }
}

void PatternPanel::refreshZoom()
{
    if (!pattern) return;
    int patId = selectedPatternId();
    for (const auto& p : pattern->get().patterns) {
        if (p.id != patId) continue;
        zoomChoice.value(zoomIndexForPct(p.zoomPct));
        zoomChoice.redraw();
        return;
    }
}

void PatternPanel::updateRootChoiceLabels(int idx)
{
    auto& rc = harmonyControls.keySec.rootChoice;
    rc.clear();
    if (useSharp)
        for (const char* n : {"A","A#","B","C","C#","D","D#","E","F","F#","G","G#"})
            rc.add(n);
    else
        for (const char* n : {"A","Bb","B","C","Db","D","Eb","E","F","Gb","G","Ab"})
            rc.add(n);
    rc.styleItems();
    rc.value(idx);
    rc.redraw();
}

PatternPanel::~PatternPanel()
{
    swapObserver(pattern, nullptr, this);
}

void PatternPanel::setPattern(ObservablePattern* tl)
{
    swapObserver(pattern, tl, this);
    onTimelineChanged();
}

void PatternPanel::configureHarmonyRow()
{
    harmonyControls.show();
    rapidBtn.show();
    // The harmony editor cannot record, so the toggles go away. Only hidden: the
    // arm states belong to other patterns, which keep them.
    recordBtn.hide();
    growBtn.hide();
    zoomChoice.activate();
    canFold = true;
    relayout();
}

void PatternPanel::configureDrumRow()
{
    harmonyControls.hide();
    if (rapidBtn.value()) {
        rapidBtn.value(0);
        rapidBtn.color(panelBg);
        if (onRapidChanged) onRapidChanged(false);
    }
    rapidBtn.hide();
    growBtn.show();
    recordBtn.show();
    zoomChoice.activate();
    canFold = false;
    relayout();
}

void PatternPanel::configurePianorollRow()
{
    harmonyControls.hide();
    if (rapidBtn.value()) {
        rapidBtn.value(0);
        rapidBtn.color(panelBg);
        if (onRapidChanged) onRapidChanged(false);
    }
    rapidBtn.hide();
    growBtn.show();
    recordBtn.show();
    zoomChoice.activate();
    canFold = false;
    relayout();
}

void PatternPanel::onTimelineChanged()
{
    if (!pattern) return;
    const auto& tl  = pattern->get();
    int sel = tl.selectedTrackIndex;
    if (sel >= 0 && sel < (int)tl.tracks.size()) {
        const auto& selTrack = tl.tracks[sel];
        int patId = tl.patternIdForSelectedLane();
        PatternType type = PatternType::HARMONY;
        std::string pName;
        for (const auto& p : tl.patterns)
            if (p.id == patId) { type = p.type; pName = p.name; break; }
        patternName.copy_label(pName.c_str());
        switch (type) {
        case PatternType::DRUM:      configureDrumRow();      break;
        case PatternType::PIANOROLL: configurePianorollRow(); break;
        default:                     configureHarmonyRow();  break;
        }
    } else {
        patternName.copy_label("");
        configureHarmonyRow();
    }
    refreshOutChoice();
    refreshTimeSig();
    refreshBars();
    refreshHarmony();
    refreshRootTooltip();   // the trigger instrument may have been renamed
    refreshDivisions();
    refreshZoom();
    // Push the freshly-loaded pattern's harmony/divisions/zoom to the editors so
    // switching patterns reinterprets pitches, snapping and zoom for the newly
    // selected pattern.
    if (onParamsChanged)      onParamsChanged();
    if (onSnapChanged)        onSnapChanged(computeSnapBeats());
    if (onDivisionsChanged)   onDivisionsChanged(computeDivisions());
    if (onZoomChanged)        onZoomChanged(computeZoomFactor());
    redraw();
}

void PatternPanel::startEdit()
{
    if (!pattern) return;
    const auto& tl  = pattern->get();
    int sel = tl.selectedTrackIndex;
    if (sel < 0 || sel >= (int)tl.tracks.size()) return;

    // Edit the pattern currently shown (the selected lane), not always lane 0 —
    // this must match the id used to display the name in onTimelineChanged().
    int patId = tl.patternIdForSelectedLane();
    if (patId <= 0) return;
    editingPatId = patId;
    originalLabel.clear();
    for (const auto& p : tl.patterns)
        if (p.id == patId) { originalLabel = p.name; break; }
    input.resize(patternName.x(), patternName.y(), patternName.w(), patternName.h());
    input.value(originalLabel.c_str());
    input.textcolor(panelText);
    input.show();
    input.take_focus();
    input.position(input.size(), 0);  // select all
    input.onChange([this]() { checkDuplicate(); });
    InlineEditDispatch::install(this, [this]() { commitEdit(); });
    redraw();
}

void PatternPanel::checkDuplicate()
{
    bool dup = pattern && editingPatId >= 0 &&
               pattern->song()->patternNameCollides(editingPatId, input.value());
    input.textcolor(dup ? FL_RED : panelText);
    input.redraw();
}

void PatternPanel::commitEdit()
{
    if (editingPatId < 0) return;
    int id       = editingPatId;
    editingPatId = -1;
    InlineEditDispatch::uninstall();
    std::string newLabel = input.value();
    input.hide();
    if (pattern)
        pattern->song()->setPatternName(id, newLabel);
    redraw();
}

void PatternPanel::cancelEdit()
{
    if (editingPatId < 0) return;
    editingPatId = -1;
    InlineEditDispatch::uninstall();
    input.hide();
    redraw();
}

int PatternPanel::handle(int event)
{
    if (Fl_Group::handle(event)) return 1;

    if (event == FL_PUSH && Fl::event_button() == FL_LEFT_MOUSE) {
        int ex = Fl::event_x(), ey = Fl::event_y();
        bool onName = ex >= patternName.x() && ex < patternName.x() + patternName.w()
                   && ey >= patternName.y() && ey < patternName.y() + patternName.h();
        if (onName && Fl::event_clicks() == 1) {
            startEdit();
            return 1;
        }
    }

    if (event == FL_KEYDOWN && Fl::event_key() == FL_Escape && editingPatId >= 0) {
        cancelEdit();
        return 1;
    }

    return 0;
}
