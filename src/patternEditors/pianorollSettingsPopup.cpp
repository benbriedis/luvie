// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "pianorollSettingsPopup.hpp"
#include "modernChoice.hpp"
#include "observablePattern.hpp"
#include "tuningMenu.hpp"
#include <FL/Fl_Box.H>

static constexpr int pad     = 8;
static constexpr int rowH    = 24;
static constexpr int rowGap  = 6;
static constexpr int labelW  = 116;
static constexpr int choiceW = 230;
static constexpr int popupW  = pad + labelW + choiceW + pad;
static constexpr int popupH  = pad + rowH + rowGap + rowH + pad;

// The tuning menu's entry for 12-TET; the rest are tuningMenu's.
static constexpr intptr_t kTwelveTet = 0;
// The keyboard map menu's entries.
static constexpr intptr_t kDefaultMap = 0;
static constexpr intptr_t kPatternMap = 1;
static constexpr intptr_t kMapHint    = 2;
static constexpr intptr_t kMapBase    = 100;   // + Timeline::customKeyMaps index

PianorollSettingsPopup::PianorollSettingsPopup() : ContextMenuPopup(popupW, popupH)
{
    auto row = [this](int y, const char* text, const char* tip) {
        auto* lbl = new Fl_Box(pad, y, labelW, rowH, text);
        lbl->box(FL_NO_BOX);
        lbl->align(FL_ALIGN_LEFT | FL_ALIGN_INSIDE);
        auto* c = new ModernChoice(pad + labelW, y, choiceW, rowH);
        c->tooltip(tip);
        onTheme([lbl, c] {
            lbl->labelcolor(popupText());
            c->color(popupInputBg());
            c->labelcolor(popupText());
            c->textcolor(popupText());
            c->setBorderColor(theme().popupCtrlBorder);
            c->setArrowColor(popupText());
        });
        return c;
    };
    tuningChoice_ = row(pad, "Tuning", "What the keys are tuned to");
    keyMapChoice_ = row(pad + rowH + rowGap, "Keyboard map",
                        "Which key plays which step of the tuning. Import .kbm files "
                        "in Settings \u203a Custom tunings");
    tuningChoice_->callback([](Fl_Widget*, void* d) {
        static_cast<PianorollSettingsPopup*>(d)->tuningPicked();
    }, this);
    keyMapChoice_->callback([](Fl_Widget*, void* d) {
        static_cast<PianorollSettingsPopup*>(d)->keyMapPicked();
    }, this);
    end();
    hide();
}

void PianorollSettingsPopup::open(int wx, int wy, ObservablePattern* pattern, int patId)
{
    pattern_ = pattern;
    patId_   = patId;
    populate();
    openAt(wx, wy - h());
}

void PianorollSettingsPopup::populate()
{
    const Pattern* p = pattern_ ? pattern_->song()->patternById(patId_) : nullptr;
    if (!p) return;
    const auto& scales = pattern_->get().customScales;
    const auto& maps   = pattern_->get().customKeyMaps;

    intptr_t item = p->tuning.isTwelveTet() ? kTwelveTet : tuningMenu::itemFor(p->tuning, scales);
    if (item == tuningMenu::kPatternTuning) ownTuning_ = p->tuning;
    else                                    ownTuning_ = {};
    tuningChoice_->clear();
    tuningChoice_->add("12-TET (standard)", 0, nullptr, (void*)kTwelveTet);
    tuningMenu::addItems(*tuningChoice_, scales, ownTuning_);
    tuningMenu::select(*tuningChoice_, item);

    item = p->keyMap.isDefault() ? kDefaultMap : kPatternMap;
    for (int i = 0; i < (int)maps.size() && item == kPatternMap; ++i)
        if (maps[i] == p->keyMap) item = kMapBase + i;
    ownKeyMap_ = item == kPatternMap ? p->keyMap : KeyMap{};
    keyMapChoice_->clear();
    keyMapChoice_->add("Standard (from middle C)", 0, nullptr, (void*)kDefaultMap);
    bool nameTaken = false;
    for (int i = 0; i < (int)maps.size(); ++i) {
        keyMapChoice_->add(tuningMenu::menuName(maps[i].name).c_str(), 0, nullptr,
                           (void*)(kMapBase + i));
        nameTaken = nameTaken || maps[i].name == ownKeyMap_.name;
    }
    if (item == kPatternMap)
        keyMapChoice_->add((tuningMenu::menuName(ownKeyMap_.name)
                            + (nameTaken ? " (this pattern's)" : "")).c_str(),
                           0, nullptr, (void*)kPatternMap);
    else if (maps.empty())
        keyMapChoice_->add("None imported: Settings \u203a Custom tunings", 0, nullptr,
                           (void*)kMapHint, FL_MENU_INACTIVE);
    tuningMenu::select(*keyMapChoice_, item);
    redraw();
}

void PianorollSettingsPopup::tuningPicked()
{
    const Fl_Menu_Item* m = tuningChoice_->mvalue();
    if (!m || !pattern_) return;
    const intptr_t item = (intptr_t)m->user_data();
    if (item == tuningMenu::kOtherEdo) {
        const Tuning t = tuningMenu::askEdo();
        if (!t.isTwelveTet()) pattern_->setPianorollTuning(patId_, t);
    } else {
        pattern_->setPianorollTuning(
            patId_, tuningMenu::tuningFor(item, pattern_->get().customScales, ownTuning_));
    }
    populate();
}

void PianorollSettingsPopup::keyMapPicked()
{
    const Fl_Menu_Item* m = keyMapChoice_->mvalue();
    if (!m || !pattern_) return;
    const intptr_t item = (intptr_t)m->user_data();
    const auto&    maps = pattern_->get().customKeyMaps;
    KeyMap map;
    if (item == kPatternMap) map = ownKeyMap_;
    else if (item >= kMapBase && item - kMapBase < (intptr_t)maps.size()) map = maps[item - kMapBase];
    pattern_->setPianorollKeyMap(patId_, std::move(map));
    populate();
}
