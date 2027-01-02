// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "tuningMenu.hpp"
#include <FL/Fl_Menu_.H>
#include <FL/fl_ask.H>
#include <cstdlib>

namespace tuningMenu {

std::string menuName(const std::string& name)
{
    std::string out;
    for (char c : name) {
        if (c == '/') out += "\\/";
        else if (c == '&') out += "&&";
        else if (c == '\\') out += "\\\\";
        else out += c;
    }
    return out;
}

void addItems(Fl_Menu_& menu, const std::vector<Tuning>& scales, const Tuning& own)
{
    for (int i = 0; i < numBuiltinTunings; ++i) {
        const BuiltinTuning& b = builtinTunings[i];
        // A built-in sits in Microtonal unless it names a menu of its own.
        const std::string path = std::string(b.submenu ? b.submenu : "Microtonal") + "/";
        menu.add((path + b.name).c_str(), 0, nullptr, (void*)(kBuiltinBase + i));
    }
    const bool ownIsScale = own.kind == Tuning::Kind::Scale;
    if (!own.isTwelveTet() && !ownIsScale)
        menu.add(("Microtonal/" + menuName(own.name)).c_str(), 0, nullptr, (void*)kPatternTuning);
    menu.add("Microtonal/Other EDO\u2026", 0, nullptr, (void*)kOtherEdo);

    // The song's imported scales (Settings > Custom tunings), then a scale this
    // pattern has that the song no longer lists.
    bool nameTaken = false;
    for (int i = 0; i < (int)scales.size(); ++i) {
        menu.add(("Custom/" + menuName(scales[i].name)).c_str(), 0, nullptr,
                 (void*)(kCustomScaleBase + i));
        nameTaken = nameTaken || scales[i].name == own.name;
    }
    if (ownIsScale) {
        std::string name = menuName(own.name);
        if (nameTaken) name += " (this pattern's)";
        menu.add(("Custom/" + name).c_str(), 0, nullptr, (void*)kPatternTuning);
    }
    if (scales.empty() && !ownIsScale)
        menu.add("Custom/None yet: Settings \u203a Custom tunings", 0, nullptr,
                 (void*)kHint, FL_MENU_INACTIVE);
}

intptr_t itemFor(const Tuning& t, const std::vector<Tuning>& scales)
{
    if (const int b = builtinTuningIndex(t); b >= 0) return kBuiltinBase + b;
    for (int i = 0; i < (int)scales.size(); ++i)
        if (sameScale(scales[i], t)) return kCustomScaleBase + i;
    return kPatternTuning;
}

Tuning tuningFor(intptr_t item, const std::vector<Tuning>& scales, const Tuning& own)
{
    if (item >= kBuiltinBase && item < kBuiltinBase + numBuiltinTunings)
        return tuningFromBuiltin(builtinTunings[item - kBuiltinBase]);
    if (item == kPatternTuning) return own;
    if (item >= kCustomScaleBase && item - kCustomScaleBase < (intptr_t)scales.size())
        return scales[item - kCustomScaleBase];
    return {};
}

int select(Fl_Menu_& menu, intptr_t item)
{
    for (int i = 0; i < menu.size(); ++i) {
        const Fl_Menu_Item& it = menu.menu()[i];
        if (it.label() && !(it.flags & FL_SUBMENU) && (intptr_t)it.user_data() == item) {
            menu.value(i);
            return i;
        }
    }
    return -1;
}

Tuning askEdo()
{
    const char* in = fl_input("Equal divisions of the octave (1-127):", "12");
    const int n = in ? std::atoi(in) : 0;
    return n < 1 || n > 127 ? Tuning{} : edoTuning(n);
}

} // namespace tuningMenu
