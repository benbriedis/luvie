// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef TUNING_HPP
#define TUNING_HPP

#include <algorithm>
#include <cmath>
#include <climits>
#include <cstdlib>
#include <fstream>
#include <numeric>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// A harmony pattern's tuning. The default, 12-TET, is the existing behaviour: rows
// are the degrees of the pattern's chord or scale (chords.hpp). Any other tuning
// makes the rows every step of the tuning instead, the microtonal counterpart of
// the Chromatic scale.
//
// A note is stored the way every harmony note is, as a tone index that splits into
// a pitch group and a step (see remapPatternNotes). So switching tuning keeps each
// note's (group, step), and switching back gives the same notes again. A tuning's
// groupSteps plays the part a chord's size plays.
//
//   Equal  every step is stepCents wide. An EDO is 1200/N cents with N steps per
//          group. A tuning with no period of its own (Carlos alpha, beta, gamma)
//          still gets a groupSteps, which is then only how the rows are grouped.
//   Scale  a Scala (.scl) scale: cents[k-1] is degree k, and the last entry is the
//          period, at which the scale repeats. Degree 0 is the root itself.
struct Tuning {
    enum class Kind { TwelveTet = 0, Equal = 1, Scale = 2 };

    Kind                kind       = Kind::TwelveTet;
    std::string         hash;           // built-in id, "edo:N" for a custom EDO, "scl" for an import
    std::string         name;           // what the menu and file show
    double              stepCents  = 100.0;   // Equal only
    int                 groupSteps = 12;      // steps per pitch group (Scale: cents.size())
    std::vector<double> cents;                // Scale only
    // The octave the root sits in (scientific: 4 puts a root of A on A4, 440 Hz).
    // Only a tuning that does not repeat at the octave has a use for it, since only
    // there does it change any pitch; the others always keep 4.
    int                 baseOctave = 4;

    bool isTwelveTet() const { return kind == Kind::TwelveTet; }

    bool operator==(const Tuning& o) const {
        return kind == o.kind && hash == o.hash && name == o.name &&
               stepCents == o.stepCents && groupSteps == o.groupSteps && cents == o.cents &&
               baseOctave == o.baseOctave;
    }
    bool operator!=(const Tuning& o) const { return !(*this == o); }
};

// The built-in tunings, offered in the scale menu. Hashes are stable identities,
// stored in the song file; names and order may change.
//
// An equal-step tuning gives its step and steps per group. A just intonation
// scale instead gives `ratios`: its degrees above the root as frequency ratios,
// the last being the period it repeats at, as a .scl file lists them.
struct BuiltinTuning {
    const char* hash;
    const char* name;
    double      stepCents;
    int         groupSteps;
    const char* ratios  = nullptr;   // "9/8 5/4 ... 2/1": a Scale kind of tuning
    const char* submenu = nullptr;   // its own top-level menu, in place of Microtonal
};

inline constexpr BuiltinTuning builtinTunings[] = {
    {"edo17", "17-EDO", 1200.0 / 17, 17},
    {"edo19", "19-EDO", 1200.0 / 19, 19},
    {"edo22", "22-EDO", 1200.0 / 22, 22},
    {"edo24", "24-EDO (quarter tones)", 1200.0 / 24, 24},
    {"edo31", "31-EDO", 1200.0 / 31, 31},
    {"edo41", "41-EDO", 1200.0 / 41, 41},
    {"edo53", "53-EDO", 1200.0 / 53, 53},
    // 13 equal steps of the tritave (3:1).
    {"bohlpi", "Bohlen-Pierce", 1901.9550008653874 / 13, 13},
    // Wendy Carlos's non-octave scales. groupSteps is the step count that comes
    // nearest an octave, and only groups the rows.
    {"carlsa", "Carlos alpha", 77.965, 15},
    {"carlsb", "Carlos beta",  63.833, 19},
    {"carlsg", "Carlos gamma", 35.099, 34},
    // Just intonation: whole-number ratios to the root, which is their 1/1.
    // Ptolemy's intense diatonic, the textbook just major scale.
    {"jimaj", "Just major", 0.0, 7,
     "9/8 5/4 4/3 3/2 5/3 15/8 2/1", "Just intonation"},
    // The just major scale with the five steps between, in the common 5-limit
    // spellings.
    {"ji5chr", "Just chromatic (5-limit)", 0.0, 12,
     "16/15 9/8 6/5 5/4 4/3 45/32 3/2 8/5 5/3 9/5 15/8 2/1", "Just intonation"},
    // Pure fifths only (3-limit), from 256/243 up to 243/128.
    {"pyth12", "Pythagorean", 0.0, 12,
     "256/243 9/8 32/27 81/64 4/3 729/512 3/2 128/81 27/16 16/9 243/128 2/1",
     "Just intonation"},
    // Harmonics 8 to 16 of the root: the overtone scale.
    {"harm8", "Harmonic series (8-16)", 0.0, 8,
     "9/8 5/4 11/8 3/2 13/8 7/4 15/8 2/1", "Just intonation"},
};
inline constexpr int numBuiltinTunings = sizeof(builtinTunings) / sizeof(builtinTunings[0]);

