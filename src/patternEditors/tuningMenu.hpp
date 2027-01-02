// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef TUNING_MENU_HPP
#define TUNING_MENU_HPP

#include "tuning.hpp"
#include <cstdint>
#include <string>
#include <vector>

class Fl_Menu_;

// The tunings as menu entries: the built-ins under Microtonal and Just intonation,
// and the song's imported scales under Custom. Shared by the harmony panel's scale
// menu and the pianoroll's settings. Each entry's user_data says what it is, as one
// of these; anything lower is the caller's own.
namespace tuningMenu {

inline constexpr intptr_t kBuiltinBase     = 100000;   // + builtinTunings index
inline constexpr intptr_t kPatternTuning   = 200000;   // the pattern's own (see addItems)
inline constexpr intptr_t kOtherEdo        = 200001;   // asks for N (askEdo)
inline constexpr intptr_t kHint            = 200002;   // greyed, never picked
inline constexpr intptr_t kCustomScaleBase = 300000;   // + Timeline::customScales index

// A name from a file, escaped for Fl_Menu_::add().
std::string menuName(const std::string& name);

// Append the entries. `own` is a tuning the pattern has that is neither a built-in
// nor one of the song's scales (a custom EDO, or a scale since removed), so that it
// can be offered back; 12-TET for none.
void addItems(Fl_Menu_& menu, const std::vector<Tuning>& songScales, const Tuning& own);

// The entry for a tuning other than 12-TET; kPatternTuning if it has none of its own.
intptr_t itemFor(const Tuning& t, const std::vector<Tuning>& songScales);
// The tuning an entry stands for; 12-TET for one that is not a tuning.
Tuning tuningFor(intptr_t item, const std::vector<Tuning>& songScales, const Tuning& own);

// Select the entry whose user_data is `item`, returning its index; -1, and no
// change, if there is none.
int select(Fl_Menu_& menu, intptr_t item);

// Ask for a number of equal divisions of the octave. 12-TET if cancelled.
Tuning askEdo();

} // namespace tuningMenu

#endif
