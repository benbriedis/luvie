// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef NOTE_AUDITIONER_HPP
#define NOTE_AUDITIONER_HPP

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class PortRegistry;

// Routing for an instrument's output: which port + 0-based channel.
struct MidiInstrRoute {
    std::string portName;
    int         channel0 = 0;
};

// Plays one-off audition notes — e.g. clicking a row label in a pattern editor.
// Sends note-on immediately and schedules the matching note-off after a wall-clock
// duration via an FLTK timeout. Routes through the same PortRegistry + instrument
// routing as playback, so a click sounds on the selected instrument's port.
class NoteAuditioner {
public:
    ~NoteAuditioner();

    void setPortRegistry(PortRegistry* r)                  { portReg = r; }
    void setInstrRoute(std::function<MidiInstrRoute(int)> r) { instrRoute = std::move(r); }

    // Alternative sink used when there is no local PortRegistry (LV2 plugin mode):
    // the message is emitted by the host instead, e.g. forwarded to the DSP's MIDI
    // out. (portName, bytes, len) — a complete channel message, channel included.
    // The port name is passed through so the sink can pick the right output,
    // exactly as the PortRegistry path does.
    using MidiSink = std::function<void(const std::string&, const uint8_t*, int)>;
    void setMidiSink(MidiSink s) { midiSink = std::move(s); }

    // Note-on to the instrument's port now; note-off after `seconds`. pitch79, if
    // given, is the note's exact pitch (Pitch 7.9), which a MIDI 2.0 port sends
    // with it; every other port just plays `midi`.
    void play(int instrumentId, int midi, int velocity, float seconds, int32_t pitch79 = -1);

    // Held notes, for MIDI input: the length is the player's, not a timeout's, so
    // these come in pairs rather than as one timed play(). A noteOn without its
    // noteOff is released by the destructor, as a timed one would be.
    // `midi` is the key played, which the noteOff names again. `pitch`, if given, is
    // where a retuned keyboard puts it, as a fractional MIDI note: it goes out on the
    // nearest key, with its exact pitch on a MIDI 2.0 port.
    void noteOn (int instrumentId, int midi, int velocity, double pitch = -1.0);
    void noteOff(int instrumentId, int midi);

    // A parameter value, sent straight through — how a bound MIDI-learn control is
    // heard as it moves. outCode is paramOutCode(): a CC number, kParamOutBend
    // (value 0-16383) or kParamOutPressure.
    void param(int instrumentId, int outCode, int value);

    // A message from the MIDI input forwarded verbatim to the instrument's port,
    // with only its channel rewritten to the route's. This is what controls Luvie
    // has no binding for take: unlike param(), the CC number is not remapped
    // through the instrument's parameters, so the synth sees what the controller actually sent and
    // its own MIDI learn can bind it. len is 1..3. The one exception is poly
    // aftertouch for a retuned note, which follows it to the key it was sent on.
    void passThrough(int instrumentId, const uint8_t* msg, int len);

private:
    struct Pending { NoteAuditioner* self; std::string portName; int channel; int pitch;
                     int instrumentId = -1;
                     int key = -1; };   // held notes: the key played; pitch is the one sent
    // Another held note sent on the same key of the same channel, or null.
    const Pending* heldOn(const std::string& portName, int ch, int pitch) const;
    static void offCb(void* data);
    void        sendOff(const Pending* p);
    void        sendNote(const std::string& portName, int ch, int midi, int velocity, bool on,
                         int32_t pitch79 = -1);

    PortRegistry*                      portReg = nullptr;
    std::function<MidiInstrRoute(int)> instrRoute;
    MidiSink                           midiSink;   // plugin-mode emission
    std::vector<Pending*>              pending;   // outstanding timeout payloads
    // Notes turned on by noteOn() and not yet turned off. Held separately from
    // `pending` because no timeout owns them — only a matching noteOff (or the
    // destructor) ends them.
    std::vector<Pending*>              heldNotes;
};

#endif
