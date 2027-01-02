// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef KEY_MAP_HPP
#define KEY_MAP_HPP

#include "tuning.hpp"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// Which step of a tuning each MIDI key plays, and the pitch the whole lot is tuned
// from: what a Scala keyboard mapping (.kbm) file holds. A pianoroll pattern's rows
// are keys, so its tuning needs one of these where a harmony pattern's does not.
//
// The default is the one Scala and most synths use when given a scale and no map:
// neighbouring keys play neighbouring steps, and middle C (key 60) plays the
// scale's root at its usual pitch. With 12-TET that is the ordinary keyboard. The
// standard map can start the scale on another key, its root: see standardKeyMap().
struct KeyMap {
    static constexpr int kUnmapped = -1;

    std::string      name;                 // the file's, less its extension
    int              firstKey     = 0;     // keys outside first..last are not retuned
    int              lastKey      = 127;
    int              middleKey    = 60;    // plays degrees[0], or step 0 when that is empty
    int              refKey       = 60;    // sounds refFreq
    double           refFreq      = 0.0;   // Hz; 0 only in the standard map
    int              octaveDegree = 0;     // steps from one repeat of the map to the next; 0: the scale's own
    std::vector<int> degrees;              // the step each key plays, or kUnmapped; empty: key by key

    bool isDefault() const { return refFreq <= 0.0; }

    // The same mapping, whatever it is called.
    bool sameMapping(const KeyMap& o) const {
        return firstKey == o.firstKey && lastKey == o.lastKey && middleKey == o.middleKey &&
               refKey == o.refKey && refFreq == o.refFreq && octaveDegree == o.octaveDegree &&
               degrees == o.degrees;
    }
    bool operator==(const KeyMap& o) const { return name == o.name && sameMapping(o); }
    bool operator!=(const KeyMap& o) const { return !(*this == o); }
};

// The standard map, with the scale starting on key `root` at that key's usual pitch.
inline KeyMap standardKeyMap(int root)
{
    KeyMap m;
    m.middleKey = m.refKey = std::clamp(root, 0, 127);
    return m;
}

inline constexpr int kNoTone = INT_MIN;

// The tone index (as tuningToneCents takes) a key's place in the map gives it, or
// kNoTone if the map leaves the key out. Does not look at firstKey and lastKey.
inline int keyMapTone(const Tuning& t, const KeyMap& m, int key)
{
    const int d = key - m.middleKey;
    const int size = (int)m.degrees.size();
    if (size == 0) return d;
    int group = d / size, idx = d % size;
    if (idx < 0) { idx += size; --group; }
    if (m.degrees[idx] == KeyMap::kUnmapped) return kNoTone;
    const int octave = m.octaveDegree > 0 ? m.octaveDegree : tuningGroupSteps(t);
    return group * octave + m.degrees[idx];
}

// The tone index key plays, or kNoTone for a key that is unmapped or not retuned.
inline int keyTone(const Tuning& t, const KeyMap& m, int key)
{
    if (key < m.firstKey || key > m.lastKey) return kNoTone;
    return keyMapTone(t, m, key);
}

// Whether the two together are anything but the ordinary 12-TET keyboard.
inline bool keysRetuned(const Tuning& t, const KeyMap& m)
{
    return !t.isTwelveTet() || !m.isDefault();
}

// Fractional MIDI note (69.0 = A4, 440 Hz) a key sounds, or -1 when it is silent:
// left out of the map, or tuned outside the range MIDI can name. `shift` is the song's
// concert pitch (concertShift()), in semitones. It moves every key but those an imported
// map tunes, since that names the frequency they are tuned from. It never decides
// whether a key is silent. Allocation-free.
inline double keyPitch(const Tuning& t, const KeyMap& m, int key, double shift = 0.0)
{
    if (!keysRetuned(t, m) || key < m.firstKey || key > m.lastKey)
        return std::clamp(key + shift, 0.0, 127.0);
    const int tone = keyMapTone(t, m, key);
    const int ref  = keyMapTone(t, m, m.refKey);
    if (tone == kNoTone || ref == kNoTone) return -1.0;
    const double refPitch = m.isDefault() ? (double)m.refKey
                                          : 69.0 + 12.0 * std::log2(m.refFreq / 440.0);
    const double pitch = refPitch + (tuningToneCents(t, tone) - tuningToneCents(t, ref)) / 100.0;
    if (pitch < -1e-9 || pitch > 127.0 + 1e-9) return -1.0;
    return std::clamp(pitch + (m.isDefault() ? shift : 0.0), 0.0, 127.0);
}

