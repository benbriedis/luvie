// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef LIVE_TUNING_HPP
#define LIVE_TUNING_HPP

#include "timeline.hpp"
#include <functional>
#include <map>

// Whose tuning a key played live is heard in. A keyboard can play several instruments
// at once (split, or layered), and only one pattern is on screen, so each instrument
// goes by a pattern of its own.
class LiveTuning {
    std::map<int, int> lastShown;   // instrument id -> the pattern last on screen for it

    static const Pattern* find(const Timeline& tl, int patId)
    {
        for (const Pattern& p : tl.patterns)
            if (p.id == patId) return &p;
        return nullptr;
    }

public:
    // Call when the song changes, which takes in every change of selection.
    void update(const Timeline& tl)
    {
        if (const Pattern* p = find(tl, tl.patternIdForSelectedLane()))
            lastShown[p->instrumentId] = p->id;
    }

    // Call when another song is loaded: its patterns have not been shown.
    void reset(const Timeline& tl)
    {
        lastShown.clear();
        update(tl);
    }

    // The pianoroll pattern whose tuning instrument `instrId` is heard in, or null to
    // sound keys as they are. A pattern that is recording comes first, the one on screen
    // before any other; then the one on screen, or last on screen for the instrument;
    // then, when none has been yet, the song's first for it. A harmony pattern on screen
    // has no tuning for keys, so leaves them as they are.
    const Pattern* patternFor(const Timeline& tl, int instrId,
                              const std::function<bool(int patId)>& recording) const
    {
        auto plays = [instrId](const Pattern* p) {
            return p && p->type == PatternType::PIANOROLL && p->instrumentId == instrId;
        };
        const Pattern* shown = find(tl, tl.patternIdForSelectedLane());
        if (plays(shown) && recording(shown->id)) return shown;
        for (const Pattern& p : tl.patterns)
            if (plays(&p) && recording(p.id)) return &p;

        if (!shown || shown->instrumentId != instrId) {
            auto it = lastShown.find(instrId);
            shown = it == lastShown.end() ? nullptr : find(tl, it->second);
        }
        if (shown && shown->instrumentId == instrId) return plays(shown) ? shown : nullptr;

        for (const Track& t : tl.tracks)
            for (const Lane& l : t.lanes)
                if (const Pattern* p = find(tl, l.patternId); plays(p)) return p;
        return nullptr;
    }
};

#endif
