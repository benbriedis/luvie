// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#ifndef UMP_HPP
#define UMP_HPP

#include <cstdint>

// MIDI 2.0 Universal MIDI Packets for a MIDI 2.0 output port.
//
// Luvie's engines produce MIDI 1.0 channel messages. For a port that speaks MIDI
// 2.0 this turns each into the MIDI 2.0 protocol's channel voice message (message
// type 0x4, 64 bits), so the port carries one protocol only. A note-on can carry
// its exact pitch as the Pitch 7.9 attribute (attribute type 3): its 7-bit whole
// part and 9-bit fraction are a fractional MIDI note number, so a note between two
// keys plays at its true pitch. The key it is sent on only names the note.
//
// The MIDI 1.0 -> 2.0 translation follows the UMP specification's defaults:
//   - values are widened with its min-centre-max scaling, so 0, centre and full
//     scale stay exact;
//   - Bank Select (CC 0 and 32) is held and folded into the next Program Change;
//   - RPN and NRPN sequences (CC 101/100, 99/98, then 6 and 38) become single
//     Registered / Assignable Controller messages;
//   - a Note On with velocity 0 becomes a Note Off.
//
// Everything here is plain arithmetic on fixed-size state: no allocation, safe on
// the RT thread. Group 0 throughout.
namespace ump {

// The UMP specification's min-centre-max scaling of a srcBits value to dstBits.
inline uint32_t scaleUp(uint32_t srcVal, int srcBits, int dstBits)
{
    const int      scaleBits = dstBits - srcBits;
    uint32_t       shifted   = srcVal << scaleBits;
    const uint32_t srcCenter = 1u << (srcBits - 1);
    if (srcVal <= srcCenter) return shifted;
    const int      repeatBits  = srcBits - 1;
    const uint32_t repeatMask  = (1u << repeatBits) - 1;
    uint32_t       repeatValue = srcVal & repeatMask;
    if (scaleBits > repeatBits) repeatValue <<= scaleBits - repeatBits;
    else                        repeatValue >>= repeatBits - scaleBits;
    while (repeatValue != 0) {
        shifted |= repeatValue;
        repeatValue >>= repeatBits;
    }
    return shifted;
}

// One 64-bit packet, as two 32-bit words. Ports carry them in native byte order
// (that is what PipeWire's UMP ports expect).
struct Packet {
    uint32_t w[2] = {0, 0};
};

inline uint32_t word0(int status, int channel, int b1, int b2)
{
    return (0x4u << 28) | (0u << 24)   // message type 4, group 0
         | (uint32_t(status & 0xF) << 20) | (uint32_t(channel & 0xF) << 16)
         | (uint32_t(b1 & 0xFF) << 8) | uint32_t(b2 & 0xFF);
}

// Note On. pitch79 >= 0 attaches it as Pitch 7.9; -1 sends none.
inline Packet noteOn(int channel, int key, int velocity7, int32_t pitch79 = -1)
{
    Packet p;
    const bool attr = pitch79 >= 0;
    p.w[0] = word0(0x9, channel, key & 0x7F, attr ? 0x03 : 0x00);
    p.w[1] = (scaleUp(uint32_t(velocity7 & 0x7F), 7, 16) << 16)
           | (attr ? uint32_t(pitch79 & 0xFFFF) : 0u);
    return p;
}

inline Packet noteOff(int channel, int key, int velocity7 = 0)
{
    Packet p;
    p.w[0] = word0(0x8, channel, key & 0x7F, 0x00);
    p.w[1] = scaleUp(uint32_t(velocity7 & 0x7F), 7, 16) << 16;
    return p;
}

// Pitch 7.9 for a fractional MIDI note, clamped to what the field can hold.
inline int32_t pitch79(double midiNote)
{
    double v = midiNote * 512.0 + 0.5;
    if (v < 0.0)     v = 0.0;
    if (v > 65535.0) v = 65535.0;
    return int32_t(v);
}

// Translates one port's MIDI 1.0 stream. Keeps, per channel, what MIDI 2.0 sends
// as one message but MIDI 1.0 spreads over several (bank select, RPN/NRPN).
class Translator {
public:
    // Turn one MIDI 1.0 channel message into at most one packet; returns whether
    // it produced one (false for a message that only updates held state, or one
    // MIDI 2.0 has no channel voice form for). pitch79 as for noteOn().
    bool translate(const uint8_t* msg, int len, int32_t pitch79, Packet& out)
    {
        if (len < 1) return false;
        const int status = msg[0] & 0xF0;
        const int ch     = msg[0] & 0x0F;
        const int d1     = len > 1 ? msg[1] & 0x7F : 0;
        const int d2     = len > 2 ? msg[2] & 0x7F : 0;
        Chan& c = chans_[ch];
        switch (status) {
        case 0x80:
            if (len < 3) return false;
            out = noteOff(ch, d1, d2);
            return true;
        case 0x90:
            if (len < 3) return false;
            out = d2 == 0 ? noteOff(ch, d1) : noteOn(ch, d1, d2, pitch79);
            return true;
        case 0xA0:
            if (len < 3) return false;
            out.w[0] = word0(0xA, ch, d1, 0);
            out.w[1] = scaleUp(uint32_t(d2), 7, 32);
            return true;
        case 0xB0:
            if (len < 3) return false;
            return controlChange(ch, c, d1, d2, out);
        case 0xC0: {
            if (len < 2) return false;
            const bool bank = c.bankMsb >= 0 || c.bankLsb >= 0;
            out.w[0] = word0(0xC, ch, 0, bank ? 0x01 : 0x00);
            out.w[1] = (uint32_t(d1) << 24)
                     | (bank ? (uint32_t(c.bankMsb < 0 ? 0 : c.bankMsb) << 8)
                               | uint32_t(c.bankLsb < 0 ? 0 : c.bankLsb) : 0u);
            return true;
        }
        case 0xD0:
            if (len < 2) return false;
            out.w[0] = word0(0xD, ch, 0, 0);
            out.w[1] = scaleUp(uint32_t(d1), 7, 32);
            return true;
        case 0xE0:
            if (len < 3) return false;
            out.w[0] = word0(0xE, ch, 0, 0);
            out.w[1] = scaleUp(uint32_t(d1 | (d2 << 7)), 14, 32);
            return true;
        default:
            return false;
        }
    }

