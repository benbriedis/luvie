// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef PATTERN_PANEL_HPP
#define PATTERN_PANEL_HPP

#include "observablePattern.hpp"
#include "inlineInput.hpp"
#include "controlBar.hpp"
#include <FL/Fl_Group.H>
#include <FL/Fl_Box.H>
#include <FL/Fl_Flex.H>
#include <FL/Fl_Value_Input.H>
#include <FL/Fl_Widget.H>
#include <FL/Fl.H>
#include <FL/fl_draw.H>
#include "modernButton.hpp"
#include "toggleButton.hpp"
#include "modernChoice.hpp"
#include "modern/accidentalChoice.hpp"
#include "modern/denomBeatChoice.hpp"
#include "modern/sharpFlatButton.hpp"
#include "modern/recordButton.hpp"
#include "modern/svgGlyph.hpp"
#include "modern/modernValueInput.hpp"
#include "panelStyle.hpp"
#include "chords.hpp"
#include "tuning.hpp"
#include "tuningMenu.hpp"
#include "settingsButton.hpp"   // kGearSvg
#include <string>
#include <string_view>
#include <cstdint>
#include <vector>

// ---------------------------------------------------------------------------
// Control-row section structs
// Each inherits Fl_Flex and handles its own begin/end in its constructor so
// that member-initialisation order in PatternPanel naturally places them
// inside the outer controlRow flex group.
// ---------------------------------------------------------------------------

struct KeySection : Fl_Flex {
    static constexpr int kGap     = 3;
    static constexpr int kLabelW  = 40;
    static constexpr int kBtnW    = 26;
    static constexpr int kChoiceW = 52;
    static constexpr int kOctaveW = 40;
    static constexpr int kWidth   = kLabelW + kGap + kBtnW + kGap + kChoiceW;
    Fl_Box           baseLabel;
    SharpFlatButton  sharpFlatBtn;
    AccidentalChoice rootChoice;
    // The root's octave, for a tuning that does not repeat at the octave (where it
    // moves every pitch); hidden for any other, where it would change nothing.
    ModernChoice     octaveChoice;
    KeySection(int x, int y, int h);
    // kWidth, plus the octave choice when it is shown.
    int width() const { return kWidth + (octaveChoice.visible() ? kGap + kOctaveW : 0); }
};

struct ChordSection : Fl_Flex {
    static constexpr int kGap     = 3;
    static constexpr int kLabelW  = 55;
    static constexpr int kChoiceW = 98;
    static constexpr int kWidth   = kLabelW + kGap + kChoiceW;
    ToggleButton     chordScaleBtn;   // toggles the choice between chords and scales
    AccidentalChoice chordChoice;     // names carry accidentals: "7(b9)", "maj7(#11)"
    ChordSection(int x, int y, int h);
};

// The pattern's time signature, shown read-only ("7/8", with the dotted-beat
// glyph where there is one). Clicking it opens the time signature popup, which
// edits the signature and the bar count together (PatternTimeSigPopup).
class TimeSigButton : public ModernButton {
    int top_      = timeSettings::numeratorDefault;
    int denomIdx_ = timeSettings::denomBeatDefaultIndex;

protected:
    void drawContent(int X, int Y, int W, int H, Fl_Color) override {
        char num[8];
        std::snprintf(num, sizeof num, "%d/", top_);
        fl_font(labelfont(), labelsize());
        const int numW = (int)fl_width(num);
        const int denW = denomBeatLabel::contentWidth(denomIdx_, labelfont(), labelsize());
        const int x0   = X + std::max(0, (W - numW - denW) / 2);
        fl_color(labelcolor());
        fl_draw(num, x0, Y, numW, H, FL_ALIGN_LEFT | FL_ALIGN_CENTER);
        denomBeatLabel::drawOption(denomIdx_, x0 + numW, Y, H, labelcolor(),
                                   labelfont(), labelsize());
    }

public:
    TimeSigButton(int x, int y, int w, int h) : ModernButton(x, y, w, h) {
        denomBeatLabel::ensureRegistered();
    }
    void set(int top, int bottom, timeSettings::BeatUnit beat) {
        top_      = top;
        denomIdx_ = timeSettings::denomBeatIndex(bottom, beat);
        redraw();
    }
};

