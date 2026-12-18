// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <system_error>

#include "clap/audio-buffer.h"
#include "clap/entry.h"
#include "clap/events.h"
#include "clap/ext/audio-ports.h"
#include "clap/ext/note-ports.h"
#include "clap/ext/params.h"
#include "clap/ext/state.h"
#include "clap/factory/plugin-factory.h"
#include "clap/fixedpoint.h"
#include "clap/host.h"
#include "clap/process.h"
#include "clap/stream.h"
#include "clap/version.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
namespace {
void check(bool ok, const char* name) {
    if (!ok) { throw std::runtime_error(name); }
}
struct Stream {
    std::string m_bytes;
    size_t m_position = 0;
};
}  // namespace
int main(int argc, char* const* argv) try {
    check(argc == 2, "pass the path to the executable inside the plugin bundle");
#ifdef _WIN32
    auto lib = LoadLibraryA(argv[1]);
    auto entry = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(lib, "clap_entry"));
#else
    std::error_code ec;
    const auto binary = std::filesystem::canonical(argv[1], ec);
    if (ec || !std::filesystem::is_regular_file(binary, ec)) { return 1; }
    auto lib = dlopen(binary.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        std::puts(dlerror());
        return 1;
    }
    auto entry = static_cast<const clap_plugin_entry_t*>(dlsym(lib, "clap_entry"));
