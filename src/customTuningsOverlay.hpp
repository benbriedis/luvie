// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "overlayWindow.hpp"
#include "itimelineobserver.hpp"
#include <functional>
#include <string>
#include <vector>

class ModernButton;
class ModernValueInput;
class ObservableSong;

// The song's concert pitch, and its imported scales and keyboard maps, opened from the Settings gear menu.
// Imports Scala scales (.scl) and keyboard mappings (.kbm) into the song and removes
// them. Harmony patterns offer the scales in their scale menu, pianoroll patterns
// offer both in their settings. Each change is an ordinary song edit, so it is saved
// with the song and can be undone.
class CustomTuningsOverlay : public OverlayWindow, public ITimelineObserver {
public:
    CustomTuningsOverlay(int x, int y, int w, int h, ObservableSong* song);
    ~CustomTuningsOverlay() override;

    void onTimelineChanged() override;

private:
    ObservableSong*            song_;
    ModernValueInput*          concertInput_   = nullptr;
    ModernButton*              importScaleBtn_ = nullptr;
    ModernButton*              importMapBtn_   = nullptr;
    // One per scale and per map, in the song's order.
    std::vector<ModernButton*> removeScaleBtns_, removeMapBtns_;

    int  numScales() const;
    int  numMaps() const;
    // Choose files and read each with `load`, which returns false with a reason for
    // one it cannot, and sets `name` for one the song already has.
    using Loader = std::function<bool(const std::string& path, std::string& err, std::string& name)>;
    void importFiles(const char* title, const char* filter, const Loader& load);
    void importScales();
    void importMaps();
    void rebuildRows();
    void placeWidgets();
    // Where the keyboard map section starts, unscrolled: below the scales.
    int  mapsY() const;

    void drawStaticContent(int scrollY, int sbW) override;
    void onScroll(int) override { placeWidgets(); }
    void onResized() override { placeWidgets(); redraw(); }
};