inline Tuning tuningFromBuiltin(const BuiltinTuning& b)
{
    Tuning t;
    t.hash = b.hash;
    t.name = b.name;
    if (b.ratios) {
        t.kind = Tuning::Kind::Scale;
        std::istringstream in(b.ratios);
        std::string r;
        while (in >> r) {
            const auto slash = r.find('/');
            const double p = std::stod(r.substr(0, slash));
            const double q = slash == std::string::npos ? 1.0 : std::stod(r.substr(slash + 1));
            t.cents.push_back(1200.0 * std::log2(p / q));
        }
        t.groupSteps = (int)t.cents.size();
        return t;
    }
    t.kind       = Tuning::Kind::Equal;
    t.stepCents  = b.stepCents;
    t.groupSteps = b.groupSteps;
    return t;
}

// The built-in a tuning came from, or -1 for 12-TET, a custom EDO or an import.
inline int builtinTuningIndex(const Tuning& t)
{
    if (t.kind == Tuning::Kind::TwelveTet) return -1;
    for (int i = 0; i < numBuiltinTunings; ++i)
        if (t.hash == builtinTunings[i].hash) return i;
    return -1;
}

// N equal divisions of the octave, for any N the built-ins do not cover.
inline Tuning edoTuning(int n)
{
    n = std::clamp(n, 1, 127);
    Tuning t;
    t.kind       = Tuning::Kind::Equal;
    t.hash       = "edo:" + std::to_string(n);
    t.name       = std::to_string(n) + "-EDO";
    t.stepCents  = 1200.0 / n;
    t.groupSteps = n;
    return t;
}

// Steps in one pitch group: what the rows are grouped by, and what stands in for a
// chord's size when notes are encoded.
inline int tuningGroupSteps(const Tuning& t)
{
    if (t.kind == Tuning::Kind::Scale) return std::max(1, (int)t.cents.size());
    return std::max(1, t.groupSteps);
}

// Cents above the root for tone index n (pitch group * groupSteps + step).
inline double tuningToneCents(const Tuning& t, int n)
{
    switch (t.kind) {
    case Tuning::Kind::TwelveTet: return n * 100.0;
    case Tuning::Kind::Equal:     return n * t.stepCents;
    case Tuning::Kind::Scale: {
        const int size = tuningGroupSteps(t);
        if (t.cents.empty()) return 0.0;
        int group = n / size, step = n % size;
        if (step < 0) { step += size; --group; }
        const double period = t.cents.back();
        return group * period + (step == 0 ? 0.0 : t.cents[step - 1]);
    }
    }
    return 0.0;
}

// The MIDI note a pattern's root sits on in its lowest pitch group: the same anchor
// rowToMidi() uses, so an octave-repeating tuning starts where a 12-TET one does.
inline int tuningRootMidi0(int rootPitch) { return 12 + (rootPitch + 9) % 12; }

// Whether the tuning's groups are octaves: every EDO, most .scl files. Not
// Bohlen-Pierce (the tritave) nor the Carlos scales, which have no period at all.
inline bool tuningRepeatsAtOctave(const Tuning& t)
{
    return std::fabs(tuningToneCents(t, tuningGroupSteps(t)) - 1200.0) < 0.01;
}

// The base octaves offered, and the one used when there is no choice to make.
inline constexpr int kMinBaseOctave = 1, kMaxBaseOctave = 8;

inline int tuningBaseOctave(const Tuning& t)
{
    return tuningRepeatsAtOctave(t) ? 4 : std::clamp(t.baseOctave, kMinBaseOctave, kMaxBaseOctave);
}

// The pitch group that starts exactly on the root in the base octave (A4 = 440 Hz
// for a root of A in octave 4). A tuning whose groups are not octaves drifts off
// the root one group to the next, so it is pinned to the root there and counted
// out from it both ways, rather than from the bottom of the range. Tone 0 stays at
// or above tuningRootMidi0. For an octave-repeating tuning every group starts on
// the root, so this gives the same pitches as counting from the bottom.
inline int tuningAnchorGroup(const Tuning& t)
{
    const double period = tuningToneCents(t, tuningGroupSteps(t));
    return period > 0.0 ? (int)std::floor(tuningBaseOctave(t) * 1200.0 / period + 1e-9) : 0;
}

