// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace thl::inline THL_ABI_NAMESPACE::plugin {
struct Parameter {
    uint32_t m_id;
    const char* m_name;
    double m_minimum, m_maximum, m_initial;
    const char* m_module = "";
    const char* m_unit = "";
    bool m_stepped = false;
    bool m_automatable = true;
};
struct Transport {
    double m_tempo = 0;
    double m_beat = 0;
    bool m_playing = false;
    bool m_has_beat = false;
    // A previous segment supplied beat alone. Continue with the estimated tempo.
    bool m_continue_beat = false;
    uint16_t m_numerator = 0, m_denominator = 0;
    double m_tempo_increment = 0;
};
struct Editor {
    virtual ~Editor() = default;
    virtual bool attach(void* parent) = 0;
    virtual void resize(uint32_t width, uint32_t height) = 0;
    virtual void visible(bool show) = 0;
};
enum class ChangeKind { Begin, Value, End };
struct Change {
    uint32_t m_id;
    ChangeKind m_kind;
    double m_value;
};
struct Host {
    virtual ~Host() = default;
    virtual bool standalone() const noexcept { return false; }
    virtual bool has_device_settings() const noexcept { return false; }
    virtual void show_device_settings() {}
    // Main thread. Use for persisted changes outside parameter automation.
    virtual void mark_state_dirty() noexcept {}
    // Audio thread. Publish the new tail before calling this.
    virtual void tail_changed() noexcept {}
    virtual void request_restart() noexcept {}
    virtual void request_callback() noexcept = 0;
    virtual void request_flush() noexcept = 0;
};
struct TANH_API Processor {
    // The host outlives the processor. Deliver non-realtime notifications in main_thread().
    virtual void connect(Host&) {}
    virtual void main_thread() {}
    virtual bool next_change(Change&) noexcept { return false; }
    virtual ~Processor() = default;
    virtual bool prepare(double rate, uint32_t max_frames) = 0;
    virtual uint32_t latency() const noexcept { return 0; }
    // Read on main and audio threads. INT32_MAX or larger means infinite.
    virtual uint32_t tail_samples() const noexcept { return 0; }
    virtual void release() noexcept {}
    virtual void reset() noexcept {}
    // Non-interleaved audio. Instrument input may be null. Blocks split at host events.
    virtual void process(float* const* input,
                         float* const* output,
                         uint32_t offset,
                         uint32_t frames,
                         const Transport&) noexcept TANH_NONBLOCKING_FUNCTION = 0;
    virtual void midi(std::span<const uint8_t, 3>) noexcept {}
    virtual void midi2(std::span<const uint32_t, 4>) noexcept {}
    virtual std::span<const Parameter> parameters() const noexcept { return {}; }
    virtual double value(uint32_t) const noexcept { return 0; }
    virtual void set_value(uint32_t, double) noexcept {}
    virtual std::string save() const { return {}; }
    virtual bool load(std::string_view) { return false; }
    virtual std::unique_ptr<Editor> editor() { return {}; }
    const Parameter* find(uint32_t id) const noexcept;
};
struct Definition {
    const char *m_id, *m_name, *m_vendor, *m_version;
    std::unique_ptr<Processor> (*m_create)();
    bool m_instrument = false, m_midi = false;
    uint32_t m_width = 0, m_height = 0;
    bool m_instrument_input = false, m_midi2 = false, m_mpe = false;
    uint32_t m_input_channels = 2, m_output_channels = 2;
    bool has_input() const noexcept { return !m_instrument || m_instrument_input; }
};
}  // namespace thl::inline THL_ABI_NAMESPACE::plugin