// Parse the text of a Scala .kbm file. On success fills `out`, named `name` (the
// format has no name of its own), and returns true; otherwise sets `err`. UI thread
// only: it allocates.
inline bool parseKbm(std::string_view text, const std::string& name, KeyMap& out, std::string& err)
{
    std::vector<std::string> vals;   // the first word of each line that is not a comment
    {
        std::string line;
        std::istringstream in{std::string(text)};
        while (std::getline(in, line)) {
            if (!line.empty() && line[0] == '!') continue;
            const size_t a = line.find_first_not_of(" \t\r");
            if (a == std::string::npos || line[a] == '!') continue;
            const size_t b = line.find_first_of(" \t\r!", a);
            vals.push_back(line.substr(a, b == std::string::npos ? b : b - a));
        }
    }
    if (vals.size() < 7) { err = "The file has no keyboard mapping in it."; return false; }

    auto whole = [](const std::string& s, int lo, int hi, int& v) {
        char* end = nullptr;
        const long n = std::strtol(s.c_str(), &end, 10);
        if (end == s.c_str() || *end || n < lo || n > hi) return false;
        v = (int)n;
        return true;
    };
    KeyMap m;
    m.name = name;
    int size = 0;
    if (!whole(vals[0], 0, 1024, size)) { err = "The map size is missing or out of range."; return false; }
    if (!whole(vals[1], 0, 127, m.firstKey) || !whole(vals[2], 0, 127, m.lastKey) ||
        m.firstKey > m.lastKey) {
        err = "The first and last keys must be MIDI notes, 0 to 127.";
        return false;
    }
    if (!whole(vals[3], 0, 127, m.middleKey) || !whole(vals[4], 0, 127, m.refKey)) {
        err = "The middle and reference keys must be MIDI notes, 0 to 127.";
        return false;
    }
    char* end = nullptr;
    m.refFreq = std::strtod(vals[5].c_str(), &end);
    if (end == vals[5].c_str() || *end || !std::isfinite(m.refFreq) || m.refFreq <= 0.0) {
        err = "The reference frequency is not a frequency: " + vals[5];
        return false;
    }
    if (!whole(vals[6], 0, 1024, m.octaveDegree)) {
        err = "The scale degree of the octave is out of range.";
        return false;
    }
    // Scala lets a file stop early; the keys it does not list are unmapped.
    m.degrees.assign(size, KeyMap::kUnmapped);
    for (int i = 0; i < size && 7 + i < (int)vals.size(); ++i) {
        const std::string& s = vals[7 + i];
        if (s == "x" || s == "X") continue;
        if (!whole(s, 0, 1024, m.degrees[i])) {
            err = "Key " + std::to_string(i + 1) + " of the map is not a scale degree: " + s;
            return false;
        }
    }
    if (keyMapTone(Tuning{}, m, m.refKey) == kNoTone) {
        err = "The reference key is not mapped to any note, so nothing says how to tune the rest.";
        return false;
    }
    out = std::move(m);
    return true;
}

// Reads and parses a .kbm file, naming the map after the file.
inline bool loadKbmFile(const std::string& path, KeyMap& out, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "the file could not be opened."; return false; }
    std::stringstream text;
    text << f.rdbuf();
    std::string base = path.substr(path.find_last_of("/\\") + 1);
    if (base.size() > 4 && base[base.size() - 4] == '.') base.resize(base.size() - 4);
    return parseKbm(text.str(), base, out, err);
}

#endif
