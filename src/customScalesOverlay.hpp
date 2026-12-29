// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "overlayWindow.hpp"
#include "itimelineobserver.hpp"
#include <vector>

class ModernButton;
class ObservableSong;

// The song's imported scales, opened from the Settings gear menu. Imports Scala
// (.scl) files into the song and removes them; harmony patterns offer the scales
// in their scale menu, under Custom. Each change is an ordinary song edit, so it
// is saved with the song and can be undone.
class CustomScalesOverlay : public OverlayWindow, public ITimelineObserver {
public:
    CustomScalesOverlay(int x, int y, int w, int h, ObservableSong* song);
    ~CustomScalesOverlay() override;

    void onTimelineChanged() override;

private:
    ObservableSong*            song_;
    ModernButton*              importBtn_ = nullptr;
    std::vector<ModernButton*> removeBtns_;   // one per scale, in the song's order

    void importScale();
    void rebuildRows();
    // Where row i sits, scrolled.
    int  rowY(int i) const;

    void drawStaticContent(int scrollY, int sbW) override;
    void onScroll(int delta) override;
    void onResized() override;
};
