// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "customTuningsOverlay.hpp"
#include "gridScrollPane.hpp"
#include "modernButton.hpp"
#include "modernValueInput.hpp"
#include "observableSong.hpp"
#include "patternEditors/keyMap.hpp"
#include "patternEditors/tuning.hpp"
#include <FL/Fl_Native_File_Chooser.H>
#include <FL/fl_ask.H>
#include <FL/fl_draw.H>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

constexpr int pad      = 16;
constexpr int introH   = 40;
constexpr int buttonW  = 130;
constexpr int buttonH  = 28;
// Within a section: its introduction, its import button, then its list.
constexpr int buttonDy = introH + 4;
constexpr int listDy   = buttonDy + buttonH + 20;   // column headings
constexpr int rowH     = 26;
constexpr int sectionGap = 28;
constexpr int concertY = OverlayWindow::headerH + 12;
constexpr int concertLabelW = 126;   // "Concert pitch: A4 ="
constexpr int concertInputW = 64;
constexpr int concertInputH = 24;
constexpr int concertH = introH + 4 + concertInputH;
constexpr int scalesY  = concertY + concertH + sectionGap;
constexpr int col1W    = 100;    // Steps / Keys
constexpr int col2W    = 150;    // Repeats at / Tuned from
constexpr int removeSz = 22;
constexpr Fl_Color removeCol = 0xDC262600;

// A section's height, with n rows (a line saying so when there are none).
int sectionH(int n) { return listDy + (std::max(n, 1) + 1) * rowH; }

// The scale's period, in cents, as the list shows it: the octave as "octave".
std::string periodText(const Tuning& t)
{
    const double p = tuningToneCents(t, tuningGroupSteps(t));
    if (std::fabs(p - 1200.0) < 0.01) return "octave";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f\xc2\xa2", p);
    return buf;
}

// The keys a map repeats over: none when it just runs key by key.
std::string keysText(const KeyMap& m)
{
    return m.degrees.empty() ? "every key" : std::to_string(m.degrees.size());
}

std::string referenceText(const KeyMap& m)
{
    char buf[48];
    std::snprintf(buf, sizeof buf, "key %d = %.6g Hz", m.refKey, m.refFreq);
    return buf;
}

} // namespace

CustomTuningsOverlay::CustomTuningsOverlay(int x, int y, int w, int h, ObservableSong* song)
    : OverlayWindow(x, y, w, h, "Custom tunings"), song_(song)
{
    begin();
    auto button = [this](const char* label) {
        auto* b = new ModernButton(pad, 0, buttonW, buttonH, label);
        b->labelsize(12);
        b->setBorderWidth(1);
        return b;
    };
    concertInput_ = new ModernValueInput(pad + concertLabelW, 0, concertInputW, concertInputH);
    concertInput_->range(kMinConcertPitch, kMaxConcertPitch);
    concertInput_->step(1, 10);
    concertInput_->textsize(12);
    concertInput_->tooltip("Type a frequency, or drag");
    // One edit when a drag ends or a typed number is finished, not one per step.
    concertInput_->when(FL_WHEN_RELEASE | FL_WHEN_ENTER_KEY);
    concertInput_->callback([](Fl_Widget*, void* d) {
        auto* self = static_cast<CustomTuningsOverlay*>(d);
        self->song_->setConcertPitch(self->concertInput_->value());
    }, this);
    importScaleBtn_ = button("Import .scl\u2026");
    importScaleBtn_->callback([](Fl_Widget*, void* d) {
        static_cast<CustomTuningsOverlay*>(d)->importScales();
    }, this);
    importMapBtn_ = button("Import .kbm\u2026");
    importMapBtn_->callback([](Fl_Widget*, void* d) {
        static_cast<CustomTuningsOverlay*>(d)->importMaps();
    }, this);
    onTheme([this] {
        concertInput_->color(inputBgCol());
        concertInput_->textcolor(textCol());
        concertInput_->cursor_color(textCol());
        concertInput_->setBorderColor(borderCol());
        for (auto* b : {importScaleBtn_, importMapBtn_}) {
            b->labelcolor(textCol());
            b->color(buttonBgCol());
            b->setBorderColor(borderCol());
        }
        for (auto* list : {&removeScaleBtns_, &removeMapBtns_})
            for (auto* b : *list) b->color(bgCol());
    });
    end();
    concertInput_->value(song_->get().concertPitch);
    song_->addObserver(this);
    rebuildRows();
    hide();
}

