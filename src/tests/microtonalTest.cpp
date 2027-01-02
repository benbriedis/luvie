// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

// Headless checks of microtonal harmony patterns and MIDI 2.0 output. No devices,
// no window; runs instantly.
//
//   - Tuning maths: 12-TET matches rowToMidi, and the equal-step and .scl tunings
//     give the pitches they should.
//   - The .scl parser reads cents, ratios and integers, and rejects bad files.
//   - The .kbm parser, and the pitches a pianoroll's keys get from a tuning and a map,
//     played back and played live.
//   - The UMP encoder's packets match ones worked out by hand from the spec.
//   - A pattern's tuning, and a port's MIDI 2.0 flag, survive a save and load.
//   - The song's custom scales: importing, refusing a duplicate, renaming a clash,
//     removing, undo, and a save and load.
//   - The engine sends a tuned note's exact pitch to a MIDI 2.0 port, gives two
//     notes that round to the same key different keys there, and leaves a MIDI 1.0
//     port's output as it always was.
//
// Usage: microtonal_test <fixture.json>

#include "cycleDriver.hpp"
#include "harmonyLabels.hpp"
#include "modern/accidentalText.hpp"
#include "noteAuditioner.hpp"
#include "liveTuning.hpp"
#include "loopManager.hpp"
#include "observablePattern.hpp"
#include "observableSong.hpp"
#include "timelineIO.hpp"
#include "tuning.hpp"
#include "ump.hpp"
#ifdef LUVIE_HAVE_NATIVE_UMP
#include "nativeUmpPort.hpp"
#include <libremidi/backends.hpp>
#include <libremidi/libremidi.hpp>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#endif
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const char* what)
{
    printf("  [%s] %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) failures++;
}

bool approx(double a, double b, double eps = 1e-6) { return std::fabs(a - b) < eps; }

void tuningMaths()
{
    printf("tuning maths\n");
    Tuning tet;   // 12-TET
    bool same = true;
    const int chromatic = chordIndexForHash("chrom1");
    for (int root = 0; root < 12; ++root)
        for (int n = 0; n < 60; ++n)
            if (!approx(tuningTonePitch(tet, root, n), rowToMidi(n, root, chromatic)))
                same = false;
    check(same, "12-TET pitches match the Chromatic scale's");

    Tuning edo17 = tuningFromBuiltin(builtinTunings[0]);
    check(edo17.groupSteps == 17, "17-EDO has 17 steps a group");
    // Root A (index 0) sits on MIDI 21. Step 17 is one octave up.
    check(approx(tuningTonePitch(edo17, 0, 0), 21.0), "17-EDO step 0 is the root");
    check(approx(tuningTonePitch(edo17, 0, 17), 33.0), "17-EDO step 17 is an octave up");
    check(approx(tuningTonePitch(edo17, 0, 5), 21.0 + 5 * 12.0 / 17), "17-EDO step 5");

    const Tuning bp = tuningFromBuiltin(builtinTunings[7]);
    check(approx(tuningToneCents(bp, 13), 1901.9550008653874), "Bohlen-Pierce repeats at the tritave");
    // Root A: some group of every tuning starts exactly on A4, tone 0 stays low but
    // playable, and an octave tuning keeps its old anchor (group 4).
    check(tuningAnchorGroup(edo17) == 4, "an octave tuning anchors on group 4");
    for (int i = 0; i < numBuiltinTunings; ++i) {
        const Tuning t = tuningFromBuiltin(builtinTunings[i]);
        const double anchor = tuningTonePitch(t, 0, tuningAnchorGroup(t) * t.groupSteps);
        const double low    = tuningTonePitch(t, 0, 0);
        if (!approx(anchor, 69.0) || low < 21.0 - 1e-9 || low > 69.0)
            check(false, (std::string(t.name) + " sits on A4").c_str());
    }
    check(approx(tuningTonePitch(bp, 0, tuningAnchorGroup(bp) * 13 + 13), 69.0 + 19.01955),
          "the next Bohlen-Pierce group is a tritave above A4");
    check(approx(tuningTonePitch(bp, 3, tuningAnchorGroup(bp) * 13), 60.0), "root C sits on C4");
    Tuning bp2 = bp;
    bp2.baseOctave = 2;
    check(approx(tuningTonePitch(bp2, 0, tuningAnchorGroup(bp2) * 13), 45.0), "base octave 2 puts A on A2");
    check(tuningTonePitch(bp2, 0, 0) >= 21.0 - 1e-9, "and tone 0 stays in range");
    bp2.baseOctave = kMaxBaseOctave;
    check(approx(tuningTonePitch(bp2, 0, tuningAnchorGroup(bp2) * 13), 117.0), "the top base octave");
    Tuning edo17b = edo17;
    edo17b.baseOctave = 2;
    bool same17 = true;
    for (int n = 0; n < 120; ++n)
        if (!approx(tuningTonePitch(edo17b, 0, n), tuningTonePitch(edo17, 0, n))) same17 = false;
    check(same17 && tuningRepeatsAtOctave(edo17) && !tuningRepeatsAtOctave(bp),
          "an octave tuning ignores the base octave");

    const Tuning edo7 = edoTuning(7);
    check(edo7.groupSteps == 7 && approx(edo7.stepCents, 1200.0 / 7) && edo7.hash == "edo:7",
          "a custom 7-EDO");
}

void sclParsing()
{
    printf(".scl parsing\n");
    const char* text =
        "! meantone.scl\n"
        "!\n"
        "Test scale\n"
        " 4\n"
        "!\n"
        " 193.157\n"
        " 5/4\n"
        " 3/2 fifth\n"
        " 2\n";
    Tuning t;
    std::string err;
    check(parseScl(text, "file", t, err), "a valid file parses");
    check(t.kind == Tuning::Kind::Scale && t.name == "Test scale" && t.groupSteps == 4,
          "it is named by its description and has four steps");
    check(approx(t.cents[0], 193.157), "a cents value");
    check(approx(t.cents[1], 1200.0 * std::log2(1.25)), "a ratio");
    check(approx(t.cents[2], 1200.0 * std::log2(1.5)), "a ratio with a label after it");
    check(approx(t.cents[3], 1200.0), "an integer is a ratio, its period");
    check(approx(tuningToneCents(t, 0), 0.0) && approx(tuningToneCents(t, 4), 1200.0) &&
          approx(tuningToneCents(t, 6), 1200.0 + t.cents[1]), "steps repeat at the period");

    check(!parseScl("desc\n3\n100.0\n", "f", t, err), "too few notes is refused");
    check(!parseScl("desc\nx\n", "f", t, err), "a missing count is refused");
    check(!parseScl("desc\n1\nabc\n", "f", t, err), "a bad pitch is refused");
    check(!parseScl("desc\n1\n-100.0\n", "f", t, err), "a period below the root is refused");
    check(parseScl("\n1\n2/1\n", "fallback", t, err) && t.name == "fallback",
          "a blank description falls back to the file name");
}

void keyMaps()
{
    printf("keyboard maps\n");
    const Tuning tet;
    const KeyMap standard;
    bool plain = true;
    for (int k = 0; k < 128; ++k) plain = plain && keyPitch(tet, standard, k) == k;
    check(plain && !keysRetuned(tet, standard), "12-TET with no map is the ordinary keyboard");

    // 13 steps to the tritave, from middle C, as a synth given only the scale has it.
    Tuning tri;
    std::string err;
    check(parseScl("Tritave\n13\n126.797\n253.594\n443.7895\n570.5865\n697.3835\n887.579\n"
                   "1014.376\n1141.173\n1331.3685\n1458.1655\n1584.9625\n1775.158\n3/1\n",
                   "f", tri, err), "a tritave scale parses");
    check(approx(keyPitch(tri, standard, 60), 60.0) && approx(keyPitch(tri, standard, 64), 65.705865) &&
          approx(keyPitch(tri, standard, 73), 60.0 + 19.01955, 1e-5) &&
          approx(keyPitch(tri, standard, 59), 60.0 + (1775.158 - 1901.955001) / 100.0, 1e-5),
          "with no map each key is the next step, from middle C");
    check(keyPitch(tri, standard, 127) < 0.0 && keyPitch(tri, standard, 0) < 0.0,
          "a key tuned out of range is silent");

    // White keys only, over a seven-step scale, tuned from A4.
    const char* white =
        "! white.kbm\n12\n0\n127\n60 ! middle\n69\n432.0\n7\n"
        "0\nx\n1\nx\n2\n3\nx\n4\nx\n5\nx\n6\n";
    const Tuning just = tuningFromBuiltin(builtinTunings[11]);
    KeyMap m;
    check(just.hash == "jimaj" && parseKbm(white, "white", m, err), "a map parses");
    const double a = 69.0 + 12.0 * std::log2(432.0 / 440.0);
    check(m.name == "white" && m.degrees.size() == 12 && m.middleKey == 60 && m.octaveDegree == 7,
          "its fields are read");
    check(approx(keyPitch(just, m, 69), a) &&
          approx(keyPitch(just, m, 60), a - 12.0 * std::log2(5.0 / 3.0)) &&
          approx(keyPitch(just, m, 72), a + 12.0 * std::log2(6.0 / 5.0)) &&
          approx(keyPitch(just, m, 48), a - 12.0 * std::log2(10.0 / 3.0)),
          "the keys play their degrees, tuned from the reference");
    check(keyPitch(just, m, 61) < 0.0, "an unmapped key is silent");

    KeyMap part;
    check(parseKbm("0\n48\n72\n60\n69\n432\n0\n", "p", part, err) &&
          approx(keyPitch(tet, part, 69), a) && keyPitch(tet, part, 73) == 73.0,
          "a map of no size moves only the keys in its range");
    check(parseKbm("3\r\n0\r\n127\r\n60\r\n60\r\n261.625565\r\n0\r\n0\r\n4\r\n", "s", part, err) &&
          part.degrees == std::vector<int>({0, 4, KeyMap::kUnmapped}),
          "keys a file stops short of are unmapped (and CRLF is fine)");
    check(!parseKbm("12\n0\n127\n60\n69\n", "f", part, err), "a short file is refused");
    check(!parseKbm("0\n0\n127\n60\n69\n-1\n0\n", "f", part, err), "a bad frequency is refused");
    check(!parseKbm("2\n0\n127\n60\n61\n440\n0\n0\nx\n", "f", part, err),
          "an unmapped reference key is refused");
    check(!parseKbm("1\n0\n127\n60\n60\n440\n0\nq\n", "f", part, err), "a bad degree is refused");
}

void noteMatching()
{
    printf("Note names for tuning steps\n");
    // Scientific pitch notation, as everywhere in Luvie: MIDI 60 reads C4.
    const int chrom = chordIndexForHash("chrom1");
    check(noteName(0, 0, chrom, true) == "A0" && noteName(48, 3, chrom, true) == "C4" &&
          noteName(48, 0, chrom, true) == "A4",
          "12-TET harmony rows are named by the pitch they play (C4 = MIDI 60)");
    check(rowToMidi(48, 3, chrom) == 60 && rowToMidi(48, 0, chrom) == 69, "and play it");
    check(tunedPitchName(60.0, true) == "C4" && tunedPitchName(63.06, false) == "Eb4" &&
          tunedPitchName(62.94, true) == "D#4",
          "within 20 cents it is the note, spelt by the sharp/flat setting");
    check(tunedPitchName(63.1564, true) == "D#4" && tunedPitchName(63.8631, true) == "E4" &&
          tunedPitchName(60.21, true) == "C4+" && tunedPitchName(59.79, true) == "C4\u2212",
          "pure thirds are plain, 21 cents is not");
    const char* minus = "\u2212";
    bool up = true;
    const char* want[] = {"A4", "A4+", "A#4-", "A#4", "A#4+", "B4-", "B4", "B4+", "C5-", "C5"};
    const double at[]  = {69.0, 69.3, 69.7, 70.0, 70.3, 70.7, 71.0, 71.3, 71.7, 72.0};
    for (int i = 0; i < 10; ++i) {
        std::string w = want[i];
        if (w.back() == '-') w.replace(w.size() - 1, 1, minus);
        up = up && tunedPitchName(at[i], true) == w;
    }
    check(up, "further off, the nearest note and which way");
    const Tuning q = tuningFromBuiltin(builtinTunings[3]);
    bool same = true;
    for (int n = 1; n < 24 * 9; n += 2) {
        const std::string nm = tunedPitchName(tuningTonePitch(q, 3, n), true);
        same = same && nm.back() == '+';
    }
    check(same, "a quarter tone is the note below raised, in every octave");

    using accidentalText::signAt;
    check(signAt("C#4", 1) && signAt("Bb4", 1) && !signAt("C4+", 2) && !signAt("C+", 1),
          "only sharps and flats are drawn as signs");
    // A name as the user typed it, its signs marked: S for a sharp, F for a flat.
    auto typed = [](const char* s) {
        std::string out;
        for (int i = 0; s[i]; ++i) {
            const char* sign = accidentalText::typedSignAt(s, i);
            out += !sign ? s[i] : sign == kSharpSvg ? 'S' : 'F';
        }
        return out;
    };
    check(typed("F#") == "FS" && typed("Bb") == "BF" && typed("Eb4") == "EF4" &&
          typed("low Bb, C#2") == "low BF, CS2" && typed("F#/Gb") == "FS/GF" &&
          typed("Bbb") == "BFF" && typed("A#4\u2212") == "AS4\u2212",
          "notes in a typed name get their signs");
    for (const char* s : {"Ebow", "Abbey", "Tom #2", "#1", "Bongo b", "CAb", "Sub", "Bbbb", "Bb\u00e9"})
        check(typed(s) == s, s);
    check(!signAt("Mixolydian", 2) && !signAt("Bebop", 2), "letters stay letters");
}

void justScales()
{
    printf("just intonation built-ins\n");
    auto find = [](const char* hash) {
        for (int i = 0; i < numBuiltinTunings; ++i)
            if (std::string(builtinTunings[i].hash) == hash) return i;
        return -1;
    };
    const char* hashes[] = {"jimaj", "ji5chr", "pyth12", "harm8"};
    const int   sizes[]  = {7, 12, 12, 8};
    bool ok = true;
    for (int k = 0; k < 4; ++k) {
        const int i = find(hashes[k]);
        if (i < 0) { ok = false; continue; }
        const Tuning t = tuningFromBuiltin(builtinTunings[i]);
        if (t.kind != Tuning::Kind::Scale || t.groupSteps != sizes[k] ||
            !approx(tuningToneCents(t, sizes[k]), 1200.0) || builtinTuningIndex(t) != i ||
            !tuningRepeatsAtOctave(t))
            ok = false;
    }
    check(ok, "each is a scale of the right size, repeating at the octave, and is found again");
    const Tuning maj = tuningFromBuiltin(builtinTunings[find("jimaj")]);
    check(approx(tuningToneCents(maj, 2), 1200.0 * std::log2(1.25)) &&
          approx(tuningTonePitch(maj, 0, 7 * 4 + 4), 69.0 + 12.0 * std::log2(1.5)),
          "just major: a pure third, and a pure fifth above A4");
    const Tuning harm = tuningFromBuiltin(builtinTunings[find("harm8")]);
    check(toneCentsText(harm, 3) == "11/8" && toneCentsText(harm, 6) == "7/4", "the harmonic series labels its 11/8 and 7/4");
    const Tuning pyth = tuningFromBuiltin(builtinTunings[find("pyth12")]);
    check(approx(tuningToneCents(pyth, 4), 1200.0 * std::log2(81.0 / 64.0)), "Pythagorean's 81/64 third");
    check(toneCentsText(pyth, 4) == "81/64" && toneCentsText(pyth, 6) == "729/512" && toneCentsText(pyth, 11) == "243/128",
          "a just scale shows its own ratios, however complex");
    const Tuning chr = tuningFromBuiltin(builtinTunings[find("ji5chr")]);
    check(toneCentsText(chr, 1) == "16/15" && toneCentsText(chr, 12 * 3 + 6) == "45/32", "16/15 and 45/32, in any octave");
    check(!exactRatio(700.0) && !exactRatio(1200.0 / 19 * 6) && !exactRatio(77.965),
          "equal steps are not taken for exact ratios");
}

void rowLabels()
{
    printf("row labels\n");
    const std::string c = "\u00a2";
    const Tuning edo31 = tuningFromBuiltin(builtinTunings[4]);
    check(toneCentsText(edo31, 0) == "0" + c && toneCentsText(edo31, 18) == "697" + c &&
          toneCentsText(edo31, 31 * 4 + 18) == "697" + c && toneCentsText(edo31, 18 - 31) == "697" + c,
          "equal steps show cents above the start of their group, near a ratio or not");
    Tuning mix;
    std::string err;
    parseScl("mix\n6\n100.0\n6561/4096\n701.955\n701.955001\n3/2\n2/1\n", "f", mix, err);
    check(toneCentsText(mix, 1) == "100" + c && toneCentsText(mix, 2) == "6561/4096" &&
          toneCentsText(mix, 3) == "702" + c && toneCentsText(mix, 4) == "702" + c &&
          toneCentsText(mix, 5) == "3/2" && toneCentsText(mix, 6) == "1/1",
          "a .scl step shows a ratio only if the file gives one");

    Pattern p{};
    auto next = [&p] { p.rowLabels = patternNextRowLabels(p); return p.rowLabels; };
    p.type = PatternType::PIANOROLL;
    check(next() == RowLabels::Numbers && next() == RowLabels::NoteNames,
          "an untuned pianoroll: names and MIDI numbers");
    p.tuning = edo31;
    check(next() == RowLabels::Cents && next() == RowLabels::Numbers && next() == RowLabels::NoteNames,
          "a tuned one: cents too");
    p.rowLabels = RowLabels::Cents;
    p.tuning = {};
    check(patternRowLabels(p) == RowLabels::NoteNames, "cents need a tuning");
    p.type = PatternType::HARMONY;
    p.rowLabels = RowLabels::Auto;
    check(patternNextRowLabels(p) == patternRowLabels(p), "an untuned harmony pattern has one choice");
    p.tuning = edo31;
    check(next() == RowLabels::Cents && next() == RowLabels::NoteNames, "a tuned one: names and cents");
    p.type = PatternType::DRUM;
    p.rowLabels = RowLabels::Auto;
    check(patternRowLabels(p) == RowLabels::Numbers && next() == RowLabels::NoteNames &&
          next() == RowLabels::Numbers, "drums are as they were");
}

void umpEncoding()
{
    printf("UMP encoding\n");
    check(ump::scaleUp(0, 7, 16) == 0 && ump::scaleUp(64, 7, 16) == 0x8000 &&
          ump::scaleUp(127, 7, 16) == 0xFFFF, "7 -> 16 bit min, centre and max");
    check(ump::scaleUp(100, 7, 16) == 0xC924, "7 -> 16 bit above the centre");
    check(ump::scaleUp(8192, 14, 32) == 0x80000000u && ump::scaleUp(16383, 14, 32) == 0xFFFFFFFFu,
          "14 -> 32 bit centre and max");

    const int32_t p79 = ump::pitch79(64.25);
    check(p79 == 64 * 512 + 128, "Pitch 7.9 of 64.25");
    ump::Packet on = ump::noteOn(2, 64, 100, p79);
    check(on.w[0] == 0x40924003u && on.w[1] == (0xC9240000u | uint32_t(p79)),
          "Note On with a Pitch 7.9 attribute");
    ump::Packet plain = ump::noteOn(2, 64, 100);
    check(plain.w[0] == 0x40924000u && plain.w[1] == 0xC9240000u, "Note On with no attribute");

    ump::Translator tr;
    ump::Packet pk;
    const uint8_t off[3] = {0x92, 64, 0};
    check(tr.translate(off, 3, -1, pk) && pk.w[0] == 0x40824000u, "velocity 0 is a Note Off");

    const uint8_t bankMsb[3] = {0xB0, 0, 1}, bankLsb[3] = {0xB0, 32, 2}, prog[2] = {0xC0, 5};
    check(!tr.translate(bankMsb, 3, -1, pk) && !tr.translate(bankLsb, 3, -1, pk),
          "bank select is held");
    check(tr.translate(prog, 2, -1, pk) && pk.w[0] == 0x40C00001u && pk.w[1] == 0x05000102u,
          "and folded into the Program Change");

    const uint8_t bend[3] = {0xE1, 0x00, 0x40};
    check(tr.translate(bend, 3, -1, pk) && pk.w[0] == 0x40E10000u && pk.w[1] == 0x80000000u,
          "pitch bend centre");
    const uint8_t cc[3] = {0xB3, 74, 127};
    check(tr.translate(cc, 3, -1, pk) && pk.w[0] == 0x40B34A00u && pk.w[1] == 0xFFFFFFFFu,
          "a CC at full scale");

    // RPN 0 (pitch bend sensitivity) = 48 semitones, as one Registered Controller.
    const uint8_t r1[3] = {0xB0, 101, 0}, r2[3] = {0xB0, 100, 0}, d[3] = {0xB0, 6, 48};
    tr.translate(r1, 3, -1, pk);
    tr.translate(r2, 3, -1, pk);
    check(tr.translate(d, 3, -1, pk) && pk.w[0] == 0x40200000u &&
          pk.w[1] == ump::scaleUp(48 << 7, 14, 32), "an RPN becomes a Registered Controller");
}

bool loadFixture(const char* path, AppState& st)
{
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return f && appStateFromJsonString(ss.str(), st);
}

Pattern* findPattern(Timeline& tl, int id)
{
    for (auto& p : tl.patterns) if (p.id == id) return &p;
    return nullptr;
}

void roundTrip(const AppState& base)
{
    printf("save and load\n");
    AppState st = base;
    Pattern* a = findPattern(st.timeline, 3);
    Pattern* b = findPattern(st.timeline, 26);
    if (!a || !b) { check(false, "fixture has patterns 3 and 26"); return; }
    a->tuning = tuningFromBuiltin(builtinTunings[0]);
    std::string err;
    parseScl("Test\n2\n300.0\n3/1\n", "f", b->tuning, err);
    b->tuning.baseOctave = 2;   // a tritave scale, so the octave counts
    st.jackOutputs[0].backend = MidiBackend::Jack;
    st.jackOutputs[0].midi2   = true;

    AppState back;
    check(appStateFromJsonString(appStateToJsonString(st), back), "the song reloads");
    const Pattern* a2 = findPattern(back.timeline, 3);
    const Pattern* b2 = findPattern(back.timeline, 26);
    check(a2 && a2->tuning == a->tuning, "an equal-step tuning survives");
    check(b2 && b2->tuning == b->tuning, "an imported .scl tuning survives, in full");
    bool untouched = true;
    for (const auto& p : back.timeline.patterns)
        if (p.id != 3 && p.id != 26 && !p.tuning.isTwelveTet()) untouched = false;
    check(untouched, "other patterns stay 12-TET");
    check(!back.jackOutputs.empty() && back.jackOutputs[0].midi2, "a MIDI 2.0 port survives");
    check(back.jackOutputs.size() < 2 || !back.jackOutputs[1].midi2, "a MIDI 1.0 port stays one");

    // A Native MIDI 2 port keeps both halves of its type.
    if (st.jackOutputs.size() >= 3) {
        st.jackOutputs[2].backend = MidiBackend::Native;
        st.jackOutputs[2].midi2   = true;
        AppState back3;
        check(appStateFromJsonString(appStateToJsonString(st), back3) &&
              back3.jackOutputs.size() >= 3 &&
              back3.jackOutputs[2].backend == MidiBackend::Native && back3.jackOutputs[2].midi2,
              "a Native MIDI 2 port survives");
        st.jackOutputs[2].backend = MidiBackend::Jack;
        st.jackOutputs[2].midi2   = false;
    }

    // A built-in just scale is a list of ratios, saved like an import.
    int ji = -1;
    for (int i = 0; i < numBuiltinTunings; ++i)
        if (std::string(builtinTunings[i].hash) == "ji5chr") ji = i;
    a->tuning = tuningFromBuiltin(builtinTunings[ji]);
    AppState back2;
    check(appStateFromJsonString(appStateToJsonString(st), back2), "the song reloads again");
    const Pattern* a3 = findPattern(back2.timeline, 3);
    check(a3 && a3->tuning == a->tuning && builtinTuningIndex(a3->tuning) == ji,
          "a built-in just scale survives, and is still the built-in");
}

// The engine under a fake clock, capturing what it emits.
struct Ev { int64_t frame; uint8_t d[3]; int32_t pitch79; };

class TestDriver : public CycleDriver {
public:
    TestDriver() : CycleDriver(48000.0, 8192) {}
    void attach() { attachRt(true); }
    void cycle(int64_t frame, int n, bool rolling)
    {
        events.clear();
        runCycle({frame, n, rolling, false});
        for (const auto& e : events)
            if (e.port == 0)
                out.push_back({frame + e.frame, {e.data[0], e.data[1], e.data[2]}, e.pitch79});
    }
    std::vector<Ev> out;
protected:
    int resolvePort(const std::string& name) override { return name == "inst1" ? 0 : 1; }
};

// Render the fixture with pattern 3 replaced by a 17-EDO pair of notes on beat 0.
// Steps 5 and 6 (353 and 424 cents above the root) both round to the key four
// semitones up.
// `edit`, if given, sets up the pattern instead.
std::vector<Ev> renderTuned(const AppState& base, bool midi2, void (*edit)(Pattern&) = nullptr)
{
    AppState st = base;
    for (auto& p : st.timeline.patterns) p.notes.clear(), p.drumNotes.clear(), p.paramLanes.clear();
    Pattern* pat = findPattern(st.timeline, 3);
    if (edit) edit(*pat);
    else {
        pat->tuning    = tuningFromBuiltin(builtinTunings[0]);
        pat->rootPitch = 3;   // C
        pat->notes.push_back({1000, 17 * 3 + 5, 0.0f, 2.0f, 0.8f});
        pat->notes.push_back({1001, 17 * 3 + 6, 0.0f, 2.0f, 0.8f});
    }

    auto song = std::make_unique<ObservableSong>(120.0f, 4, 4);
    LoopManager loopMgr;
    TestDriver drv;
    std::vector<Sequencer::InstrumentRouting> routings;
    for (const auto& ci : st.jackInstruments)
        routings.push_back({ci.id, ci.portName, ci.midiChannel,
                            ci.programNumber, ci.bankMsb, ci.bankLsb,
                            midi2 && ci.portName == "inst1"});
    drv.setInstruments(routings);
    drv.setTimeline(song.get());
    drv.setLoopManager(&loopMgr);
    song->loadTimeline(st.timeline);
    drv.attach();
    int64_t f = 0;
    for (; f < 48000 * 12; f += 512) drv.cycle(f, 512, true);
    drv.cycle(f, 512, false);
    return drv.out;
}

// A pattern moved into a non-octave tuning keeps each note in its octave: the
// root's octave goes to the group holding the root, its neighbours follow.
void tuningConversion(const AppState& base)
{
    printf("converting between tunings\n");
    AppState st = base;
    Pattern* p0 = findPattern(st.timeline, 3);
    if (!p0) { check(false, "fixture has pattern 3"); return; }
    p0->rootPitch = 0;   // A
    p0->chordHash = "chrom1";
    p0->tuning    = {};
    p0->notes.clear();
    p0->notes.push_back({1000, 4 * 12 + 3, 0.0f, 1.0f, 0.8f});   // C5: octave 4, step 3
    p0->notes.push_back({1001, 2 * 12 + 0, 1.0f, 1.0f, 0.8f});   // A2: octave 2, step 0
    p0->notes.push_back({1002, 1 * 12 + 0, 2.0f, 1.0f, 0.8f});   // A1: octave 1, step 0

    ObservableSong song(120.0f, 4, 4);
    song.loadTimeline(st.timeline);
    ObservablePattern obs(&song);
    auto pat   = [&]() -> const Pattern& { return *song.patternById(3); };
    auto pitch = [&](int i) { return patternNotePitch(pat(), pat().notes[i], chordIndexForHash("chrom1")); };
    const int chromSteps = chordDefForHash("chrom1").size;

    const Tuning bp = tuningFromBuiltin(builtinTunings[7]);
    obs.changePatternHarmony(3, 0, "chrom1", true, bp);
    check(pat().notes[0].row == 2 * 13 + 3, "into Bohlen-Pierce: octave 4 goes to the root's group (2)");
    check(approx(pitch(0), 69.0 + 3 * 1901.9550008653874 / 1300.0), "and step 3 stays step 3 above A4");
    check(pat().notes[1].row == 0 && pat().notes[2].row == 0,
          "octave 2 goes two groups down; octave 1 has no group left and stops at the lowest");

    obs.changePatternHarmony(3, 0, "chrom1", true, Tuning{});
    check(pat().notes[0].row == 4 * chromSteps + 3 && pat().notes[1].row == 2 * chromSteps,
          "and back again to the same notes");

    const Tuning alpha = tuningFromBuiltin(builtinTunings[8]);
    obs.changePatternHarmony(3, 0, "chrom1", true, alpha);
    check(pat().notes[0].row == 4 * 15 + 3 && approx(pitch(0), 69.0 + 3 * 0.77965),
          "into Carlos alpha, whose root group is group 4 already");

    Tuning bp6 = bp;
    bp6.baseOctave = 6;
    obs.changePatternHarmony(3, 0, "chrom1", true, bp);
    obs.changePatternHarmony(3, 0, "chrom1", true, bp6);
    check(pat().notes[0].row == 1 * 13 + 3,
          "a new base octave keeps the note's octave number (6 + group 1 - root group 3 = 4)");
    obs.changePatternHarmony(3, 0, "chrom1", true, Tuning{});
    check(pat().notes[0].row == 4 * chromSteps + 3, "and 12-TET finds it in octave 4 again");
}

void engineOutput(const AppState& base)
{
    printf("engine output\n");
    const double rootMidi0 = tuningRootMidi0(3);   // C
    const double p5 = rootMidi0 + 3 * 12 + 5 * 12.0 / 17;
    const double p6 = rootMidi0 + 3 * 12 + 6 * 12.0 / 17;

    auto ons = [](const std::vector<Ev>& evs) {
        std::vector<Ev> r;
        for (const auto& e : evs)
            if ((e.d[0] & 0xF0) == 0x90 && e.d[2] > 0) r.push_back(e);
        return r;
    };

    const std::vector<Ev> m2 = renderTuned(base, true);
    const std::vector<Ev> on2 = ons(m2);
    check(on2.size() >= 2, "MIDI 2.0: both notes sound");
    if (on2.size() >= 2) {
        check(on2[0].frame == on2[1].frame, "MIDI 2.0: together");
        check(on2[0].pitch79 == ump::pitch79(p5) && on2[1].pitch79 == ump::pitch79(p6),
              "MIDI 2.0: each carries its exact pitch");
        check(on2[0].d[1] == (int)std::lround(p5) && on2[1].d[1] != on2[0].d[1] &&
              std::abs(on2[1].d[1] - on2[0].d[1]) == 1,
              "MIDI 2.0: the second gets the nearest free key");
        bool cut = false;
        for (const auto& e : m2)
            if ((e.d[0] & 0xF0) == 0x80 && e.frame <= on2[1].frame && e.d[1] == on2[0].d[1])
                cut = true;
        check(!cut, "MIDI 2.0: neither cuts the other off");
        int offs = 0;
        for (const auto& e : m2)
            if ((e.d[0] & 0xF0) == 0x80 && (e.d[1] == on2[0].d[1] || e.d[1] == on2[1].d[1])) offs++;
        check(offs >= 2, "MIDI 2.0: both are released on the keys they started on");
    }

    const std::vector<Ev> m1 = renderTuned(base, false);
    const std::vector<Ev> on1 = ons(m1);
    check(on1.size() >= 2 && on1[0].d[1] == on1[1].d[1], "MIDI 1.0: both play the nearest key");
    check(on1.size() >= 2 && on1[0].pitch79 < 0 && on1[1].pitch79 < 0,
          "MIDI 1.0: no exact pitch is sent");

    // A pianoroll pattern: keys 60 and 65 in 17-EDO, and one its map leaves out.
    const std::vector<Ev> pr = ons(renderTuned(base, true, [](Pattern& p) {
        p.type   = PatternType::PIANOROLL;
        p.tuning = tuningFromBuiltin(builtinTunings[0]);
        std::string err;
        parseKbm("6\n0\n127\n60\n60\n261.6255653\n6\n0\n1\nx\n3\n4\n5\n", "gap", p.keyMap, err);
        p.notes.push_back({1000, 60, 0.0f, 1.0f, 0.8f});
        p.notes.push_back({1001, 62, 1.0f, 1.0f, 0.8f});
        p.notes.push_back({1002, 65, 2.0f, 1.0f, 0.8f});
    }));
    bool tuned = pr.size() >= 2;
    for (const auto& e : pr)
        tuned = tuned && (e.pitch79 == ump::pitch79(60.0) || e.pitch79 == ump::pitch79(60 + 5 * 12.0 / 17));
    check(tuned && pr[0].pitch79 != pr[1].pitch79,
          "a tuned pianoroll's keys go out at their pitches, its silent key not at all");
    const std::vector<Ev> pl = ons(renderTuned(base, true, [](Pattern& p) {
        p.type = PatternType::PIANOROLL;
        p.notes.push_back({1000, 62, 0.0f, 1.0f, 0.8f});
    }));
    check(!pl.empty() && pl[0].d[1] == 62 && pl[0].pitch79 < 0, "an untuned one is as it always was");

    AppState baroque = base;
    baroque.timeline.concertPitch = 415.0;
    const double shift = 12.0 * std::log2(415.0 / 440.0);
    auto key62 = [](Pattern& p) {
        p.type = PatternType::PIANOROLL;
        p.notes.push_back({1000, 62, 0.0f, 1.0f, 0.8f});
    };
    std::vector<Ev> cp = ons(renderTuned(baroque, true, key62));
    check(!cp.empty() && cp[0].pitch79 == ump::pitch79(62 + shift) && cp[0].d[1] == 61,
          "concert pitch moves an untuned pianoroll");
    cp = ons(renderTuned(baroque, false, key62));
    check(!cp.empty() && cp[0].d[1] == 61 && cp[0].pitch79 < 0, "to the nearest key on MIDI 1.0");
    cp = ons(renderTuned(baroque, true));
    check(cp.size() >= 2 && cp[0].pitch79 == ump::pitch79(p5 + shift), "and a tuned harmony pattern");
    for (auto& i : baroque.timeline.instruments) i.isDrum = true;
    cp = ons(renderTuned(baroque, true, key62));
    check(!cp.empty() && cp[0].d[1] == 62 && cp[0].pitch79 < 0, "but not a drumkit");
}

// The key a pianoroll pattern's tuning starts on, and the song's concert pitch.
void rootsAndConcertPitch(const AppState& base)
{
    printf("roots and concert pitch\n");
    const Tuning edo17 = tuningFromBuiltin(builtinTunings[0]);
    const KeyMap d     = standardKeyMap(62);
    check(standardKeyMap(60) == KeyMap{}, "the usual root is middle C");
    check(std::fabs(keyPitch(edo17, d, 62) - 62.0) < 1e-9 &&
          std::fabs(keyPitch(edo17, d, 63) - (62.0 + 12.0 / 17)) < 1e-9 && keyTone(edo17, d, 62) == 0,
          "another root keeps its pitch and starts the scale");
    check(!keysRetuned(Tuning{}, d) && keyPitch(Tuning{}, d, 65) == 65.0, "12-TET has no use for one");

    KeyMap map;
    std::string err;
    parseKbm("0\n10\n100\n60\n69\n432\n0\n", "m", map, err);
    check(std::fabs(keyPitch(edo17, d, 62, -1.0) - 61.0) < 1e-9 &&
          keyPitch(Tuning{}, KeyMap{}, 60, 0.5) == 60.5, "concert pitch moves keys");
    check(keyPitch(edo17, map, 69, -1.0) == keyPitch(edo17, map, 69) &&
          keyPitch(edo17, map, 5, 0.5) == 5.5, "but not those an imported map tunes");
    check(keyPitch(Tuning{}, KeyMap{}, 127, 0.5) == 127.0 && keyPitch(Tuning{}, KeyMap{}, 0, -1.0) == 0.0,
          "and silences none");

    AppState st = base, back;
    st.timeline.concertPitch = 415.3;
    Pattern* p = findPattern(st.timeline, 3);
    p->type = PatternType::PIANOROLL; p->tuning = edo17; p->keyMap = d;
    check(appStateFromJsonString(appStateToJsonString(st), back) &&
          back.timeline.concertPitch == 415.3 && findPattern(back.timeline, 3)->keyMap == d,
          "both are saved with the song");
    check(base.timeline.concertPitch == 440.0, "a song from before has 440 Hz");

    ObservableSong song(120.0f, 4, 4);
    song.setConcertPitch(442.0);
    check(song.get().concertPitch == 442.0, "it can be set");
    song.undo();
    check(song.get().concertPitch == 440.0, "and undone");
}

// An instrument's transposition: plain keys, whatever they are tuned to.
void transposing(const AppState& base)
{
    printf("transposing an instrument's keys\n");
    check(transposedKey(40, 0, 0) == 40 && transposedKey(40, 2, 0) == 64 &&
          transposedKey(40, 1, 1) == 53 && transposedKey(40, -1, -2) == 26, "octaves and notes add up");
    check(transposedKey(3, -1, 0) == -1 && transposedKey(127, 0, 1) == -1 &&
          transposedKey(0, 0, 0) == 0 && transposedKey(115, 1, 0) == 127, "past either end there is no key");

    AppState st = base, back;
    JackInstrument a, b;
    a.id = 1; a.name = "a"; a.transposeOctaves = 2;  a.transposeNotes = -3;
    b.id = 2; b.name = "b"; b.transposeOctaves = 99; b.transposeNotes = -99;
    st.jackInstruments = {a, b};
    check(appStateFromJsonString(appStateToJsonString(st), back) && back.jackInstruments.size() == 2 &&
          back.jackInstruments[0].transposeOctaves == 2 && back.jackInstruments[0].transposeNotes == -3,
          "it is saved with the instrument");
    check(back.jackInstruments[1].transposeOctaves == kMaxTransposeOctaves &&
          back.jackInstruments[1].transposeNotes == -kMaxTransposeNotes, "and kept within what is offered");
}

// Which pattern's tuning each instrument is played in: a piano (1) and a bass (2) on
// two halves of one keyboard.
void liveTunings()
{
    printf("live tuning per instrument\n");
    Timeline tl;
    auto add = [&tl](int id, PatternType type, int instr) {
        Pattern p{};
        p.id = id; p.type = type; p.instrumentId = instr;
        tl.patterns.push_back(p);
        Track t{};
        Lane  l{};
        l.id = id + 100; l.patternId = id;
        t.lanes.push_back(l);
        tl.tracks.push_back(t);
    };
    add(10, PatternType::PIANOROLL, 1);
    add(11, PatternType::PIANOROLL, 1);
    add(12, PatternType::HARMONY, 1);
    add(20, PatternType::PIANOROLL, 2);
    LiveTuning live;
    int armed = 0;
    auto show = [&](int track) {
        tl.selectedTrackIndex = track;
        tl.selectedLaneId = tl.tracks[track].lanes[0].id;
        live.update(tl);
    };
    auto pat = [&](int instr) {
        const Pattern* p = live.patternFor(tl, instr, [&](int id) { return id == armed; });
        return p ? p->id : 0;
    };
    show(3);
    check(pat(2) == 20 && pat(1) == 10, "with the bass's pattern shown, the piano uses its first");
    show(1);
    check(pat(1) == 11 && pat(2) == 20, "the pattern shown is its instrument's");
    show(3);
    check(pat(1) == 11, "and stays so when the bass's is shown instead");
    armed = 10;
    check(pat(1) == 10, "one recording comes first");
    armed = 0;
    show(2);
    check(pat(1) == 0, "a harmony pattern shown leaves keys as they are");
    show(1); show(3);
    tl.patterns.erase(tl.patterns.begin() + 1);
    check(pat(1) == 10, "a deleted pattern is forgotten");
    check(pat(3) == 0, "an instrument with no pianoroll pattern has no tuning");
    live.reset(tl);
    check(pat(1) == 10 && pat(2) == 20, "a newly loaded song starts afresh");
}

// Keys played live through a retuned keyboard, on a port that only speaks MIDI 1.0.
void livePlaying()
{
    printf("live playing\n");
    std::vector<std::vector<int>> out;
    {
        NoteAuditioner a;
        a.setInstrRoute([](int) { return MidiInstrRoute{"p", 2}; });
        a.setMidiSink([&](const std::string&, const uint8_t* d, int n) {
            out.push_back(std::vector<int>(d, d + n));
        });
        using V = std::vector<std::vector<int>>;
        a.noteOn(1, 64, 100, 65.706);
        a.noteOff(1, 64);
        check(out == V({{0x92, 66, 100}, {0x82, 66, 0}}), "a key sounds and ends on the nearest note");
        out.clear();
        a.noteOn(1, 60, 100, 60.1);
        a.noteOn(1, 61, 90, 60.4);
        const uint8_t touch[3] = {0xA0, 61, 50};
        a.passThrough(1, touch, 3);
        a.noteOff(1, 60);
        check(out == V({{0x92, 60, 100}, {0x82, 60, 0}, {0x92, 60, 90}, {0xA2, 60, 50}}),
              "letting one of two keys on the same note go leaves the other sounding");
        a.noteOff(1, 61);
        check(out.size() == 5 && out.back() == std::vector<int>({0x82, 60, 0}), "until it goes too");
        out.clear();
        a.noteOn(1, 60, 100);
        a.noteOff(1, 60);
        check(out == V({{0x92, 60, 100}, {0x82, 60, 0}}), "an untuned key is as it always was");
    }
}

} // namespace

