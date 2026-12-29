// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "customScalesOverlay.hpp"
#include "gridScrollPane.hpp"
#include "modernButton.hpp"
#include "observableSong.hpp"
#include "patternEditors/tuning.hpp"
#include <FL/Fl_Native_File_Chooser.H>
#include <FL/fl_ask.H>
#include <FL/fl_draw.H>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

constexpr int pad      = 16;
constexpr int introY   = OverlayWindow::headerH + 12;
constexpr int introH   = 40;
constexpr int buttonW  = 130;
constexpr int buttonH  = 28;
constexpr int buttonY  = introY + introH + 4;
constexpr int listY    = buttonY + buttonH + 20;   // column headings
constexpr int rowH     = 26;
constexpr int stepsW   = 70;
constexpr int periodW  = 110;
constexpr int removeSz = 22;
constexpr Fl_Color removeCol = 0xDC262600;

// The scale's period, in cents, as the list shows it: the octave as "octave".
std::string periodText(const Tuning& t)
{
    const double p = tuningToneCents(t, tuningGroupSteps(t));
    if (std::fabs(p - 1200.0) < 0.01) return "octave";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f\xc2\xa2", p);
    return buf;
}

} // namespace

CustomScalesOverlay::CustomScalesOverlay(int x, int y, int w, int h, ObservableSong* song)
    : OverlayWindow(x, y, w, h, "Custom scales"), song_(song)
{
    begin();
    importBtn_ = new ModernButton(pad, buttonY, buttonW, buttonH, "Import .scl\u2026");
    importBtn_->labelsize(12);
    importBtn_->setBorderWidth(1);
    importBtn_->callback([](Fl_Widget*, void* d) {
        static_cast<CustomScalesOverlay*>(d)->importScale();
    }, this);
    onTheme([this] {
        importBtn_->labelcolor(textCol());
        importBtn_->color(buttonBgCol());
        importBtn_->setBorderColor(borderCol());
        for (auto* b : removeBtns_) b->color(bgCol());
    });
    end();
    song_->addObserver(this);
    rebuildRows();
    hide();
}

CustomScalesOverlay::~CustomScalesOverlay()
{
    song_->removeObserver(this);
}

void CustomScalesOverlay::onTimelineChanged()
{
    // Most song edits leave the scales alone; only a change in their number moves
    // the remove buttons. A rename (undo of an import that renamed) just redraws.
    if (removeBtns_.size() != song_->get().customScales.size()) rebuildRows();
    else if (visible()) redraw();
}

void CustomScalesOverlay::importScale()
{
    Fl_Native_File_Chooser fc;
    fc.title("Import a Scala scale");
    fc.type(Fl_Native_File_Chooser::BROWSE_MULTI_FILE);
    fc.filter("Scala scale\t*.scl");
    if (fc.show() != 0) return;
    std::string skipped;
    for (int i = 0; i < fc.count(); ++i) {
        const std::string path = fc.filename(i);
        Tuning t;
        std::string err;
        if (!loadSclFile(path, t, err)) {
            fl_alert("Could not read %s:\n%s", path.c_str(), err.c_str());
            continue;
        }
        const std::string name = t.name;
        if (song_->addCustomScale(std::move(t)) < 0) skipped += "\n" + name;
    }
    if (!skipped.empty())
        fl_message("Already in this song, so not imported again:%s", skipped.c_str());
}

int CustomScalesOverlay::rowY(int i) const
{
    return listY + rowH + i * rowH - scrollY_;
}

void CustomScalesOverlay::rebuildRows()
{
    for (auto* b : removeBtns_) Fl::delete_widget(b);
    removeBtns_.clear();

    const int n = (int)song_->get().customScales.size();
    begin();
    for (int i = 0; i < n; ++i) {
        auto* b = new ModernButton(0, 0, removeSz, removeSz, "\xc3\x97");
        b->labelsize(14);
        b->labelcolor(removeCol);
        b->color(bgCol());
        b->setBorderWidth(0);
        b->tooltip("Remove from the song. Patterns that use it keep it.");
        b->callback([](Fl_Widget* w, void* d) {
            auto* self = static_cast<CustomScalesOverlay*>(d);
            for (int k = 0; k < (int)self->removeBtns_.size(); ++k)
                if (self->removeBtns_[k] == w) { self->song_->removeCustomScale(k); return; }
        }, this);
        removeBtns_.push_back(b);
    }
    end();

    totalContentH_ = (listY - headerH) + (std::max(n, 1) + 1) * rowH + pad;
    updateScrollbar();
    onResized();
}

void CustomScalesOverlay::onResized()
{
    const int sbW = (vScrollbar_ && vScrollbar_->visible()) ? scrollbarW : 0;
    const int right = w() - sbW - pad;
    for (int i = 0; i < (int)removeBtns_.size(); ++i)
        removeBtns_[i]->resize(right - removeSz - 4, rowY(i) + (rowH - removeSz) / 2,
                               removeSz, removeSz);
    redraw();
}

void CustomScalesOverlay::onScroll(int delta)
{
    importBtn_->position(importBtn_->x(), importBtn_->y() + delta);
    for (auto* b : removeBtns_) b->position(b->x(), b->y() + delta);
}

void CustomScalesOverlay::drawStaticContent(int sy, int sbW)
{
    const int right   = w() - sbW - pad;
    const int removeX = right - removeSz - 8;
    const int periodX = removeX - periodW;
    const int stepsX  = periodX - stepsW;
    const auto& scales = song_->get().customScales;

    fl_font(FL_HELVETICA, 12);
    fl_color(subTextCol());
    fl_draw("Scales imported from Scala (.scl) files. Harmony patterns offer them in "
            "their scale menu, under Custom. They are saved with the song; a pattern "
            "keeps the scale it uses even if it is removed here.",
            pad, introY - sy, right - pad, introH, FL_ALIGN_LEFT | FL_ALIGN_TOP | FL_ALIGN_WRAP);

    int y = listY - sy;
    fl_font(FL_HELVETICA_BOLD, 12);
    fl_draw("Name", pad + 8, y, stepsX - pad - 8, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    fl_draw("Steps", stepsX, y, stepsW, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    fl_draw("Repeats at", periodX, y, periodW, rowH, FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    y += rowH;
    fl_color(borderCol());
    fl_line(pad, y - 1, right, y - 1);

    if (scales.empty()) {
        fl_font(FL_HELVETICA_ITALIC, 12);
        fl_color(subTextCol());
        fl_draw("No scales imported yet.", pad + 8, y, right - pad - 8, rowH,
                FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        return;
    }
    for (int i = 0; i < (int)scales.size(); ++i, y += rowH) {
        if (i % 2) {
            fl_color(theme().overlayStripe);
            fl_rectf(pad, y, right - pad, rowH);
        }
        const Tuning& t = scales[i];
        fl_font(FL_HELVETICA, 12);
        fl_color(textCol());
        fl_draw(t.name.c_str(), pad + 8, y, stepsX - pad - 16, rowH,
                FL_ALIGN_LEFT | FL_ALIGN_INSIDE | FL_ALIGN_CLIP);
        fl_draw(std::to_string(tuningGroupSteps(t)).c_str(), stepsX, y, stepsW, rowH,
                FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        fl_draw(periodText(t).c_str(), periodX, y, periodW, rowH,
                FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
    }
}