CustomTuningsOverlay::~CustomTuningsOverlay()
{
    song_->removeObserver(this);
}

int CustomTuningsOverlay::numScales() const { return (int)song_->get().customScales.size(); }
int CustomTuningsOverlay::numMaps()   const { return (int)song_->get().customKeyMaps.size(); }
int CustomTuningsOverlay::mapsY()     const { return scalesY + sectionH(numScales()) + sectionGap; }

void CustomTuningsOverlay::onTimelineChanged()
{
    if (concertInput_->value() != song_->get().concertPitch)
        concertInput_->value(song_->get().concertPitch);
    // Most song edits leave the lists alone; only a change in their number moves
    // the buttons. A rename (undo of an import that renamed) just redraws.
    if ((int)removeScaleBtns_.size() != numScales() || (int)removeMapBtns_.size() != numMaps())
        rebuildRows();
    else if (visible()) redraw();
}

void CustomTuningsOverlay::importFiles(const char* title, const char* filter, const Loader& load)
{
    Fl_Native_File_Chooser fc;
    fc.title(title);
    fc.type(Fl_Native_File_Chooser::BROWSE_MULTI_FILE);
    fc.filter(filter);
    if (fc.show() != 0) return;
    std::string skipped;
    for (int i = 0; i < fc.count(); ++i) {
        const std::string path = fc.filename(i);
        std::string err, had;
        if (!load(path, err, had))
            fl_alert("Could not read %s:\n%s", path.c_str(), err.c_str());
        else if (!had.empty())
            skipped += "\n" + had;
    }
    if (!skipped.empty())
        fl_message("Already in this song, so not imported again:%s", skipped.c_str());
}

void CustomTuningsOverlay::importScales()
{
    importFiles("Import a Scala scale", "Scala scale\t*.scl",
                [this](const std::string& path, std::string& err, std::string& had) {
        Tuning t;
        if (!loadSclFile(path, t, err)) return false;
        const std::string name = t.name;
        if (song_->addCustomScale(std::move(t)) < 0) had = name;
        return true;
    });
}

void CustomTuningsOverlay::importMaps()
{
    importFiles("Import a Scala keyboard mapping", "Scala keyboard mapping\t*.kbm",
                [this](const std::string& path, std::string& err, std::string& had) {
        KeyMap m;
        if (!loadKbmFile(path, m, err)) return false;
        const std::string name = m.name;
        if (song_->addCustomKeyMap(std::move(m)) < 0) had = name;
        return true;
    });
}

void CustomTuningsOverlay::rebuildRows()
{
    auto rebuild = [this](std::vector<ModernButton*>& btns, int n, const char* tip, Fl_Callback* cb) {
        for (auto* b : btns) Fl::delete_widget(b);
        btns.clear();
        for (int i = 0; i < n; ++i) {
            auto* b = new ModernButton(0, 0, removeSz, removeSz, "\xc3\x97");
            b->labelsize(14);
            b->labelcolor(removeCol);
            b->color(bgCol());
            b->setBorderWidth(0);
            b->tooltip(tip);
            b->callback(cb, this);
            btns.push_back(b);
        }
    };
    static const char* tip = "Remove from the song. Patterns that use it keep it.";
    begin();
    rebuild(removeScaleBtns_, numScales(), tip, [](Fl_Widget* w, void* d) {
        auto* self = static_cast<CustomTuningsOverlay*>(d);
        const auto& b = self->removeScaleBtns_;
        const auto it = std::find(b.begin(), b.end(), w);
        if (it != b.end()) self->song_->removeCustomScale((int)(it - b.begin()));
    });
    rebuild(removeMapBtns_, numMaps(), tip, [](Fl_Widget* w, void* d) {
        auto* self = static_cast<CustomTuningsOverlay*>(d);
        const auto& b = self->removeMapBtns_;
        const auto it = std::find(b.begin(), b.end(), w);
        if (it != b.end()) self->song_->removeCustomKeyMap((int)(it - b.begin()));
    });
    end();

    totalContentH_ = mapsY() + sectionH(numMaps()) + pad - headerH;
    updateScrollbar();
    placeWidgets();
    redraw();
}

