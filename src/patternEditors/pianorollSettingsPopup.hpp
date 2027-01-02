// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef PIANOROLL_SETTINGS_POPUP_HPP
#define PIANOROLL_SETTINGS_POPUP_HPP

#include "modern/contextMenuPopup.hpp"
#include "keyMap.hpp"
#include "tuning.hpp"

class Fl_Box;
class ModernChoice;
class ObservablePattern;

// A pianoroll pattern's settings, opened from the gear beside Snap: the tuning its
// keys play in, the keyboard map that says which key plays which step, and the key the
// tuning starts on. Each
// pick is applied there and then, as an edit of its own.
class PianorollSettingsPopup : public ContextMenuPopup {
public:
    PianorollSettingsPopup();

    // (wx, wy) is where the popup's bottom-left corner goes.
    void open(int wx, int wy, ObservablePattern* pattern, int patId);

private:
    void populate();
    void tuningPicked();
    void keyMapPicked();
    void rootPicked();
    // The key the Root choices show.
    int  shownRoot() const;

    ObservablePattern* pattern_ = nullptr;
    int                patId_   = 0;
    // What the pattern has that the song's lists and the built-ins do not.
    Tuning             ownTuning_;
    KeyMap             ownKeyMap_;

    ModernChoice* tuningChoice_ = nullptr;
    ModernChoice* keyMapChoice_ = nullptr;
    // The key the tuning starts on, as a note and its octave. For the standard map:
    // an imported one says for itself.
    Fl_Box*       rootLabel_       = nullptr;
    ModernChoice* rootChoice_      = nullptr;
    ModernChoice* rootOctaveChoice_ = nullptr;
};

#endif
