// SPDX-License-Identifier: Apache-2.0
#include <tanh/clap/Adapter.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>

#include "clap/audio-buffer.h"
#include "clap/events.h"
#include "clap/ext/params.h"
#include "clap/factory/plugin-factory.h"
#include "clap/fixedpoint.h"
#include "clap/host.h"
#include "clap/process.h"
#include "clap/version.h"
#include "tanh/plugin/Processor.h"

namespace {
using namespace thl::plugin;
void check(bool value) {
    if (!value) { throw std::runtime_error("CLAP transport test failed"); }
}
struct Probe final : Processor {
    std::array<Transport, 2> m_received{};
    bool m_pending = false;
    bool next_change(Change& c) noexcept override {
        if (!m_pending) { return false; }
        m_pending = false;
        c = {.m_id = 42, .m_kind = ChangeKind::End, .m_value = 0};
        return true;
    }
    unsigned m_calls = 0;
    std::array<uint8_t, 3> m_last{};
    unsigned m_received_after = 0;
    void midi(std::span<const uint8_t, 3> message) noexcept override {
        std::ranges::copy(message, m_last.begin());
        m_received_after = m_calls;
    }
    bool prepare(double, uint32_t) override { return true; }
    void process(float* const*,
                 float* const* output,
                 uint32_t start,
                 uint32_t frames,
                 const Transport& t) noexcept override {
        if (m_calls < m_received.size()) { m_received[m_calls] = t; }
        ++m_calls;
        std::fill_n(output[0] + start, frames, 0.f);
    }
};
Probe* probe = nullptr;
}  // namespace
int main() try {
    Definition product{.m_id = "org.tanhlab.probe",
                       .m_name = "Probe",
                       .m_vendor = "TanhLab",
                       .m_version = "1",
                       .m_create = []() -> std::unique_ptr<Processor> {
                           auto result = std::make_unique<Probe>();
                           probe = result.get();
                           return result;
                       }};
    product.m_instrument = product.m_midi = true;
    product.m_output_channels = 1;
    auto const owner = make_clap_factory(product);
    auto* factory = static_cast<const clap_plugin_factory_t*>(owner.get());
    const auto noop = [](const clap_host_t*) {};
    struct Counts {
        int m_callbacks = 0, m_flushes = 0, m_attempts = 0;
    } counts;
    clap_host_t const host{
        .clap_version = CLAP_VERSION,
        .host_data = &counts,
        .name = "Test",
        .vendor = "TanhLab",
        .url = "",
        .version = "1",
        .get_extension = [](const clap_host_t*, const char* id) -> const void* {
            static const clap_host_params_t k_params{
                .rescan = nullptr,
                .clear = nullptr,
                .request_flush = [](const clap_host_t* h) {
                    ++static_cast<Counts*>(h->host_data)->m_flushes;
                }};
            return std::strcmp(id, CLAP_EXT_PARAMS) == 0 ? &k_params : nullptr;
        },
        .request_restart = noop,
        .request_process = noop,
        .request_callback =
            [](const clap_host_t* h) { ++static_cast<Counts*>(h->host_data)->m_callbacks; }};
    auto* p = factory->create_plugin(factory, &host, product.m_id);
    check(p && p->init(p) && p->activate(p, 48000, 1, 128) && p->start_processing(p));
    clap_event_transport_t clock{};
    clock.header = {.size = sizeof(clock),
                    .time = 0,
                    .space_id = CLAP_CORE_EVENT_SPACE_ID,
                    .type = CLAP_EVENT_TRANSPORT,
                    .flags = 0};
    clock.flags = static_cast<uint32_t>(CLAP_TRANSPORT_HAS_TEMPO) |
                  CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
                  CLAP_TRANSPORT_IS_PLAYING;
    clock.song_pos_beats = -CLAP_BEATTIME_FACTOR;
    clock.tempo = 120;
    clock.tempo_inc = 0.125;
    clock.tsig_num = 7;
    clock.tsig_denom = 8;
    clap_event_midi_t note{.header = {.size = sizeof(note),
                                      .time = 64,
                                      .space_id = CLAP_CORE_EVENT_SPACE_ID,
                                      .type = CLAP_EVENT_MIDI,
                                      .flags = 0},
                           .port_index = 0,
                           .data = {0x90, 60, 95}};
    clap_input_events_t events{
        .ctx = &note.header,
        .size = [](const clap_input_events_t*) { return 1u; },
        .get = [](const clap_input_events_t* list,
                  uint32_t) { return static_cast<const clap_event_header_t*>(list->ctx); }};
    std::array<float, 128> samples{};
    float* channel = samples.data();
    clap_audio_buffer_t output{.data32 = &channel, .data64 = nullptr, .channel_count = 1};
    clap_process_t process{.steady_time = 0,
                           .frames_count = 128,
                           .transport = &clock,
                           .audio_inputs = nullptr,
                           .audio_outputs = &output,
                           .audio_inputs_count = 0,
                           .audio_outputs_count = 1,
                           .in_events = &events,
                           .out_events = nullptr};
    auto const render = [&] {
        probe->m_calls = 0;
        check(p->process(p, &process) == CLAP_PROCESS_CONTINUE && probe->m_calls == 2);
        return probe->m_received[1];
    };
    auto t = render();
    check(t.m_has_beat && t.m_playing && t.m_numerator == 7 && t.m_denominator == 8);
    check(t.m_tempo == 128 &&
          std::abs(t.m_beat - (-1.0 + (64 * 120.0 + 2016 * 0.125) / 2880000.0)) < 1e-12);
    clock.flags = CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
    t = render();
    check(!t.m_playing && t.m_has_beat && t.m_beat == -1 && t.m_tempo == 0);
    clock.flags |= CLAP_TRANSPORT_IS_PLAYING;
    t = render();
    check(!t.m_has_beat && t.m_continue_beat);
    process.transport = nullptr;
    t = render();
    check(!t.m_playing && !t.m_has_beat && !t.m_continue_beat);
    clap_event_note_t wrapped{.header = {.size = sizeof(wrapped),
                                         .time = 64,
                                         .space_id = CLAP_CORE_EVENT_SPACE_ID,
                                         .type = CLAP_EVENT_NOTE_ON,
                                         .flags = 0},
                              .note_id = -1,
                              .port_index = 0,
                              .channel = 3,
                              .key = 61,
                              .velocity = 0.5};
    events.ctx = &wrapped.header;
    render();
    check(probe->m_received_after == 1 && probe->m_last == std::array<uint8_t, 3>{0x93, 61, 64});
    wrapped.velocity = 0;
    render();
    check(probe->m_last[2] == 1);
    wrapped.header.type = CLAP_EVENT_NOTE_OFF;
    render();
    check(probe->m_last == std::array<uint8_t, 3>{0x83, 61, 0});
    wrapped.channel = -1;
    probe->m_received_after = 0;
    render();
    check(probe->m_received_after == 0);
    p->stop_processing(p);
    p->deactivate(p);
    auto* params = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
    clap_input_events_t const empty{.ctx = nullptr,
                                    .size = [](const clap_input_events_t*) { return 0u; },
                                    .get = nullptr};
    clap_output_events_t const out{
        .ctx = &counts,
        .try_push = [](const clap_output_events_t* list, const clap_event_header_t* e) {
            check(e->type == CLAP_EVENT_PARAM_GESTURE_END);
            check(reinterpret_cast<const clap_event_param_gesture_t*>(e)->param_id == 42);
            return ++static_cast<Counts*>(list->ctx)->m_attempts > 1;
        }};
    probe->m_pending = true;
    params->flush(p, &empty, &out);
    check(counts.m_callbacks == 1 && counts.m_flushes == 0 && counts.m_attempts == 1);
    p->on_main_thread(p);
    check(counts.m_flushes == 1);
    params->flush(p, &empty, &out);
    params->flush(p, &empty, &out);
    check(counts.m_attempts == 2 && counts.m_callbacks == 1);
    p->destroy(p);
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
} catch (...) {
    std::fputs("Unexpected plugin test failure\n", stderr);
    return 1;
}