void CustomTuningsOverlay::placeWidgets()
{
    if (!importScaleBtn_ || !importMapBtn_) return;
    const int sbW   = (vScrollbar_ && vScrollbar_->visible()) ? scrollbarW : 0;
    const int right = w() - sbW - pad;
    auto place = [&](int top, ModernButton* import, const std::vector<ModernButton*>& btns) {
        top -= scrollY_;
        import->position(pad, top + buttonDy);
        for (int i = 0; i < (int)btns.size(); ++i)
            btns[i]->position(right - removeSz - 4,
                              top + listDy + (i + 1) * rowH + (rowH - removeSz) / 2);
    };
    concertInput_->position(pad + concertLabelW, concertY - scrollY_ + introH + 4);
    place(scalesY, importScaleBtn_, removeScaleBtns_);
    place(mapsY(), importMapBtn_,   removeMapBtns_);
}

void CustomTuningsOverlay::drawStaticContent(int sy, int sbW)
{
    const int right  = w() - sbW - pad;
    const int col2X  = right - removeSz - 8 - col2W;
    const int col1X  = col2X - col1W;

    struct Row { std::string name, col1, col2; };
    auto section = [&](int top, const char* intro, const char* head1, const char* head2,
                       const char* none, const std::vector<Row>& rows) {
        top -= sy;
        fl_font(FL_HELVETICA, 12);
        fl_color(subTextCol());
        fl_draw(intro, pad, top, right - pad, introH,
                FL_ALIGN_LEFT | FL_ALIGN_TOP | FL_ALIGN_WRAP);

        int y = top + listDy;
        fl_font(FL_HELVETICA_BOLD, 12);
        fl_draw("Name", pad + 8, y, col1X - pad - 8, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        fl_draw(head1, col1X, y, col1W, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        fl_draw(head2, col2X, y, col2W, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        y += rowH;
        fl_color(borderCol());
        fl_line(pad, y - 1, right, y - 1);

        if (rows.empty()) {
            fl_font(FL_HELVETICA_ITALIC, 12);
            fl_color(subTextCol());
            fl_draw(none, pad + 8, y, right - pad - 8, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
            return;
        }
        for (int i = 0; i < (int)rows.size(); ++i, y += rowH) {
            if (i % 2) {
                fl_color(theme().overlayStripe);
                fl_rectf(pad, y, right - pad, rowH);
            }
            fl_font(FL_HELVETICA, 12);
            fl_color(textCol());
            fl_draw(rows[i].name.c_str(), pad + 8, y, col1X - pad - 16, rowH,
                    FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
            fl_draw(rows[i].col1.c_str(), col1X, y, col1W, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
            fl_draw(rows[i].col2.c_str(), col2X, y, col2W, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        }
    };

    fl_font(FL_HELVETICA, 12);
    fl_color(subTextCol());
    fl_draw("What the whole song is tuned to, drums aside. To be heard, other than 440 Hz needs "
            "instruments on MIDI 2.0 ports. Patterns using a keyboard map are tuned from the "
            "map's own pitch.",
            pad, concertY - sy, right - pad, introH, FL_ALIGN_LEFT | FL_ALIGN_TOP | FL_ALIGN_WRAP);
    const int concertRowY = concertY - sy + introH + 4;
    fl_color(textCol());
    fl_draw("Concert pitch: A4 =", pad, concertRowY, concertLabelW, concertInputH,
            FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    fl_draw("Hz", pad + concertLabelW + concertInputW + 6, concertRowY, 30, concertInputH,
            FL_ALIGN_LEFT | FL_ALIGN_INSIDE);

    std::vector<Row> scales, maps;
    for (const Tuning& t : song_->get().customScales)
        scales.push_back({t.name, std::to_string(tuningGroupSteps(t)), periodText(t)});
    for (const KeyMap& m : song_->get().customKeyMaps)
        maps.push_back({m.name, keysText(m), referenceText(m)});

    section(scalesY,
            "Scales from Scala (.scl) files. Harmony patterns offer them in their scale menu, "
            "and pianoroll patterns in the settings beside Snap. They are saved with the song; "
            "a pattern keeps the scale it uses even if it is removed here.",
            "Steps", "Repeats at", "No scales imported yet.", scales);
    section(mapsY(),
            "Keyboard maps from Scala (.kbm) files, for pianoroll patterns. A map says which key "
            "plays which step of the scale, and the pitch it is all tuned from.",
            "Keys", "Tuned from", "No keyboard maps imported yet.", maps);
}