// A Native MIDI 2 port, end to end: it opens on the system's MIDI 2.0 layer, and a
// MIDI 2.0 listener there gets its notes with their exact pitch. Skipped where the
// system has none (a CI machine without the ALSA sequencer), but the port must then
// say why.
void nativeUmpOutput()
{
#ifdef LUVIE_HAVE_NATIVE_UMP
    printf("native MIDI 2.0 port\n");
    NativeUmpPort port("luvie-test-out");
    if (!port.ok()) {
        check(!port.why().empty(), "a port that cannot open says why");
        printf("  (skipped: %s)\n", port.why().c_str());
        return;
    }
    libremidi::observer_configuration oc;
    oc.track_virtual = true;   // by default only hardware ports are listed
#if defined(__APPLE__)
    namespace backend = libremidi::coremidi_ump;
#elif defined(_WIN32)
    namespace backend = libremidi::winmidi;
#else
    namespace backend = libremidi::alsa_seq_ump;
#endif
    libremidi::observer obs{oc, backend::observer_configuration{}};
    const libremidi::input_port* src = nullptr;
    const auto ports = obs.get_input_ports();
    for (const auto& p : ports)
        if (p.port_name.find("luvie-test-out") != std::string::npos) src = &p;
    check(src != nullptr, "the port shows up on the system");
    if (!src) return;

    std::mutex m;
    std::condition_variable cv;
    std::vector<uint32_t> got;
    libremidi::ump_input_configuration conf;
    conf.on_message = [&](const libremidi::ump& u) {
        std::lock_guard<std::mutex> lk(m);
        got.push_back(u.data[0]);
        got.push_back(u.data[1]);
        cv.notify_all();
    };
    libremidi::midi_in in{conf, backend::input_configuration{}};
    check(in.open_port(*src) == stdx::error{}, "a listener connects to it");
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const int32_t p79 = ump::pitch79(60.25);
    const uint8_t on[3] = {0x92, 60, 100};
    port.rawPitched(on, 3, p79);
    std::unique_lock<std::mutex> lk(m);
    cv.wait_for(lk, std::chrono::seconds(2), [&] { return got.size() >= 2; });
    const ump::Packet want = ump::noteOn(2, 60, 100, p79);
    check(got.size() >= 2 && got[0] == want.w[0] && got[1] == want.w[1],
          "a note arrives as a MIDI 2.0 note-on carrying its exact pitch");
    lk.unlock();

    port.rename("luvie-test-renamed");
    check(port.ok(), "the port survives a rename");
    bool renamed = false;
    for (const auto& p : obs.get_input_ports())
        if (p.port_name.find("luvie-test-renamed") != std::string::npos) renamed = true;
    check(renamed, "the port shows up under its new name");
#endif
}

