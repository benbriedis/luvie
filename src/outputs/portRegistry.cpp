// SPDX-FileCopyrightText: Ben Briedis
// SPDX-License-Identifier: Apache-2.0

#include "portRegistry.hpp"
#include "jackPort.hpp"
#include "rtMidiPort.hpp"
#include "debugPort.hpp"
#ifdef LUVIE_HAVE_NATIVE_UMP
#include "nativeUmpPort.hpp"
#endif
#include "pluginOutPort.hpp"
#include "jackTransport.hpp"
#include <algorithm>
#include <utility>

std::unique_ptr<Port> PortRegistry::make(const JackOutput& o)
{
    switch (o.backend) {
        case MidiBackend::Native:
#ifdef LUVIE_HAVE_NATIVE_UMP
            if (o.midi2) return std::make_unique<NativeUmpPort>(o.portName);
#endif
            return std::make_unique<RtMidiPort>(o.portName);
        case MidiBackend::Debug: {
            auto p = std::make_unique<DebugPort>(o.portName);
            p->pitchName = debugPitchName;
            return p;
        }
        case MidiBackend::Plugin:
            return std::make_unique<PluginOutPort>(o.portName);
        case MidiBackend::Jack:
            break;
    }
    return std::make_unique<JackPort>(jack_, o.portName, o.midi2);
}

void PortRegistry::reconcile(const std::vector<JackOutput>& ports)
{
    std::lock_guard<std::mutex> lk(mutex_);
    std::vector<std::unique_ptr<Port>> next;
    next.reserve(ports.size());

    // Reuse an existing port with the same name, backend AND protocol. A backend
    // without MIDI 2.0 ports never has one, so its ports never mismatch on it.
    for (const auto& o : ports) {
        const bool midi2 = backendSupportsMidi2(o.backend) && o.midi2;
        auto it = std::find_if(ports_.begin(), ports_.end(), [&](const std::unique_ptr<Port>& p) {
            return p && p->name() == o.portName && p->backend() == o.backend &&
                   p->midi2() == midi2;
        });
        if (it != ports_.end()) {
            next.push_back(std::move(*it));
            ports_.erase(it);
        } else {
            next.push_back(nullptr);   // made below, once the old ones are gone
        }
    }
    // Whatever is left in ports_ was removed or had its backend or protocol changed.
    // Destroying it tears down the underlying JACK/ALSA resource, and that must
    // happen before its replacement registers under the same name.
    ports_.clear();
    for (size_t i = 0; i < next.size(); ++i)
        if (!next[i]) {
            JackOutput o = ports[i];
            o.midi2 = backendSupportsMidi2(o.backend) && o.midi2;
            next[i] = make(o);
        }
    ports_ = std::move(next);
}

void PortRegistry::rename(const std::string& oldName, const std::string& newName)
{
    std::lock_guard<std::mutex> lk(mutex_);
    if (Port* p = find(oldName)) p->rename(newName);
}

void PortRegistry::reregisterJack()
{
    if (!jack_) return;
    std::lock_guard<std::mutex> lk(mutex_);
    for (auto& p : ports_)
        if (p && p->backend() == MidiBackend::Jack)
            static_cast<JackPort*>(p.get())->reregister();
}

Port* PortRegistry::find(const std::string& name) const
{
    for (const auto& p : ports_)
        if (p && p->name() == name) return p.get();
    return nullptr;
}

void PortRegistry::sendRaw(const char* name, const uint8_t* data, int len, int32_t pitch79)
{
    std::lock_guard<std::mutex> lk(mutex_);
    for (const auto& p : ports_)
        if (p && p->name() == name) {
            if (pitch79 >= 0) p->rawPitched(data, len, pitch79);
            else              p->raw(data, len);
            return;
        }
}

std::vector<PortRegistry::FailedPort> PortRegistry::failedPorts(bool jackUp) const
{
    std::vector<FailedPort> failed;
    for (const auto& p : ports_) {
        if (!p || !p->midi2() || p->ok()) continue;
        if (p->backend() == MidiBackend::Jack) {
            if (jackUp)
                failed.push_back({p->name(), "it needs PipeWire's JACK (pipewire-jack)"});
        }
#ifdef LUVIE_HAVE_NATIVE_UMP
        else if (p->backend() == MidiBackend::Native) {
            failed.push_back({p->name(), static_cast<const NativeUmpPort*>(p.get())->why()});
        }
#endif
    }
    return failed;
}

bool PortRegistry::anyJack() const
{
    for (const auto& p : ports_)
        if (p && p->backend() == MidiBackend::Jack) return true;
    return false;
}

bool PortRegistry::anyNonJack() const
{
    for (const auto& p : ports_)
        if (p && p->backend() != MidiBackend::Jack) return true;
    return false;
}