// How far the group holding the root sits from the group number of its octave.
// Pitch group g of a 12-TET or other octave-repeating pattern starts on the root
// in octave g, so this is 0 for them. A non-octave tuning has its root in group
// tuningAnchorGroup, which is the base octave only by chance: Bohlen-Pierce's
// tritaves put A4 in group 2. Notes moving between tunings shift by the
// difference, so that a note in the root's octave goes to the root's group and
// the groups either side follow it, each keeping its step.
inline int tuningGroupShift(const Tuning& t)
{
    return tuningAnchorGroup(t) - tuningBaseOctave(t);
}

// Fractional MIDI note (69.0 = A4, 440 Hz) for tone index n. Not clamped.
inline double tuningTonePitch(const Tuning& t, int rootPitch, int n)
{
    const double anchorCents = tuningToneCents(t, tuningAnchorGroup(t) * tuningGroupSteps(t));
    return tuningRootMidi0(rootPitch) + 12.0 * tuningBaseOctave(t)
         + (tuningToneCents(t, n) - anchorCents) / 100.0;
}

// A simple whole-number frequency ratio, p/q in lowest terms; q == 0 for none.
struct SimpleRatio {
    int p = 0, q = 0;
    explicit operator bool() const { return q > 0; }
};

// What counts as simple: both terms at most 16, their product at most 128. That
// admits 3/2, 7/4, 11/8, 13/8, 15/8 and 10/9, but not 16/15 or 13/11.
inline constexpr int kMaxRatioTerm    = 16;
inline constexpr int kMaxRatioProduct = 128;

inline double ratioCents(int p, int q) { return 1200.0 * std::log2(double(p) / q); }

// The simplest ratio above 1/1 within tolCents of an interval: the one with the
// smallest p * q, the nearer of two equally simple ones.
inline SimpleRatio simpleRatioNear(double cents, double tolCents)
{
    SimpleRatio best;
    int    bestProduct = INT_MAX;
    double bestErr     = 0.0;
    for (int q = 1; q <= kMaxRatioTerm; ++q)
        for (int p = q + 1; p <= kMaxRatioTerm && p * q <= kMaxRatioProduct; ++p) {
            if (std::gcd(p, q) != 1) continue;
            const double err = std::fabs(ratioCents(p, q) - cents);
            if (err > tolCents) continue;
            if (p * q < bestProduct || (p * q == bestProduct && err < bestErr)) {
                best = {p, q};
                bestProduct = p * q;
                bestErr = err;
            }
        }
    return best;
}

// The ratio an interval is exactly, as a scale built from ratios has them (16/15,
// 729/512), however complex: the continued-fraction convergent, terms up to 4096,
// that matches to a millionth of a cent. Stored ratios come back from cents that
// closely; an equal step, being irrational, does not.
inline SimpleRatio exactRatio(double cents)
{
    const double x = std::exp2(cents / 1200.0);
    long long p0 = 1, q0 = 0, p1 = (long long)std::floor(x), q1 = 1;
    double    f  = x - std::floor(x);
    for (int i = 0; i < 24; ++i) {
        if (p1 > 4096 || q1 > 4096) break;
        if (std::fabs(ratioCents((int)p1, (int)q1) - cents) < 1e-6) return {(int)p1, (int)q1};
        if (f < 1e-12) break;
        const double    inv = 1.0 / f;
        const long long a   = (long long)std::floor(inv);
        f = inv - a;
        const long long p2 = a * p1 + p0, q2 = a * q1 + q0;
        p0 = p1; q0 = q1; p1 = p2; q1 = q2;
    }
    return {};
}

// How near a step must be to a simple ratio to be labelled with it. Wide enough
// for the approximations each tuning is known by (31-EDO's fifth, 5.2 cents flat;
// Bohlen-Pierce's 5/3 and 9/5, 6.5), not for 12-TET's thirds (14 cents out).
inline constexpr double kRatioMatchCents = 7.5;

