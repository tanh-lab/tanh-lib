// SPDX-License-Identifier: Apache-2.0
#include <clap/events.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/id.h>
#include <clap/plugin.h>
#include <clap/process.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include "Bridge.h"
#include "process.h"

namespace {
void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::abort();
    }
}
struct Probe {
    float m_input = 0;
    bool m_send = false;
    bool m_accepted = false;
    uint32_t m_resets = 0;
    uint32_t m_count = 0;
    std::array<double, 32> m_values{};
    std::array<uint32_t, 32> m_offsets{};
};
Probe& state(const clap_plugin_t* p) {
    return *static_cast<Probe*>(p->plugin_data);
}
clap_process_status render(const clap_plugin_t* p, const clap_process_t* block) {
    auto& probe = state(p);
    probe.m_input = block->audio_inputs[0].data32[0][0];
    const auto* events = block->in_events;
    probe.m_count = events->size(events);
    check(probe.m_count <= probe.m_values.size(), "unexpected event count");
    for (uint32_t i = 0; i < probe.m_count; ++i) {
        const auto* e = reinterpret_cast<const clap_event_param_value_t*>(events->get(events, i));
        probe.m_values[i] = e->value;
        probe.m_offsets[i] = e->header.time;
    }
    if (probe.m_send) {
        clap_event_param_gesture_t gesture{};
        gesture.header.type = CLAP_EVENT_PARAM_GESTURE_END;
        gesture.header.size = sizeof(gesture);
        gesture.param_id = 1;
        probe.m_accepted = block->out_events->try_push(block->out_events, &gesture.header);
    }
    return CLAP_PROCESS_CONTINUE;
}
}  // namespace
int main() try {
    Probe probe;
    clap_plugin_t plugin{};
    plugin.plugin_data = &probe;
    plugin.reset = [](const clap_plugin_t* p) { ++state(p).m_resets; };
    plugin.process = render;
    plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
        static constexpr tanh_auv3::Bridge k_bridge{
            .m_latency = nullptr,
            .m_value = [](const clap_plugin_t*, clap_id) noexcept { return 0.; }};
        return std::strcmp(id, tanh_auv3::k_bridge_id) == 0 ? &k_bridge : nullptr;
    };
    clap_plugin_params_t params{};
    params.count = [](const clap_plugin_t*) { return 1u; };
    const auto adapter = std::make_unique<Clap::AUv3::ProcessAdapter>();
    constexpr uint32_t k_channels = 1;
    adapter->setupProcessing(1,
                             &k_channels,
                             1,
                             &k_channels,
                             &plugin,
                             &params,
                             nullptr,
                             32,
                             CLAP_NOTE_DIALECT_MIDI,
                             CLAP_NOTE_DIALECT_MIDI);
    adapter->_cookieCache.emplace(1, nullptr);
    AudioTimeStamp time{};
    AudioUnitRenderActionFlags flags = 0;
    const auto run = [&](AURenderPullInputBlock pull, const AURenderEvent* event) {
        check(adapter->process(&flags, &time, 32, 0, nullptr, event, pull) == noErr,
              "render failed");
        time.mSampleTime += 32;
    };
    std::array<float, 32> samples{0.75f};
    auto* data = samples.data();
    run(
        ^AUAudioUnitStatus(AudioUnitRenderActionFlags*,
                           const AudioTimeStamp*,
                           AUAudioFrameCount,
                           NSInteger,
                           AudioBufferList* list) {
            list->mBuffers[0].mData = data;
            return noErr;
        },
        nullptr);
    check(probe.m_input == 0.75f, "connected input");
    run(nil, nullptr);
    check(probe.m_input == 0, "missing input must not reuse host pointers");
    AURenderEvent ramp{.parameter = {.eventType = AURenderEventParameterRamp}};
    ramp.parameter.parameterAddress = 1;
    ramp.parameter.eventSampleTime = AUEventSampleTimeImmediate;
    ramp.parameter.value = 1;
    ramp.parameter.rampDurationSampleFrames = 64;
    run(nil, &ramp);
    check(probe.m_count == 2 && probe.m_values[0] == 0 && probe.m_offsets[1] == 16 &&
              probe.m_values[1] == 0.25,
          "ramp start");
    run(nil, nullptr);
    check(probe.m_count == 2 && probe.m_values[0] == 0.5 && probe.m_values[1] == 0.75,
          "ramp continuation");
    run(nil, nullptr);
    check(probe.m_count == 1 && probe.m_offsets[0] == 0 && probe.m_values[0] == 1,
          "exact boundary endpoint");
    run(nil, &ramp);
    AURenderEvent point = ramp;
    point.parameter.eventType = AURenderEventParameter;
    point.parameter.eventSampleTime = AUEventSampleTimeImmediate + 8;
    point.parameter.value = 0.125f;
    run(nil, &point);
    check(probe.m_count == 2 && probe.m_values[0] == 0.5 && probe.m_offsets[1] == 8 &&
              probe.m_values[1] == 0.125,
          "interrupted ramp");
    run(nil, &ramp);
    adapter->reset();
    time.mSampleTime -= 32;
    run(nil, nullptr);
    check(probe.m_count == 0 && probe.m_resets == 1, "reset clears ramp and cached output");

    adapter->parameterOutput.try_push = [](const clap_output_events_t*,
                                           const clap_event_header_t*) { return false; };
    probe.m_send = true;
    run(nil, nullptr);
    check(!probe.m_accepted, "propagate automation backpressure");
    probe.m_send = false;
    std::vector<AURenderEvent> burst(8193, point);
    for (size_t i = 1; i < burst.size(); ++i) { burst[i - 1].head.next = &burst[i]; }
    check(adapter->process(&flags, &time, 32, 0, nullptr, burst.data(), nil) ==
                  kAudioUnitErr_TooManyFramesToProcess &&
              probe.m_resets == 2,
          "bounded event storage");
    run(nil, nullptr);
    check(probe.m_count == 0, "recover after overflow");
} catch (...) { return 1; }