struct PatternSigSection : Fl_Flex {
    static constexpr int kGap    = 3;
    static constexpr int kLabelW = 28;
    static constexpr int kBtnW   = 64;   // "12/" plus the widest dotted denominator
    static constexpr int kWidth  = kLabelW + kGap + kBtnW;
    Fl_Box        timeSigLabel;
    TimeSigButton timeSigBtn;
    PatternSigSection(int x, int y, int h);
};

struct BarsSection : Fl_Flex {
    static constexpr int kGap    = 3;
    static constexpr int kLabelW = 36;
    static constexpr int kInputW = 26;
    static constexpr int kWidth  = kLabelW + kGap + kInputW;
    Fl_Box           barsLabel;
    ModernValueInput barsInput;
    BarsSection(int x, int y, int h);
};

// The small gear that opens a pianoroll pattern's settings (PianorollSettingsPopup).
// Lit, like a toggle that is on, while they are not the default.
class GearButton : public Fl_Widget {
    bool     hovered = false, lit = false;
    Fl_Color bg, litBg;

    void draw() override {
        const Fl_Color c = lit ? litBg : bg;
        fl_color(hovered ? fl_color_average(c, FL_WHITE, 0.8f) : c);
        fl_rectf(x(), y(), w(), h());
        fl_color(panelCtrlBorder);
        fl_rect(x(), y(), w(), h());
        svgGlyph::draw(kGearSvg, x() + w() / 2, y() + h() / 2, panelText,
                       (std::min(w(), h()) - 8) & ~1);
    }

    int handle(int event) override {
        switch (event) {
        case FL_ENTER: hovered = true;  redraw(); return 1;
        case FL_LEAVE: hovered = false; redraw(); return 1;
        case FL_HIDE:  hovered = false; break;
        case FL_PUSH:  return 1;
        case FL_RELEASE:
            if (Fl::event_inside(this)) do_callback();
            return 1;
        default: break;
        }
        return Fl_Widget::handle(event);
    }

public:
    GearButton(int x, int y, int w, int h) : Fl_Widget(x, y, w, h), bg(panelBg), litBg(panelBg) {}
    void setColours(Fl_Color normal, Fl_Color on) { bg = normal; litBg = on; }
    void setLit(bool on) { if (on != lit) { lit = on; redraw(); } }
};

// Beat subdivisions: the beat (one time-signature denominator unit) is split
// into 1, 2 or 3 parts. The Snap toggle decides whether edits quantise to them.
struct DivisionsSection : Fl_Flex {
    static constexpr int kGap     = 3;
    static constexpr int kLabelW  = 24;
    static constexpr int kChoiceW = 62;
    static constexpr int kBtnW    = 44;
    static constexpr int kGearW   = 26;
    static constexpr int kWidth   = kLabelW + kGap + kChoiceW + kGap + kBtnW;
    Fl_Box       divLabel;
    ModernChoice divChoice;
    ModernButton snapBtn;
    GearButton   gearBtn;    // pianoroll only; hidden for the others
    DivisionsSection(int x, int y, int h);
    // kWidth, plus the gear when it is shown.
    int width() const { return kWidth + (gearBtn.visible() ? kGap + kGearW : 0); }
};

struct HarmonyControls : Fl_Flex {
    static constexpr int      kGap    = 3;
    static constexpr int      kMargin = 4;
    static constexpr int      kCtrlH  = 24;
    static constexpr int      kWidth  = kMargin + KeySection::kWidth + kGap + ChordSection::kWidth + kMargin;
    static constexpr Fl_Color kBg     = 0x7659B500;
    KeySection   keySec;
    ChordSection chordSec;
    HarmonyControls(int x, int y, int h);
    // kWidth, plus whatever the key section has grown by.
    int width() const { return kWidth - KeySection::kWidth + keySec.width(); }
    // Show or hide the key section's octave choice, resizing to fit. True if that
    // changed anything, in which case the panel needs laying out again.
    bool showOctave(bool show);
    void draw() override;
    void resize(int x, int y, int w, int h) override;
};

struct TimeControls : Fl_Flex {
    static constexpr int      kGap    = 3;
    static constexpr int      kMargin = 4;
    static constexpr int      kCtrlH  = 24;
    static constexpr int      kWidth  = kMargin + PatternSigSection::kWidth + kGap + BarsSection::kWidth + kGap + DivisionsSection::kWidth + kMargin;
    static constexpr Fl_Color kBg     = 0x894B9400;
    PatternSigSection timeSigSec;
    BarsSection      barsSec;
    DivisionsSection divSec;
    TimeControls(int x, int y, int h);
    int  width() const { return kWidth - DivisionsSection::kWidth + divSec.width(); }
    void showGear(bool show);   // the panel needs laying out again after
    void draw() override;
    void resize(int x, int y, int w, int h) override;
};

