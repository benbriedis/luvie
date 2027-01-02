// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "noteAuditioner.hpp"
#include "paramDefs.hpp"
#include "luvieDebug.hpp"
#include "port.hpp"
#include "portRegistry.hpp"
#include <FL/Fl.H>
#include <algorithm>
#include <cmath>
#include <cstdio>

void NoteAuditioner::sendNote(const std::string& portName, int ch, int midi, int velocity, bool on,
                              int32_t pitch79)
{
    if (midiSink) {
        const uint8_t m[3] = { static_cast<uint8_t>((on ? 0x90 : 0x80) | (ch & 0x0F)),
                               static_cast<uint8_t>(midi & 0x7F),
                               static_cast<uint8_t>(on ? (velocity & 0x7F) : 0) };
        midiSink(portName, m, 3);
        return;
    }
    if (!portReg || portName.empty()) return;
    Port* port = portReg->find(portName);
    if (!port) return;
    if (on && pitch79 >= 0) {
        const uint8_t m[3] = { static_cast<uint8_t>(0x90 | (ch & 0x0F)),
                               static_cast<uint8_t>(midi & 0x7F),
                               static_cast<uint8_t>(velocity & 0x7F) };
        port->rawPitched(m, 3, pitch79);
    }
    else if (on) port->noteOn(ch, midi, velocity);
    else         port->noteOff(ch, midi);
}

void NoteAuditioner::sendOff(const Pending* p)
{
    sendNote(p->portName, p->channel, p->pitch, 0, false);
}

NoteAuditioner::~NoteAuditioner()
{
    for (Pending* p : pending) {
        Fl::remove_timeout(offCb, p);
        sendOff(p);
        delete p;
    }
    // Held notes have no timeout to cancel, but they must not be left sounding.
    for (Pending* p : heldNotes) {
        sendOff(p);
        delete p;
    }
}

void NoteAuditioner::play(int instrumentId, int midi, int velocity, float seconds,
                          int32_t pitch79)
{
    if (!instrRoute || midi < 0 || midi > 127) return;
    MidiInstrRoute r = instrRoute(instrumentId);
    velocity = std::clamp(velocity, 1, 127);

    // Plugin mode has no local PortRegistry: sendNote hands it to the host.
    if (!midiSink && (!portReg || !portReg->find(r.portName))) return;
    sendNote(r.portName, r.channel0, midi, velocity, true, pitch79);

    auto* p = new Pending{this, r.portName, r.channel0, midi};
    pending.push_back(p);
    Fl::add_timeout(seconds, offCb, p);
}

const NoteAuditioner::Pending* NoteAuditioner::heldOn(const std::string& portName, int ch,
                                                      int pitch) const
{
    for (const Pending* p : heldNotes)
        if (p->pitch == pitch && p->channel == ch && p->portName == portName) return p;
    return nullptr;
}

void NoteAuditioner::noteOn(int instrumentId, int midi, int velocity, double pitch)
{
    if (!instrRoute || midi < 0 || midi > 127) return;
    // A second note-on for a pitch already sounding (a stuck key, or two sources
    // playing it) would otherwise leave the first one hanging: release it first.
    noteOff(instrumentId, midi);

    MidiInstrRoute r = instrRoute(instrumentId);
    velocity = std::clamp(velocity, 1, 127);

    Port* port = midiSink || !portReg ? nullptr : portReg->find(r.portName);
    if (!midiSink && !port) return;

    int     sent    = midi;
    int32_t pitch79 = -1;
    if (pitch >= 0.0) {
        sent = std::clamp((int)std::lround(pitch), 0, 127);
        if (port && port->midi2()) {
            pitch79 = (int32_t)std::clamp(std::lround(pitch * 512.0), 0L, 65535L);
            // Two notes can be nearest the same key. The exact pitch is what counts
            // here, so the second takes the closest key that is free.
            const int nearest = sent;
            for (int d = 1; d < 128 && heldOn(r.portName, r.channel0, sent); ++d) {
                if (nearest + d <= 127) sent = nearest + d;
                if (nearest - d >= 0 && heldOn(r.portName, r.channel0, sent)) sent = nearest - d;
            }
        }
    }
    // A MIDI 1.0 port has nowhere else to put it, so the key is struck again.
    if (heldOn(r.portName, r.channel0, sent)) sendNote(r.portName, r.channel0, sent, 0, false);
    sendNote(r.portName, r.channel0, sent, velocity, true, pitch79);
    heldNotes.push_back(new Pending{this, r.portName, r.channel0, sent, instrumentId, midi});
}

