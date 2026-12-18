// SPDX-License-Identifier: Apache-2.0
#include <clap/audio-buffer.h>
#include <clap/events.h>
#include <clap/ext/audio-ports.h>
#include <clap/ext/gui.h>
#include <clap/ext/latency.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/state.h>
#include <clap/ext/tail.h>
#include <clap/factory/plugin-factory.h>
#include <clap/fixedpoint.h>
#include <clap/host.h>
#include <clap/id.h>
#include <clap/plugin-features.h>
#include <clap/plugin.h>
#include <clap/process.h>
#include <clap/stream.h>
#include <clap/version.h>
#include <clapwrapper/standalone_features.h>
#include <tanh/clap/Adapter.h>
#include <tanh/core/AbiNamespace.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>

#include "../auv3/Bridge.h"
#include "tanh/plugin/Processor.h"

namespace thl::inline THL_ABI_NAMESPACE::plugin {
namespace {
using Handle = const clap_plugin_t*;
struct Factory : clap_plugin_factory_t {
    Definition m_product;
    clap_plugin_descriptor_t m_descriptor;
};
struct Instance final : Host {
    clap_plugin_t m_plugin{};
    const clap_host_t* m_host = nullptr;
    const clap_host_params_t* m_host_params = nullptr;
    const clap_wrapper_standalone_features_t* m_features = nullptr;
    bool standalone() const noexcept override { return m_features != nullptr; }
    bool has_device_settings() const noexcept override {
        return m_features && m_features->supports_audio_midi_configuration_screen(m_host);
    }
    void show_device_settings() override {
        if (has_device_settings()) { m_features->show_audio_midi_configuration_screen(m_host); }
    }
    void request_callback() noexcept override { m_host->request_callback(m_host); }
    void request_flush() noexcept override {
        if (m_host_params) { m_host_params->request_flush(m_host); }
    }
    const clap_host_state_t* m_state = nullptr;
    const clap_host_tail_t* m_tail = nullptr;
    void mark_state_dirty() noexcept override {
        if (m_state && m_state->mark_dirty) { m_state->mark_dirty(m_host); }
    }
    void tail_changed() noexcept override {
        if (m_tail && m_tail->changed) { m_tail->changed(m_host); }
    }
    void request_restart() noexcept override { m_host->request_restart(m_host); }
    uint32_t m_latency_samples = 0;
    double m_rate = 0;
    uint32_t m_max_frames = 0;
    Change m_pending{};
    bool m_retry = false;
    std::atomic<bool> m_needs_flush{false};
    std::atomic<bool> m_rescan_values{false};
    Definition m_product;
    std::unique_ptr<Processor> m_processor;
    std::unique_ptr<Editor> m_editor;
};
Instance& instance(Handle p) {
    return *static_cast<Instance*>(p->plugin_data);
}
Processor& processor(Handle p) {
    return *instance(p).m_processor;
}
void event(Processor& proc,
           const clap_event_header_t* h,
           Transport& transport,
           Instance* flushing = nullptr,
           const clap_output_events_t* out = nullptr) noexcept {
    if (!h || h->space_id != CLAP_CORE_EVENT_SPACE_ID) { return; }
    if (h->type == CLAP_EVENT_PARAM_VALUE && h->size >= sizeof(clap_event_param_value_t)) {
        const auto& e = *reinterpret_cast<const clap_event_param_value_t*>(h);
        if (auto* param = proc.find(e.param_id); param && std::isfinite(e.value)) {
            proc.set_value(e.param_id, std::clamp(e.value, param->m_minimum, param->m_maximum));
            // The remote AU proxy caches the requested value. Correct only
            // snapped edits in flush(), without recording a second gesture.
            if (!flushing) { return; }
            const double actual = proc.value(e.param_id);
            if (std::abs(actual - e.value) <= 1e-6) { return; }
            clap_event_param_value_t correction = e;
            correction.header = {.size = sizeof(correction),
                                 .time = 0,
                                 .space_id = CLAP_CORE_EVENT_SPACE_ID,
                                 .type = CLAP_EVENT_PARAM_VALUE,
                                 .flags = CLAP_EVENT_DONT_RECORD};
            correction.value = actual;
            if (out && out->try_push(out, &correction.header)) { return; }
            // Fall back to a coalesced main-thread refresh under backpressure.
            if (flushing->m_host_params && flushing->m_host_params->rescan &&
                !flushing->m_rescan_values.exchange(true)) {
                flushing->request_callback();
            }
        }
    } else if ((h->type == CLAP_EVENT_NOTE_ON || h->type == CLAP_EVENT_NOTE_OFF) &&
               h->size >= sizeof(clap_event_note_t)) {
        // clap-wrapper translates VST3 notes to CLAP note events even for a MIDI-only port.
        const auto& note = *reinterpret_cast<const clap_event_note_t*>(h);
        if (note.port_index != 0 || note.channel < 0 || note.channel > 15 || note.key < 0 ||
            note.key > 127 || !std::isfinite(note.velocity)) {
            return;
        }
        const bool on = h->type == CLAP_EVENT_NOTE_ON;
        // CLAP velocity zero is still a note-on. MIDI 1 reserves zero for note-off.
        const auto velocity =
            std::clamp(std::clamp(note.velocity, 0.0, 1.0) * 127 + 0.5, on ? 1.0 : 0.0, 127.0);
        const std::array<uint8_t, 3> bytes = {
            static_cast<uint8_t>((on ? 0x90u : 0x80u) | static_cast<unsigned>(note.channel)),
            static_cast<uint8_t>(note.key),
            static_cast<uint8_t>(velocity)};
        proc.midi(bytes);
    } else if (h->type == CLAP_EVENT_MIDI && h->size >= sizeof(clap_event_midi_t)) {
        proc.midi(reinterpret_cast<const clap_event_midi_t*>(h)->data);
    } else if (h->type == CLAP_EVENT_MIDI2 && h->size >= sizeof(clap_event_midi2_t)) {
        proc.midi2(reinterpret_cast<const clap_event_midi2_t*>(h)->data);
    } else if (h->type == CLAP_EVENT_TRANSPORT && h->size >= sizeof(clap_event_transport_t)) {
        const auto& e = *reinterpret_cast<const clap_event_transport_t*>(h);
        transport = {};
        transport.m_playing = e.flags & CLAP_TRANSPORT_IS_PLAYING;
        if ((e.flags & CLAP_TRANSPORT_HAS_TEMPO) && std::isfinite(e.tempo) && e.tempo > 0) {
            transport.m_tempo = e.tempo;
            if (std::isfinite(e.tempo_inc)) { transport.m_tempo_increment = e.tempo_inc; }
        }
        if (e.flags & CLAP_TRANSPORT_HAS_TIME_SIGNATURE) {
            transport.m_numerator = e.tsig_num;
            transport.m_denominator = e.tsig_denom;
        }
        if (e.flags & CLAP_TRANSPORT_HAS_BEATS_TIMELINE) {
            transport.m_has_beat = true;
            transport.m_beat = static_cast<double>(e.song_pos_beats) / CLAP_BEATTIME_FACTOR;
        }
    }
}
void emit(Handle p, const clap_output_events_t* out) noexcept {
    if (!out) { return; }
    auto& i = instance(p);
    for (unsigned n = 0; n < 4096; ++n) {
        if (!i.m_retry && !i.m_processor->next_change(i.m_pending)) { return; }
        auto const& change = i.m_pending;
        if (change.m_kind == ChangeKind::Value) {
            clap_event_param_value_t e{};
            e.header = {.size = sizeof(e),
                        .time = 0,
                        .space_id = CLAP_CORE_EVENT_SPACE_ID,
                        .type = CLAP_EVENT_PARAM_VALUE,
                        .flags = CLAP_EVENT_IS_LIVE};
            e.note_id = e.port_index = e.channel = e.key = -1;
            e.param_id = change.m_id;
            e.value = change.m_value;
            i.m_retry = !out->try_push(out, &e.header);
        } else {
            const uint16_t type = change.m_kind == ChangeKind::Begin
                                      ? CLAP_EVENT_PARAM_GESTURE_BEGIN
                                      : CLAP_EVENT_PARAM_GESTURE_END;
            clap_event_param_gesture_t const e{.header = {.size = sizeof(e),
                                                          .time = 0,
                                                          .space_id = CLAP_CORE_EVENT_SPACE_ID,
                                                          .type = type,
                                                          .flags = CLAP_EVENT_IS_LIVE},
                                               .param_id = change.m_id};
            i.m_retry = !out->try_push(out, &e.header);
        }
        if (i.m_retry) { break; }
    }
    // A stopped host may never call process again. Request the next flush
    // from the main thread after backpressure or a full batch.
    if (i.m_host_params && !i.m_needs_flush.exchange(true)) { i.request_callback(); }
}
clap_process_status render(Handle p, const clap_process_t* b) noexcept {
    auto& proc = processor(p);
    if (!b->frames_count) { return CLAP_PROCESS_CONTINUE; }
    const auto& product = instance(p).m_product;
    auto const valid = [](const clap_audio_buffer_t* bus, uint32_t channels) {
        return bus && channels && bus->channel_count == channels && bus->data32 &&
               std::all_of(bus->data32, bus->data32 + channels, [](auto* ch) {
                   return ch != nullptr;
               });
    };
    if (b->frames_count > instance(p).m_max_frames || !b->audio_outputs_count ||
        !valid(b->audio_outputs, product.m_output_channels)) {
        return CLAP_PROCESS_ERROR;
    }
    const bool input = product.has_input() && b->audio_inputs_count;
    if ((input && !valid(b->audio_inputs, product.m_input_channels)) ||
        (!input && !product.m_instrument)) {
        return CLAP_PROCESS_ERROR;
    }
    b->audio_outputs[0].constant_mask = 0;
    Transport transport{};
    if (b->transport) { event(proc, &b->transport->header, transport); }
    uint32_t offset = 0;
    auto const run = [&](uint32_t end) {
        if (end <= offset) { return; }
        proc.process(input ? b->audio_inputs[0].data32 : nullptr,
                     b->audio_outputs[0].data32,
                     offset,
                     end - offset,
                     transport);
        const double n = end - offset;
        if (transport.m_playing && transport.m_has_beat) {
            if (transport.m_tempo > 0) {
                transport.m_beat +=
                    n * (transport.m_tempo + (n - 1) * transport.m_tempo_increment * 0.5) /
                    (60 * instance(p).m_rate);
            } else {
                transport.m_has_beat = false;
                transport.m_continue_beat = true;
            }
        }
        transport.m_tempo += n * transport.m_tempo_increment;
        offset = end;
    };
    if (auto* list = b->in_events) {
        for (uint32_t i = 0, n = list->size(list); i < n; ++i) {
            auto* h = list->get(list, i);
            if (!h || h->time > b->frames_count) { continue; }
            run(h->time);
            event(proc, h, transport);
        }
    }
    run(b->frames_count);
    emit(p, b->out_events);
    return CLAP_PROCESS_CONTINUE;
}
constexpr clap_plugin_audio_ports_t k_audio{
    .count = [](Handle p, bool input) -> uint32_t {
        return input && !instance(p).m_product.has_input() ? 0 : 1;
    },
    .get =
        [](Handle p, uint32_t index, bool input, clap_audio_port_info_t* info) {
            if (index || (input && !instance(p).m_product.has_input())) { return false; }
            *info = {};
            info->flags = CLAP_AUDIO_PORT_IS_MAIN;
            const auto& product = instance(p).m_product;
            info->channel_count = input ? product.m_input_channels : product.m_output_channels;
            info->port_type = info->channel_count == 1   ? CLAP_PORT_MONO
                              : info->channel_count == 2 ? CLAP_PORT_STEREO
                                                         : nullptr;
            info->in_place_pair = CLAP_INVALID_ID;
            std::strcpy(info->name, input ? "Input" : "Output");
            return true;
        }};
constexpr clap_plugin_note_ports_t k_notes{
    .count = [](Handle, bool input) -> uint32_t { return input ? 1 : 0; },
    .get =
        [](Handle p, uint32_t index, bool input, clap_note_port_info_t* info) {
            if (index || !input) { return false; }
            *info = {.id = 0,
                     .supported_dialects = CLAP_NOTE_DIALECT_MIDI,
                     .preferred_dialect = CLAP_NOTE_DIALECT_MIDI,
                     .name = "MIDI"};
            if (instance(p).m_product.m_mpe) {
                info->supported_dialects |= CLAP_NOTE_DIALECT_MIDI_MPE;
            }
            if (instance(p).m_product.m_midi2) {
                info->supported_dialects |= CLAP_NOTE_DIALECT_MIDI2;
            }
            return true;
        }};
constexpr clap_plugin_params_t k_params{
    .count = [](Handle p) -> uint32_t {
        return static_cast<uint32_t>(processor(p).parameters().size());
    },
    .get_info =
        [](Handle p, uint32_t i, clap_param_info_t* info) {
            auto const params = processor(p).parameters();
            if (i >= params.size()) { return false; }
            const auto& a = params[i];
            *info = {};
            info->id = a.m_id;
            if (a.m_automatable) { info->flags |= CLAP_PARAM_IS_AUTOMATABLE; }
            if (a.m_stepped) { info->flags |= CLAP_PARAM_IS_STEPPED; }
            std::snprintf(info->module, sizeof(info->module), "%s", a.m_module);
            std::snprintf(info->name, sizeof(info->name), "%s", a.m_name);
            info->min_value = a.m_minimum;
            info->max_value = a.m_maximum;
            info->default_value = a.m_initial;
            return true;
        },
    .get_value =
        [](Handle p, clap_id id, double* v) {
            if (!processor(p).find(id)) { return false; }
            *v = processor(p).value(id);
            return true;
        },
    .value_to_text =
        [](Handle p, clap_id id, double v, char* out, uint32_t n) {
            const auto* param = processor(p).find(id);
            if (!n || !param) { return false; }
            int const written =
                std::snprintf(out, n, "%.17g%s%s", v, *param->m_unit ? " " : "", param->m_unit);
            return written > 0 && std::cmp_less(written, n);
        },
    .text_to_value =
        [](Handle p, clap_id id, const char* text, double* v) {
            const auto* param = processor(p).find(id);
            char* tail = nullptr;
            *v = std::strtod(text, &tail);
            if (!param || tail == text) { return false; }
            const bool valid_suffix =
                !*tail || (*tail == ' ' && *param->m_unit && !std::strcmp(tail + 1, param->m_unit));
            return valid_suffix && *v >= param->m_minimum && *v <= param->m_maximum;
        },
    .flush =
        [](Handle p, const clap_input_events_t* list, const clap_output_events_t* out) {
            emit(p, out);
            Transport t;
            for (uint32_t i = 0, n = list->size(list); i < n; ++i) {
                event(processor(p), list->get(list, i), t, &instance(p), out);
            }
        }};
constexpr clap_plugin_state_t k_state{
    .save =
        [](Handle p, const clap_ostream_t* out) {
            try {
                auto data = processor(p).save();
                for (size_t pos = 0; pos < data.size();) {
                    auto const n = out->write(out, data.data() + pos, data.size() - pos);
                    if (n <= 0 || static_cast<size_t>(n) > data.size() - pos) { return false; }
                    pos += n;
                }
                return true;
            } catch (...) { return false; }
        },
    .load =
        [](Handle p, const clap_istream_t* in) {
            try {
                std::string data;
                std::array<char, 4096> buf;
                for (;;) {
                    auto const n = in->read(in, buf.data(), buf.size());
                    if (!n) {
                        if (!processor(p).load(data)) { return false; }
                        auto const& i = instance(p);
                        if (i.m_host_params && i.m_host_params->rescan) {
                            i.m_host_params->rescan(i.m_host, CLAP_PARAM_RESCAN_VALUES);
                        }
                        return true;
                    }
                    if (n < 0 || static_cast<size_t>(n) > buf.size() ||
                        data.size() + static_cast<size_t>(n) > 64ULL * 1024 * 1024) {
                        return false;
                    }
                    data.append(buf.data(), static_cast<size_t>(n));
                }
            } catch (...) { return false; }
        }};
#if defined(__APPLE__)
#include <TargetConditionals.h>  // IWYU pragma: keep
#if TARGET_OS_IPHONE
constexpr auto k_api = CLAP_WINDOW_API_UIKIT;
#else
constexpr auto k_api = CLAP_WINDOW_API_COCOA;
#endif
#elif defined(_WIN32)
constexpr auto k_api = CLAP_WINDOW_API_WIN32;
#else
constexpr auto k_api = CLAP_WINDOW_API_X11;
#endif
bool supports(Handle, const char* api, bool floating) {
    return !floating && api && !std::strcmp(api, k_api);
}
constexpr clap_plugin_gui_t k_gui{
    .is_api_supported = supports,
    .get_preferred_api =
        [](Handle, const char** api, bool* floating) {
            *api = k_api;
            *floating = false;
            return true;
        },
    .create =
        [](Handle p, const char* api, bool floating) {
            if (!supports(p, api, floating) || instance(p).m_editor) { return false; }
            try {
                instance(p).m_editor = processor(p).editor();
                return instance(p).m_editor != nullptr;
            } catch (...) { return false; }
        },
    .destroy = [](Handle p) { instance(p).m_editor.reset(); },
    .set_scale = [](Handle, double) { return false; },
    .get_size =
        [](Handle p, uint32_t* w, uint32_t* h) {
            *w = instance(p).m_product.m_width;
            *h = instance(p).m_product.m_height;
            return true;
        },
    .can_resize = [](Handle) { return true; },
    .get_resize_hints =
        [](Handle, clap_gui_resize_hints_t* h) {
            *h = {.can_resize_horizontally = true,
                  .can_resize_vertically = true,
                  .preserve_aspect_ratio = false,
                  .aspect_ratio_width = 0,
                  .aspect_ratio_height = 0};
            return true;
        },
    .adjust_size = [](Handle, uint32_t* w, uint32_t* h) { return *w > 0 && *h > 0; },
    .set_size =
        [](Handle p, uint32_t w, uint32_t h) {
            auto& i = instance(p);
            if (!i.m_editor || !w || !h) { return false; }
            i.m_product.m_width = w;
            i.m_product.m_height = h;
            i.m_editor->resize(w, h);
            return true;
        },
    .set_parent =
        [](Handle p, const clap_window_t* parent) {
            auto& i = instance(p);
            if (!i.m_editor || !supports(p, parent->api, false)) { return false; }
#ifdef __linux__
            return i.m_editor->attach(reinterpret_cast<void*>(parent->x11));
#else
            return i.m_editor->attach(parent->ptr);
#endif
        },
    .set_transient = [](Handle, const clap_window_t*) { return false; },
    .suggest_title = [](Handle, const char*) {},
    .show =
        [](Handle p) {
            if (!instance(p).m_editor) return false;
            instance(p).m_editor->visible(true);
            return true;
        },
    .hide =
        [](Handle p) {
            if (!instance(p).m_editor) return false;
            instance(p).m_editor->visible(false);
            return true;
        }};
const void* extension(Handle p, const char* id) {
    static constexpr tanh_auv3::Bridge k_bridge{
        .m_latency = [](Handle h) noexcept { return processor(h).latency(); },
        .m_value = [](Handle h, clap_id id) noexcept { return processor(h).value(id); }};
    if (!std::strcmp(id, tanh_auv3::k_bridge_id)) { return &k_bridge; }
    static constexpr clap_plugin_tail_t k_tail{
        [](Handle h) { return processor(h).tail_samples(); }};
    if (!std::strcmp(id, CLAP_EXT_TAIL)) { return &k_tail; }
    static const clap_plugin_latency_t k_latency{
        [](Handle h) { return instance(h).m_latency_samples; }};
    if (!std::strcmp(id, CLAP_EXT_LATENCY)) { return &k_latency; }
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) { return &k_audio; }
    if (!std::strcmp(id, CLAP_EXT_PARAMS)) { return &k_params; }
    if (!std::strcmp(id, CLAP_EXT_STATE)) { return &k_state; }
    if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS) && instance(p).m_product.m_midi) { return &k_notes; }
    if (!std::strcmp(id, CLAP_EXT_GUI) && instance(p).m_product.m_width &&
        instance(p).m_product.m_height) {
        return &k_gui;
    }
    return nullptr;
}
Handle create(const clap_plugin_factory_t* factory, const clap_host_t* host, const char* id) {
    auto& f = *static_cast<const Factory*>(factory);
    if (!host || !clap_version_is_compatible(host->clap_version) || !id ||
        std::strcmp(id, f.m_product.m_id) != 0) {
        return nullptr;
    }
    try {
        auto i = std::make_unique<Instance>();
        i->m_host = host;
        i->m_product = f.m_product;
        i->m_processor = f.m_product.m_create();
        if (!i->m_processor) { return nullptr; }
        i->m_plugin = {
            .desc = &f.m_descriptor,
            .plugin_data = i.get(),
            .init =
                [](Handle p) {
                    auto& i = instance(p);
                    i.m_features = static_cast<const clap_wrapper_standalone_features_t*>(
                        i.m_host->get_extension(i.m_host, CLAP_WRAPPER_STANDALONE_FEATURES));
                    i.m_state = static_cast<const clap_host_state_t*>(
                        i.m_host->get_extension(i.m_host, CLAP_EXT_STATE));
                    i.m_tail = static_cast<const clap_host_tail_t*>(
                        i.m_host->get_extension(i.m_host, CLAP_EXT_TAIL));
                    i.m_host_params = static_cast<const clap_host_params_t*>(
                        i.m_host->get_extension(i.m_host, CLAP_EXT_PARAMS));
                    try {
                        i.m_processor->connect(i);
                        return true;
                    } catch (...) { return false; }
                },
            .destroy = [](Handle p) { delete &instance(p); },
            .activate =
                [](Handle p, double rate, uint32_t, uint32_t max) {
                    try {
                        if (!std::isfinite(rate) || rate <= 0 || !max) { return false; }
                        instance(p).m_rate = rate;
                        instance(p).m_max_frames = max;
                        if (!processor(p).prepare(rate, max)) { return false; }
                        auto& i = instance(p);
                        const auto latency = i.m_processor->latency();
                        if (latency != i.m_latency_samples) {
                            i.m_latency_samples = latency;
                            if (auto* ext = static_cast<const clap_host_latency_t*>(
                                    i.m_host->get_extension(i.m_host, CLAP_EXT_LATENCY))) {
                                ext->changed(i.m_host);
                            }
                        }
                        return true;
                    } catch (...) { return false; }
                },
            .deactivate = [](Handle p) { processor(p).release(); },
            .start_processing = [](Handle) { return true; },
            .stop_processing = [](Handle) {},
            .reset = [](Handle p) { processor(p).reset(); },
            .process = render,
            .get_extension = extension,
            .on_main_thread =
                [](Handle p) {
                    auto& i = instance(p);
                    i.m_processor->main_thread();
                    if (i.m_rescan_values.exchange(false)) {
                        i.m_host_params->rescan(i.m_host, CLAP_PARAM_RESCAN_VALUES);
                    }
                    if (i.m_needs_flush.exchange(false)) { i.request_flush(); }
                }};
        return &i.release()->m_plugin;
    } catch (...) { return nullptr; }
}
}  // namespace
std::shared_ptr<const void> make_clap_factory(const Definition& d) {
    using Features = std::array<const char*, 3>;
    static constexpr std::array k_features{
        std::array{Features{CLAP_PLUGIN_FEATURE_AUDIO_EFFECT},
                   Features{CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_MONO},
                   Features{CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO}},
        std::array{Features{CLAP_PLUGIN_FEATURE_INSTRUMENT},
                   Features{CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_MONO},
                   Features{CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_STEREO}}};
    return std::make_shared<Factory>(Factory{
        {.get_plugin_count = [](const clap_plugin_factory_t*) -> uint32_t { return 1; },
         .get_plugin_descriptor =
             [](const clap_plugin_factory_t* f, uint32_t i) {
                 return i ? nullptr : &static_cast<const Factory*>(f)->m_descriptor;
             },
         .create_plugin = create},
        d,
        {.clap_version = CLAP_VERSION,
         .id = d.m_id,
         .name = d.m_name,
         .vendor = d.m_vendor,
         .url = "",
         .manual_url = "",
         .support_url = "",
         .version = d.m_version,
         .description = "",
         .features = k_features[d.m_instrument][d.m_output_channels <= 2 ? d.m_output_channels : 0]
                         .data()}});
}
}  // namespace thl::inline THL_ABI_NAMESPACE::plugin
