// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "port.hpp"
#include "ump.hpp"
#include <memory>
#include <mutex>
#include <string>

namespace libremidi { class midi_out; }

// A "Native MIDI 2" output: a virtual MIDI 2.0 (UMP) port on the platform's own MIDI
// layer, made with libremidi. On Linux that is the ALSA sequencer, the way StageHand
// and other MIDI 2.0 programs take MIDI 2.0 from outside; on macOS it is a CoreMIDI
// virtual source created for the MIDI 2.0 protocol; on Windows it is a Windows MIDI
// Services virtual device.
//
// Luvie's engines speak MIDI 1.0 bytes plus a note-on's exact pitch; this port turns
// each message into a MIDI 2.0 packet with ump::Translator, as a Jack MIDI 2 port does
// on JACK's RT thread, so notes carry their Pitch 7.9.
//
// Like RtMidiPort it is sent to from two threads, the MidiScheduler's sender
// (playback, at each message's due time) and the UI thread (auditioning, program
// changes), neither of them real-time, so a plain mutex guards the translator and
// the libremidi port. If the system has no MIDI 2.0 layer (a kernel before 6.5,
// alsa-lib before 1.2.10) the port fails: ok() is false and why() says so.
class NativeUmpPort : public Port {
public:
    explicit NativeUmpPort(std::string name);
    ~NativeUmpPort() override;

    void rename(const std::string& n) override;

    MidiBackend backend() const override { return MidiBackend::Native; }
    bool        midi2()   const override { return true; }
    bool        ok()      const override { return out_ != nullptr; }
    // Why the port could not be made, for the outputs panel; "" when it was.
    const std::string& why() const { return why_; }

    void noteOn (int ch, int pitch, int vel) override;
    void noteOff(int ch, int pitch)          override;
    void cc     (int ch, int num, int val)   override;
    void pitchBend(int ch, int value14)      override;
    void programChange(int ch, int bankMsb, int bankLsb, int program) override;
    void raw(const uint8_t* msg, int len)    override;
    void rawPitched(const uint8_t* msg, int len, int32_t pitch79) override;

private:
    void send(const uint8_t* msg, int len, int32_t pitch79);   // under sendMutex_

    std::unique_ptr<libremidi::midi_out> out_;   // null if the port could not open
    std::string                          why_;
    ump::Translator                      ump_;
    std::mutex                           sendMutex_;
};
