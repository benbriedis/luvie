// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "nativeUmpPort.hpp"
#include <libremidi/backends.hpp>
#include <libremidi/libremidi.hpp>
#include <algorithm>
#include <cstdio>

namespace {

// The system MIDI layer this platform's MIDI 2.0 ports are made on.
#if defined(__linux__)
constexpr libremidi::API kApi = libremidi::API::ALSA_SEQ_UMP;
#if LIBREMIDI_ALSA_HAS_UMP
constexpr const char*    kMissing =
    "this system's ALSA has no MIDI 2.0 sequencer (needs Linux 6.5+ and alsa-lib 1.2.10+)";
#else
// The fault is the build's, not the system's: see alsa_hdrs in CMakeLists.txt.
constexpr const char*    kMissing =
    "this build of Luvie has no ALSA MIDI 2.0 support (it was built against alsa-lib "
    "headers older than 1.2.10)";
#endif
#elif defined(__APPLE__)
constexpr libremidi::API kApi = libremidi::API::COREMIDI_UMP;
constexpr const char*    kMissing = "this system's CoreMIDI has no MIDI 2.0 support (needs macOS 11+)";
#endif

libremidi::output_api_configuration apiConfig()
{
#if defined(__linux__)
    libremidi::alsa_seq_ump::output_configuration c;
    c.client_name = "luvie";
    return c;
#elif defined(__APPLE__)
    libremidi::coremidi_ump::output_configuration c;
    c.client_name = "luvie";
    return c;
#endif
}

} // namespace

NativeUmpPort::NativeUmpPort(std::string name)
    : Port(std::move(name))
{
    // libremidi asserts its backend is there rather than failing, so ask first.
    const auto apis = libremidi::available_ump_apis();
    if (std::find(apis.begin(), apis.end(), kApi) == apis.end()) {
        why_ = kMissing;
    } else {
        libremidi::output_configuration conf;
        conf.on_error = [this](std::string_view msg, const libremidi::source_location&) {
            if (why_.empty()) why_ = std::string(msg);
        };
        auto out = std::make_unique<libremidi::midi_out>(conf, apiConfig());
        if (out->open_virtual_port(name_) == stdx::error{} && out->is_port_open())
            out_ = std::move(out);
        else if (why_.empty())
            why_ = "the MIDI 2.0 port could not be opened";
    }
    if (!out_)
        fprintf(stderr, "NativeUmpPort: could not open '%s': %s\n", name_.c_str(), why_.c_str());
}

NativeUmpPort::~NativeUmpPort() = default;   // closes the virtual port

void NativeUmpPort::rename(const std::string& n)
{
    name_ = n;
    std::lock_guard<std::mutex> lk(sendMutex_);
    if (!out_) return;
    // In place where the system can (ALSA), so connections survive. CoreMIDI's
    // libremidi backend cannot rename a source, so there the port is remade under the
    // new name, and whatever was listening to it has to reconnect.
    if (out_->set_port_name(n) == stdx::error{}) return;
    out_->close_port();
    if (out_->open_virtual_port(n) != stdx::error{}) {
        why_ = "the MIDI 2.0 port could not be remade under its new name";
        fprintf(stderr, "NativeUmpPort: could not reopen '%s': %s\n", n.c_str(), why_.c_str());
        out_.reset();
    }
}

void NativeUmpPort::send(const uint8_t* msg, int len, int32_t pitch79)
{
    if (!out_) return;
    ump::Packet pk;
    if (ump_.translate(msg, len, pitch79, pk))
        out_->send_ump(pk.w[0], pk.w[1]);
}

void NativeUmpPort::rawPitched(const uint8_t* msg, int len, int32_t pitch79)
{
    std::lock_guard<std::mutex> lk(sendMutex_);
    send(msg, len, pitch79);
}

void NativeUmpPort::raw(const uint8_t* msg, int len) { rawPitched(msg, len, -1); }

void NativeUmpPort::noteOn(int ch, int pitch, int vel)
{
    const uint8_t m[3] = {uint8_t(0x90 | (ch & 0x0F)), uint8_t(pitch & 0x7F), uint8_t(vel & 0x7F)};
    raw(m, 3);
}

void NativeUmpPort::noteOff(int ch, int pitch)
{
    const uint8_t m[3] = {uint8_t(0x80 | (ch & 0x0F)), uint8_t(pitch & 0x7F), 0};
    raw(m, 3);
}

void NativeUmpPort::cc(int ch, int num, int val)
{
    const uint8_t m[3] = {uint8_t(0xB0 | (ch & 0x0F)), uint8_t(num & 0x7F), uint8_t(val & 0x7F)};
    raw(m, 3);
}

void NativeUmpPort::pitchBend(int ch, int value14)
{
    const int v = value14 & 0x3FFF;
    const uint8_t m[3] = {uint8_t(0xE0 | (ch & 0x0F)), uint8_t(v & 0x7F), uint8_t((v >> 7) & 0x7F)};
    raw(m, 3);
}

// As RtMidiPort: bank select first. MIDI 2.0 sends all three as one Program Change,
// which the translator builds from the bank it has held for the channel.
void NativeUmpPort::programChange(int ch, int bankMsb, int bankLsb, int program)
{
    if (bankMsb >= 0) cc(ch, 0,  bankMsb);
    if (bankLsb >= 0) cc(ch, 32, bankLsb);
    if (program >= 0) {
        const uint8_t m[2] = {uint8_t(0xC0 | (ch & 0x0F)), uint8_t(program & 0x7F)};
        raw(m, 2);
    }
}