void customScales(const AppState& base)
{
    printf("custom scales\n");
    ObservableSong song(120.0f, 4, 4);
    Tuning a, b, a2;
    std::string err;
    parseScl("Ptolemy\n3\n9/8\n5/4\n2/1\n", "f", a, err);
    parseScl("Ptolemy\n2\n300.0\n3/1\n", "f", b, err);   // same name, another scale
    a2 = a;
    a2.baseOctave = 2;
    check(song.addCustomScale(a) == 0, "a scale is imported");
    check(song.addCustomScale(a2) < 0, "the same scale again is refused");
    check(song.addCustomScale(b) == 1, "another scale is imported");
    const auto& scales = song.get().customScales;
    check(scales.size() == 2 && scales[0].name == "Ptolemy" && scales[1].name == "Ptolemy (2)",
          "a clashing name gets a number");
    check(sameScale(scales[0], a2), "a scale matches its own import, whatever its octave");
    song.removeCustomScale(0);
    check(scales.size() == 1 && scales[0].name == "Ptolemy (2)", "a scale is removed");
    song.undo();
    check(scales.size() == 2 && scales[0].name == "Ptolemy", "and the removal undone");

    KeyMap k1, k2;
    parseKbm("0\n0\n127\n60\n69\n432\n0\n", "map", k1, err);
    parseKbm("2\n1\n126\n61\n61\n300\n5\n0\nx\n", "map", k2, err);
    KeyMap again = k1;
    again.name = "other";
    const auto& maps = song.get().customKeyMaps;
    check(song.addCustomKeyMap(k1) == 0 && song.addCustomKeyMap(again) < 0 &&
          song.addCustomKeyMap(k2) == 1 && maps[1].name == "map (2)",
          "keyboard maps import the same way");
    song.removeCustomKeyMap(0);
    check(maps.size() == 1, "a keyboard map is removed");
    song.undo();
    check(maps.size() == 2, "and the removal undone");

    AppState st = base, back;
    st.timeline.customScales  = scales;
    st.timeline.customKeyMaps = maps;
    Pattern* roll = findPattern(st.timeline, 3);
    roll->type   = PatternType::PIANOROLL;
    roll->tuning = scales[1];
    roll->keyMap = maps[1];
    roll->rowLabels = RowLabels::Cents;
    check(appStateFromJsonString(appStateToJsonString(st), back) &&
          back.timeline.customScales.size() == 2 &&
          sameScale(back.timeline.customScales[0], scales[0]) &&
          sameScale(back.timeline.customScales[1], scales[1]),
          "the song's scales survive a save and load");
    const Pattern* rolled = findPattern(back.timeline, 3);
    check(back.timeline.customKeyMaps == maps && rolled && rolled->keyMap == maps[1] &&
          rolled->rowLabels == RowLabels::Cents &&
          sameScale(rolled->tuning, scales[1]),
          "so do its keyboard maps, and a pianoroll's tuning and map");
    {
        ObservableSong s2(120.0f, 4, 4);
        s2.loadTimeline(back.timeline);
        ObservablePattern op(&s2);
        const Pattern* copy = s2.patternById(op.copyPattern(3));
        check(copy && copy->keyMap == maps[1] && copy->tuning == rolled->tuning, "and a copy has both");
        op.setPianorollTuning(3, {});
        op.setPianorollKeyMap(3, {});
        check(!patternIsTuned(*s2.patternById(3)), "and they can be set back to standard");
        s2.undo();
        check(s2.patternById(3)->keyMap == maps[1] && s2.patternById(3)->tuning.isTwelveTet(),
              "each undone on its own");
    }
    AppState none;
    check(appStateFromJsonString(appStateToJsonString(base), none) &&
          none.timeline.customScales.empty(), "a song with none loads with none");
}

int main(int argc, char** argv)
{
    tuningMaths();
    sclParsing();
    keyMaps();
    liveTunings();
    livePlaying();
    noteMatching();
    rowLabels();
    justScales();
    umpEncoding();
    nativeUmpOutput();
    AppState base;
    if (argc < 2 || !loadFixture(argv[1], base)) {
        printf("usage: microtonal_test <fixture.json>\n");
        return 2;
    }
    roundTrip(base);
    transposing(base);
    rootsAndConcertPitch(base);
    customScales(base);
    tuningConversion(base);
    engineOutput(base);
    printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