    void reset() { for (auto& c : chans_) c = Chan{}; }

private:
    struct Chan {
        int  bankMsb = -1, bankLsb = -1;
        int  paramMsb = 127, paramLsb = 127;   // 127/127 is the "null" parameter
        bool nrpn = false;
        int  dataMsb = 0;
    };
    Chan chans_[16];

    bool controlChange(int ch, Chan& c, int cc, int val, Packet& out)
    {
        switch (cc) {
        case 0:   c.bankMsb = val; return false;
        case 32:  c.bankLsb = val; return false;
        case 101: c.paramMsb = val; c.nrpn = false; return false;
        case 100: c.paramLsb = val; c.nrpn = false; return false;
        case 99:  c.paramMsb = val; c.nrpn = true;  return false;
        case 98:  c.paramLsb = val; c.nrpn = true;  return false;
        case 6:
        case 38: {
            if (c.paramMsb == 127 && c.paramLsb == 127) break;   // no parameter: a plain CC
            int data14;
            if (cc == 6) { c.dataMsb = val; data14 = val << 7; }
            else         { data14 = (c.dataMsb << 7) | val; }
            // Registered (0x2) or Assignable (0x3) Controller: bank, index, 32-bit value.
            out.w[0] = word0(c.nrpn ? 0x3 : 0x2, ch, c.paramMsb, c.paramLsb);
            out.w[1] = scaleUp(uint32_t(data14), 14, 32);
            return true;
        }
        default:
            break;
        }
        out.w[0] = word0(0xB, ch, cc, 0);
        out.w[1] = scaleUp(uint32_t(val), 7, 32);
        return true;
    }
};

} // namespace ump

#endif