// ---------------------------------------------------------------------------

// The crosshair is src/icons/recentre.svg, minus the XML declaration. Re-copy it
// after editing the file: this constant is what gets compiled in.
inline const char* kRecentreSvg =
	R"SVG(<svg xmlns="http://www.w3.org/2000/svg" version="1.1" viewBox="0 0 21 21"><circle fill="none" stroke="currentColor" stroke-width="1.25" cx="10.5" cy="10.5" r="6"/><circle fill="currentColor" cx="10.5" cy="10.5" r="1.25"/><path fill="none" stroke="currentColor" stroke-width="1.25" stroke-linecap="round" d="M10.5 0.75 L10.5 4 M10.5 17 L10.5 20.25 M0.75 10.5 L4 10.5 M17 10.5 L20.25 10.5"/></svg>)SVG";

class RecenterButton : public Fl_Widget {
    bool hovered = false;

    void draw() override {
        Fl_Color bg = hovered ? panelBgHover : panelBg;
        fl_color(bg);
        fl_rectf(x(), y(), w(), h());
        fl_color(panelCtrlBorder);
        fl_rect(x(), y(), w(), h());
        // 21px in the stock 24px-tall button. Kept odd: the crosshair's lines
        // run down the middle of a pixel column and row.
        const int size = (std::min(w(), h()) - 3) | 1;
        svgGlyph::draw(kRecentreSvg, x() + w() / 2, y() + h() / 2, 0x94A3B800, size);
    }

    int handle(int event) override {
        switch (event) {
        case FL_ENTER: hovered = true;  redraw(); return 1;
        case FL_LEAVE: hovered = false; redraw(); return 1;
        case FL_PUSH:    return 1;
        case FL_RELEASE:
            if (Fl::event_inside(this)) do_callback();
            return 1;
        default: return Fl_Widget::handle(event);
        }
    }

public:
    RecenterButton(int x, int y, int w, int h) : Fl_Widget(x, y, w, h) {}
};

class ObservableInstrument;

class PatternPanel : public ControlBar, public ITimelineObserver {

    ObservablePattern*   pattern = nullptr;
    ObservableInstrument* instr_ = nullptr;
    int                 editingPatId = -1;
    std::string         originalLabel;
    bool                useSharp      = true;
    bool                showScale     = false;  // Chord/Scale toggle state
    // The pattern's tuning when it is not a built-in (a custom EDO or an imported
    // .scl), so the scale menu can offer it back. 12-TET when there is none.
    Tuning              customTuning_;
    int                 lastChordItem_ = 0;     // menu item before the current pick
    // Only the harmony bar folds; the drum and pianoroll bars carry less and
    // stay on one row whatever the width.
    bool                canFold       = true;
    // The instrument whose notes set the base note, or -1. Shown in the base note's
    // tooltip; the routing itself is the owner's.
    int                 rootTriggerId_ = -1;

    InlineInput     input;           // direct child of PatternPanel for overlay
    RecenterButton  recentreBtn;
    ModernChoice    zoomChoice;      // sits just after recentreBtn; tooltip-only (no label)
    Fl_Box          patternName;
    ModernChoice    outChoice;
    HarmonyControls harmonyControls;
    TimeControls    timeControls;
    ModernButton    rapidBtn;
    // Flexible bars, immediately left of Record. Off, a take records into a pattern
    // of the length it already has; on, the pattern gains bars as the take runs.
    // Both toggles show the state of the pattern on screen: each pattern is armed on
    // its own and stays armed while others are shown (see PatternRecorders). Session
    // state only — deliberately not stored in the project.
    ModernButton    growBtn;
    // Record arm, on the right of the bar. Pianoroll and drum only — the harmony
    // editor cannot record, so it hides this like it does Rapid.
    RecordButton    recordBtn;

    float computeSnapBeats() const;
    int   computeDivisions() const;
    float computeZoomFactor() const;
    int   selectedZoomPct() const;

    std::vector<PanelRow> buildLayout(int availW) override;
    void                  afterLayout() override;