// The simple ratio tone n makes with the root, if it is near one. The interval is
// taken within the tuning's period when that is itself a simple ratio (an octave,
// Bohlen-Pierce's 3/1 tritave), measured up from the start of the note's group,
// which is then the root or one of its repeats. A tuning without such a period
// (the Carlos scales) is taken within the octave above the root, the root being
// where the base octave pins it. The root itself and its repeats have none.
// A scale built from ratios (a just scale, most .scl files) shows the ratio a step
// is exactly, however complex, before any simple one it is merely near.
inline SimpleRatio tuningRootRatio(const Tuning& t, int rootPitch, int n)
{
    const int    size   = tuningGroupSteps(t);
    const double period = tuningToneCents(t, size);
    double interval, range;
    if (simpleRatioNear(period, 0.5)) {
        interval = tuningToneCents(t, n) - tuningToneCents(t, (n / size) * size);
        range    = period;
    } else {
        const double root = tuningRootMidi0(rootPitch) + 12.0 * tuningBaseOctave(t);
        interval = std::fmod((tuningTonePitch(t, rootPitch, n) - root) * 100.0, 1200.0);
        if (interval < 0.0) interval += 1200.0;
        range = 1200.0;
    }
    if (interval < kRatioMatchCents || interval > range - kRatioMatchCents) return {};
    if (t.kind == Tuning::Kind::Scale)
        if (const SimpleRatio r = exactRatio(interval)) return r;
    return simpleRatioNear(interval, kRatioMatchCents);
}

// Parse the text of a Scala .scl file. On success fills `out` (kind Scale, named by
// the file's description, or `fallbackName` when that is blank) and returns true;
// otherwise sets `err`. UI thread only: it allocates.
inline bool parseScl(std::string_view text, const std::string& fallbackName,
                     Tuning& out, std::string& err)
{
    std::vector<std::string> lines;
    {
        std::string line;
        std::istringstream in{std::string(text)};
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && line[0] == '!') continue;   // comment
            lines.push_back(line);
        }
    }
    if (lines.size() < 2) { err = "The file has no scale in it."; return false; }

    auto trim = [](std::string s) {
        const char* ws = " \t";
        s.erase(0, s.find_first_not_of(ws));
        s.erase(s.find_last_not_of(ws) + 1);
        return s;
    };
    std::string desc = trim(lines[0]);
    char* end = nullptr;
    const std::string countStr = trim(lines[1]);
    long count = std::strtol(countStr.c_str(), &end, 10);
    if (end == countStr.c_str() || count < 1 || count > 1024) {
        err = "The note count is missing or out of range.";
        return false;
    }
    if ((long)lines.size() - 2 < count) {
        err = "The file lists fewer notes than its count says.";
        return false;
    }

    std::vector<double> cents;
    for (long i = 0; i < count; ++i) {
        std::string s = trim(lines[2 + i]);
        s = s.substr(0, s.find_first_of(" \t"));   // the value; anything after is a label
        if (s.empty()) { err = "Note " + std::to_string(i + 1) + " is blank."; return false; }
        double c;
        if (s.find('.') != std::string::npos) {
            c = std::strtod(s.c_str(), &end);
            if (*end) { err = "Note " + std::to_string(i + 1) + " is not a number: " + s; return false; }
        } else {
            const size_t slash = s.find('/');
            const std::string numS = s.substr(0, slash);
            const std::string denS = slash == std::string::npos ? "1" : s.substr(slash + 1);
            const double num = std::strtod(numS.c_str(), &end);
            const bool numOk = !*end;
            const double den = std::strtod(denS.c_str(), &end);
            if (!numOk || *end || num <= 0 || den <= 0) {
                err = "Note " + std::to_string(i + 1) + " is not a ratio: " + s;
                return false;
            }
            c = 1200.0 * std::log2(num / den);
        }
        cents.push_back(c);
    }
    if (cents.back() <= 0.0) { err = "The scale's period (its last note) must be above the root."; return false; }

    out = Tuning{};
    out.kind       = Tuning::Kind::Scale;
    out.hash       = "scl";
    out.name       = desc.empty() ? fallbackName : desc;
    out.cents      = std::move(cents);
    out.groupSteps = (int)out.cents.size();
    return true;
}

// Reads and parses a .scl file. The file's name, less its extension, names a scale
// whose description line is empty.
inline bool loadSclFile(const std::string& path, Tuning& out, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) { err = "the file could not be opened."; return false; }
    std::stringstream text;
    text << f.rdbuf();
    std::string base = path.substr(path.find_last_of("/\\") + 1);
    if (base.size() > 4 && base.compare(base.size() - 4, 4, ".scl") == 0)
        base.resize(base.size() - 4);
    return parseScl(text.str(), base, out, err);
}

// Whether two tunings are the same scale, whatever octave each is set to.
inline bool sameScale(const Tuning& a, const Tuning& b)
{
    return a.kind == b.kind && a.hash == b.hash && a.name == b.name &&
           a.stepCents == b.stepCents && a.groupSteps == b.groupSteps && a.cents == b.cents;
}

#endif
