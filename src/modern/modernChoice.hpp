// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef MODERN_CHOICE_HPP
#define MODERN_CHOICE_HPP

#include <FL/Fl.H>
#include <FL/Fl_Choice.H>
#include <FL/fl_draw.H>
#include "cursors.hpp"
#include <functional>

class ModernChoice : public Fl_Choice {
    bool     hovered   = false;
    Fl_Color borderCol = 0x47556900;
    Fl_Color arrowCol  = 0x94A3B800;
    Fl_Color hoverCol  = 0;  // 0 = auto (lighten bg)

public:
    // A right-click, which then never opens the dropdown. Unset, a right-click
    // opens it like any other. Set, hovering shows the context-menu cursor, as
    // everything else with a right-click menu does.
    std::function<void()> onRightClick;

    // Layout metrics shared with subclasses that size themselves to their content
    // (see DenomBeatChoice::naturalWidth). The value sits in x+kInset .. w-kValuePad,
    // clearing the chevron on the right.
    static constexpr int kInset    = 6;
    static constexpr int kValuePad = 18;

private:
    void draw() override {
        Fl_Color bg  = color();
        Fl_Color hov = hoverCol ? hoverCol : fl_color_average(bg, FL_WHITE, 0.8f);
        fl_color(hovered ? hov : bg);
        fl_rectf(x(), y(), w(), h());

        fl_color(borderCol);
        fl_rect(x(), y(), w(), h());

        drawValue(x() + kInset, y(), w() - kInset - kValuePad, h());

        // chevron
        int cx = x() + w() - 10;
        int cy = y() + h() / 2 + 1;
        fl_color(arrowCol);
        fl_line_style(FL_SOLID, 2);
        fl_line(cx - 4, cy - 2, cx,     cy + 2);
        fl_line(cx,     cy + 2, cx + 4, cy - 2);
        fl_line_style(0);

        if (Fl::focus() == this) {
            fl_color(0x3B82F600);
            fl_line_style(FL_SOLID, 2);
            fl_rect(x() + 2, y() + 2, w() - 4, h() - 4);
            fl_line_style(0);
        }
    }

    int handle(int event) override {
        if (event == FL_ENTER) {
            hovered = true;
            redraw();
            if (onRightClick && window()) window()->cursor(contextMenuCursorImage(), kContextCursorHotX, kContextCursorHotY);
            return 1;
        }
        if (event == FL_LEAVE) {
            hovered = false;
            redraw();
            if (onRightClick && window()) window()->cursor(FL_CURSOR_DEFAULT);
            return 1;
        }
        if (event == FL_HIDE) {
            // Hidden under the pointer gets no FL_LEAVE, so the cursor is put back here.
            if (hovered && onRightClick && window()) window()->cursor(FL_CURSOR_DEFAULT);
            hovered = false;
        }
        if ((event == FL_PUSH || event == FL_RELEASE) && onRightClick
            && Fl::event_button() == FL_RIGHT_MOUSE) {
            if (event == FL_PUSH) onRightClick();
            return 1;
        }
        return Fl_Choice::handle(event);
    }

protected:
    // Renders the selected item in the closed control. Subclasses whose items are
    // pictures rather than words (see DenomBeatChoice) override this.
    virtual void drawValue(int X, int Y, int W, int H) {
        const char* lbl = value() >= 0 ? text(value()) : nullptr;
        if (!lbl) return;
        fl_font(labelfont(), labelsize());
        fl_color(labelcolor());
        fl_draw(lbl, X, Y, W, H, FL_ALIGN_LEFT | FL_ALIGN_CENTER | FL_ALIGN_CLIP);
    }

public:
    ModernChoice(int x, int y, int w, int h)
        : Fl_Choice(x, y, w, h, nullptr) {
        box(FL_NO_BOX);
        color(0x1E293B00);
        labelcolor(FL_WHITE);
    }

    void setBorderColor(Fl_Color c) { borderCol = c; }
    void setArrowColor(Fl_Color c)  { arrowCol  = c; }
    void setHoverColor(Fl_Color c)  { hoverCol  = c; }
};

#endif