#endif
    check(entry && entry->init(argv[1]), "entry");
    auto* f = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    check(f && f->get_plugin_count(f) == 1, "factory");
    auto* desc = f->get_plugin_descriptor(f, 0);
    const auto noop = [](const clap_host_t*) {};
    clap_host_t const host{
        .clap_version = CLAP_VERSION,
        .host_data = nullptr,
        .name = "Smoke",
        .vendor = "TanhLab",
        .url = "",
        .version = "1",
        .get_extension = [](const clap_host_t*, const char*) -> const void* { return nullptr; },
        .request_restart = noop,
        .request_process = noop,
        .request_callback = noop};
    auto* p = f->create_plugin(f, &host, desc->id);
    check(p && p->init(p), "create");
    auto* params = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
    auto* state = static_cast<const clap_plugin_state_t*>(p->get_extension(p, CLAP_EXT_STATE));
    auto* ports =
        static_cast<const clap_plugin_audio_ports_t*>(p->get_extension(p, CLAP_EXT_AUDIO_PORTS));
    check(params && state && ports && params->count(p), "extensions");
    bool const effect = !p->get_extension(p, CLAP_EXT_NOTE_PORTS);
    clap_param_info_t info{};
    check(params->get_info(p, 0, &info), "parameter");
    Stream s;
    clap_ostream_t const out{
        .ctx = &s,
        .write = [](const clap_ostream_t* o, const void* bytes, uint64_t size) -> int64_t {
            auto const n = std::min<uint64_t>(size, 73);
            static_cast<Stream*>(o->ctx)->m_bytes.append(static_cast<const char*>(bytes), n);
            return static_cast<int64_t>(n);
        }};
    clap_istream_t const in{
        .ctx = &s,
        .read = [](const clap_istream_t* i, void* bytes, uint64_t size) -> int64_t {
            auto& stream = *static_cast<Stream*>(i->ctx);
            auto const n =
                std::min<uint64_t>({size, 41, stream.m_bytes.size() - stream.m_position});
            std::memcpy(bytes, stream.m_bytes.data() + stream.m_position, n);
            stream.m_position += n;
            return static_cast<int64_t>(n);
        }};
    check(state->save(p, &out) && !s.m_bytes.empty(), "save");
    check(p->activate(p, 48000, 1, 128) && p->start_processing(p), "activate");
    std::array<float, 128> left{}, right{}, ones{};
    ones.fill(1.f);
    std::array src{ones.data(), ones.data()};
    std::array dst{left.data(), right.data()};
    clap_audio_buffer_t input{.data32 = src.data(), .data64 = nullptr, .channel_count = 2},
        output{.data32 = dst.data(), .data64 = nullptr, .channel_count = 2};
    clap_event_param_value_t change{};
    change.header = {.size = sizeof(change),
                     .time = 64,
                     .space_id = CLAP_CORE_EVENT_SPACE_ID,
                     .type = CLAP_EVENT_PARAM_VALUE,
                     .flags = 0};
    change.param_id = info.id;
    change.value = 0.5;
    change.note_id = change.port_index = change.channel = change.key = -1;
    clap_event_midi_t note{.header = {.size = sizeof(note),
                                      .time = 64,
                                      .space_id = CLAP_CORE_EVENT_SPACE_ID,
                                      .type = CLAP_EVENT_MIDI,
                                      .flags = 0},
                           .port_index = 0,
                           .data = {0x90, 60, 95}};
    clap_input_events_t events{
        .ctx = effect ? &change.header : &note.header,
        .size = [](const clap_input_events_t*) { return 1u; },
        .get = [](const clap_input_events_t* e, uint32_t) -> const clap_event_header_t* {
            return static_cast<const clap_event_header_t*>(e->ctx);
        }};
    clap_process_t process{.steady_time = 0,
                           .frames_count = 128,
                           .transport = nullptr,
                           .audio_inputs = effect ? &input : nullptr,
                           .audio_outputs = &output,
                           .audio_inputs_count = static_cast<unsigned>(effect),
                           .audio_outputs_count = 1,
                           .in_events = &events,
                           .out_events = nullptr};
    check(p->process(p, &process) == CLAP_PROCESS_CONTINUE, "render");
    for (auto const* channel : dst) {
        for (int j = 0; j < 128; ++j) {
            check(std::isfinite(channel[j]), "nonfinite output");
            if (effect) { check(channel[j] == (j < 64 ? 1.f : 0.5f), "automation offset"); }
        }
    }
    if (!effect) {
        clap_audio_port_info_t audio{};
        check(ports->count(p, true) == 1 && ports->get(p, 0, true, &audio) &&
                  audio.channel_count == 2,
              "stereo sampler input");
        auto* notes =
            static_cast<const clap_plugin_note_ports_t*>(p->get_extension(p, CLAP_EXT_NOTE_PORTS));
        clap_note_port_info_t port{};
        check(notes->get(p, 0, true, &port) &&
                  (port.supported_dialects & CLAP_NOTE_DIALECT_MIDI2) &&
                  (port.supported_dialects & CLAP_NOTE_DIALECT_MIDI_MPE),
              "note dialects");
        clap_event_transport_t clock{};
        clock.header = {.size = sizeof(clock),
                        .time = 0,
                        .space_id = CLAP_CORE_EVENT_SPACE_ID,
                        .type = CLAP_EVENT_TRANSPORT,
                        .flags = 0};
        clock.flags = static_cast<uint32_t>(CLAP_TRANSPORT_HAS_TEMPO) |
                      CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
                      CLAP_TRANSPORT_IS_PLAYING;
        clock.tempo = 135;
        clock.song_pos_beats = -CLAP_BEATTIME_FACTOR;
        clock.tsig_num = 7;
        clock.tsig_denom = 8;
        clap_event_midi2_t packet{.header = {.size = sizeof(packet),
                                             .time = 32,
                                             .space_id = CLAP_CORE_EVENT_SPACE_ID,
                                             .type = CLAP_EVENT_MIDI2,
                                             .flags = 0},
                                  .port_index = 0,
                                  .data = {0x40803c00u, 0x80000000u}};
        events.ctx = &packet.header;
        process.transport = &clock;
        process.audio_inputs = &input;
        process.audio_inputs_count = 1;
        check(p->process(p, &process) == CLAP_PROCESS_CONTINUE, "hosted render");
        input.channel_count = 1;
        check(p->process(p, &process) == CLAP_PROCESS_ERROR, "invalid input");
    }
    p->stop_processing(p);
    p->deactivate(p);
    check(state->load(p, &in), "restore");
    double value = 0;
    check(params->get_value(p, info.id, &value) && (!effect || value == 1), "restored value");
    std::printf("%s: %u parameters, %zu bytes of state, render OK\n",
                desc->name,
                params->count(p),
                s.m_bytes.size());
    p->destroy(p);
    entry->deinit();
} catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
} catch (...) {
    std::fputs("Unexpected plugin test failure\n", stderr);
    return 1;
}