void NoteAuditioner::noteOff(int instrumentId, int midi)
{
    // Matched by instrument, not just pitch: one key can be sounding on several
    // instruments at once, and each is released on its own. The route to send the
    // note-off on is the one captured at note-on.
    for (int i = (int)heldNotes.size() - 1; i >= 0; i--) {
        Pending* p = heldNotes[i];
        if (p->key != midi || p->instrumentId != instrumentId) continue;
        heldNotes.erase(heldNotes.begin() + i);
        // Another key may still be holding the note this one was sent as.
        if (!heldOn(p->portName, p->channel, p->pitch)) sendOff(p);
        delete p;
        return;
    }
}

void NoteAuditioner::param(int instrumentId, int outCode, int value)
{
    if (!instrRoute) return;
    MidiInstrRoute r = instrRoute(instrumentId);
    uint8_t m[3];
    const int len = encodeParamMessage(outCode, r.channel0, value, m);
    if (midiSink) {
        midiSink(r.portName, m, len);
        return;
    }
    if (!portReg || r.portName.empty()) return;
    Port* port = portReg->find(r.portName);
    if (!port) return;
    port->raw(m, len);
}

void NoteAuditioner::passThrough(int instrumentId, const uint8_t* msg, int len)
{
    if (!instrRoute || len < 1 || len > 3) {
        if (luvieDebug())
            fprintf(stderr, "[luvie] passthru: dropped (%s)\n",
                    instrRoute ? "bad length" : "no instrument routing");
        return;
    }
    MidiInstrRoute r = instrRoute(instrumentId);

    uint8_t m[3] = {};
    for (int i = 0; i < len; i++) m[i] = msg[i];
    // The status byte's channel is the one thing that is not passed through: the
    // controller's channel is whatever it happens to be set to, and the instrument's
    // is where this has to land, exactly as param() and sendNote() do.
    m[0] = static_cast<uint8_t>((msg[0] & 0xF0) | (r.channel0 & 0x0F));
    if ((msg[0] & 0xF0) == 0xA0 && len >= 2)
        for (const Pending* p : heldNotes)
            if (p->key == m[1] && p->instrumentId == instrumentId) { m[1] = (uint8_t)p->pitch; break; }

    if (luvieDebug())
        fprintf(stderr, "[luvie] passthru: %02X %02X %02X -> instrument %d, "
                        "port \"%s\" ch %d (%s)\n",
                m[0], len > 1 ? m[1] : 0, len > 2 ? m[2] : 0, instrumentId,
                r.portName.c_str(), r.channel0 + 1,
                midiSink ? "plugin sink" : "port registry");

    if (midiSink) { midiSink(r.portName, m, len); return; }
    if (!portReg || r.portName.empty()) return;
    Port* port = portReg->find(r.portName);
    if (!port) {
        if (luvieDebug())
            fprintf(stderr, "[luvie] passthru: no open port named \"%s\"\n",
                    r.portName.c_str());
        return;
    }
    port->raw(m, len);
}

void NoteAuditioner::offCb(void* data)
{
    auto* p    = static_cast<Pending*>(data);
    auto* self = p->self;
    self->sendOff(p);
    auto& v = self->pending;
    v.erase(std::remove(v.begin(), v.end(), p), v.end());
    delete p;
}