    void initControls();
    void initPatternName();
    void initHarmonyControls();
    void initZoomChoice();
    void initTimeControls();
    void initGearBtn();
    void initOutChoice();
    void initRapidBtn();
    void initRecordBtn();
    void initGrowBtn();
    // Sets a toggle and its colours without firing its callback.
    void showRecord(bool on);
    void showGrow(bool on);
    void initInput();

    void configureHarmonyRow();
    void configureDrumRow();
    void configurePianorollRow();

    void startEdit();
    void cancelEdit();
    void checkDuplicate();
    void updateRootChoiceLabels(int preserveIndex);
    void populateChordChoice();
    void selectChordItem(intptr_t data);
    void chordChoicePicked();
    void refreshOutChoice();
    void refreshTimeSig();
    void refreshBars();
    void refreshHarmony();
    void refreshOctaveChoice(const Tuning& t);   // shown only where it moves pitches
    void refreshRootTooltip();
    void refreshDivisions();
    void refreshGear();
    void refreshZoom();
    void commitHarmony();
    int  selectedPatternId() const;

    int  handle(int event) override;

public:
    PatternPanel(int x, int y, int w, int h);
    ~PatternPanel();

    std::function<void()>      onParamsChanged;
    std::function<void()>      onFocus;
    std::function<void(float)> onSnapChanged;
    std::function<void(int)>   onDivisionsChanged;
    std::function<void(float)> onZoomChanged;
    std::function<void(bool)>  onRapidChanged;
    // Record arm/disarm from the toggle, for the pattern on screen.
    std::function<void(bool)>  onRecordChanged;
    // Flexible bars on/off from the toggle, likewise.
    std::function<void(bool)>  onGrowChanged;
    // Right-click on the base note, at window coordinates: the owner opens the
    // menu that picks the base note's MIDI trigger instrument.
    std::function<void(int wx, int wy)> onRootContextMenu;
    // The time signature of pattern patId was clicked; (wx, wy) is the button's
    // top-left in window coordinates. The owner opens PatternTimeSigPopup.
    std::function<void(int patId, int wx, int wy)> onTimeSigClicked;
    // The gear beside Snap was clicked for pianoroll pattern patId; coordinates as
    // above. The owner opens PianorollSettingsPopup.
    std::function<void(int patId, int wx, int wy)> onPianorollSettings;

    // The instrument whose notes set the base note, or -1 for none.
    void setRootTrigger(int instrId);
    // A note from that instrument: the selected pattern, if it is a harmony
    // pattern, takes its pitch class as the base note. The octave is dropped — the
    // base note has none.
    void setRootFromMidi(int midiNote);

    void commitEdit();

    int  rootPitch() const { return harmonyControls.keySec.rootChoice.value(); }
    // The scale menu's items carry a chordDefs index, or for a tuning one of
    // tuningMenu's.
    std::string chordHash() const {
        const Fl_Menu_Item* m = harmonyControls.chordSec.chordChoice.mvalue();
        intptr_t idx = m ? (intptr_t)m->user_data() : 0;
        // A tuned pattern keeps Chromatic as its scale, so going back to 12-TET
        // finds its notes on the same steps.
        if (idx >= tuningMenu::kBuiltinBase) return chordDefForHash("chrom1").hash;
        return chordDefs[idx].hash;
    }
    // The tuning the scale menu has picked, in the octave the octave choice has;
    // 12-TET for a chord or a 12-TET scale.
    Tuning tuning() const {
        const Fl_Menu_Item* m = harmonyControls.chordSec.chordChoice.mvalue();
        intptr_t idx = m ? (intptr_t)m->user_data() : 0;
        Tuning t = tuningMenu::tuningFor(
            idx, pattern ? pattern->get().customScales : std::vector<Tuning>{}, customTuning_);
        t.baseOctave = tuningRepeatsAtOctave(t) ? 4 : baseOctave();
        return t;
    }
    // The octave choice's octave, in scientific pitch notation (A4 is 440 Hz).
    int baseOctave() const { return kMinBaseOctave + harmonyControls.keySec.octaveChoice.value(); }
    bool isSharp()   const { return useSharp; }

    // Show the arm states of the pattern on screen. The owner keeps them, per
    // pattern, and calls this whenever the pattern shown or its states change.
    void showArmState(bool record, bool grow) { showRecord(record); showGrow(grow); }

    void setParams(int root, std::string_view chordHash, bool sharp, const Tuning& tuning = {});
    void setInstruments(ObservableInstrument* instr);

    void setPattern(ObservablePattern* tl);
    void onTimelineChanged() override;
};

#endif
