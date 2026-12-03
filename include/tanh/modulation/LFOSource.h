#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/modulation/ModulationSource.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::modulation {

enum class LFOWaveform {
    Sine = 0,
    Triangle = 1,
    Saw = 2,      // ramp up: -1 -> +1 across one cycle
    SawDown = 3,  // ramp down: +1 -> -1 across one cycle
    Square = 4,
    SampleAndHold = 5,
    Noise = 6,  // smooth random: a fresh target every cycle, eased into from the last
    Steps = 7,  // the host's table (table_size() / table_value()), one step per entry
    Table = 8,  // the host's table read as a drawn shape, interpolated between entries
};

enum class LFOPolarity { Bipolar = 0, Unipolar = 1 };

class TANH_API LFOSourceImpl : public ModulationSource {
public:
    LFOSourceImpl() : ModulationSource(k_global_scope) {}
    ~LFOSourceImpl() override = default;

    void prepare(double sample_rate, size_t samples_per_block, uint32_t voice_count) override;
    void process(size_t num_samples, size_t offset = 0) override;

    // Reset the fade-in envelope to zero. Call when the LFO becomes active so
    // its output ramps in over `FadeIn` seconds.
    void reset_fade_in();

    // Lock-free getters for the UI/viz thread. Updated once per block at the
    // end of process(). Defaults are safe across the prepare() barrier.
    [[nodiscard]] float current_phase() const noexcept {
        return m_phase_atomic.load(std::memory_order_relaxed);
    }
    [[nodiscard]] float current_fade_in() const noexcept {
        return m_fade_in_atomic.load(std::memory_order_relaxed);
    }

protected:
    enum Parameter {
        Frequency = 0,
        Waveform = 1,
        Decimation = 2,
        PhaseOffset = 3,  // float 0..1, added to phase before sampling
        Bias = 4,         // float, DC offset added to output
        PulseWidth = 5,   // float 0..1, square duty cycle (0.5 = symmetric)
        Depth = 6,        // float 0..1, scales output amplitude
        Polarity = 7,     // int LFOPolarity (0 bipolar, 1 unipolar)
        Smooth = 8,       // float 0..1: rounds the shape over up to half a cycle
                          // (centred, peaks kept); Steps: glide time (1 = ~1s tau)
        FadeIn = 9,       // float seconds, time for fade-in ramp 0 -> 1
        NumParameters = 10
    };

    /// Sets the phase that the next process() starts from, for an LFO that follows an
    /// external timeline (a tempo-synced LFO locked to the transport's beat, so it
    /// follows tempo changes and jumps). @p phase is unwrapped (cycles, e.g. beat /
    /// beats per cycle): its integer part is the cycle, so a Sample & Hold value is
    /// latched once per cycle even when the snap lands across a wrap that process()
    /// missed (or already took). Audio thread.
    void set_phase(double phase) noexcept;

    /// Starts a new cycle at @p phase (unwrapped, as for set_phase()), e.g. on a note:
    /// S&H latches and Noise draws a fresh target even if the cycle number is the same.
    /// Audio thread.
    void restart_cycle(double phase) noexcept;

    /// The table Steps and Table read, in [-1, 1]; a host that uses them
    /// overrides both. Called on the audio thread at the decimation rate, so
    /// it must be real-time safe. An empty table outputs 0.
    [[nodiscard]] virtual size_t table_size() const { return 0; }
    [[nodiscard]] virtual float table_value(size_t /*index*/) const { return 0.0f; }

private:
    template <typename T>
    T get_parameter(Parameter parameter, uint32_t modulation_offset = 0);

    // Steps / Table at `phase` (wrapped to [0, 1)): one entry per step, or a
    // Catmull-Rom curve through the entries that wraps from the last to the first.
    float sample_table(float phase, bool interpolate) const;

    virtual float get_parameter_float(Parameter parameter, uint32_t modulation_offset = 0) = 0;
    virtual int get_parameter_int(Parameter parameter, uint32_t modulation_offset = 0) = 0;

    // Pure waveform sampler (no bias/depth/polarity/slew). Caller wraps the
    // phase argument into [0, 1). For SampleAndHold the value is read from
    // m_held_value rather than computed here.
    static float generate_sample_basic(float phase, LFOWaveform waveform, float pulse_width);

    // Uniform [-1, +1] sample from a fast xorshift PRNG. Used to latch a new
    // value on phase wrap for SampleAndHold.
    float next_random();

    // A new cycle began: S&H latches, Noise moves on to a fresh target.
    void start_new_cycle();

    // Latches the first S&H values (this cycle's, the one before and the next).
    void ensure_held();

    // The raw shape at `rel` cycles from this cycle's start (unoffset phase;
    // -1 < rel < 2): S&H and Noise read the neighbouring cycles' values, the
    // periodic shapes wrap.
    float shape_at(float rel, LFOWaveform waveform, float phase_offset, float pulse_width) const;

    // The shape around `rel`, averaged over `window` cycles with a Hann
    // window: centred, so smoothing rounds corners without delaying the LFO.
    float windowed_at(float rel,
                      float window,
                      LFOWaveform waveform,
                      float phase_offset,
                      float pulse_width) const;

    // Smoothing scales a periodic shape's peak back to 1 by this factor;
    // cached for the last (waveform, window, pulse width).
    float smooth_gain(LFOWaveform waveform, float window, float pulse_width);

    double m_sample_rate = 48000.0;
    float m_phase = 0.0f;
    float m_phase_increment = 0.0f;
    // Cycle count for set_phase(): advanced by process() on a wrap.
    int64_t m_cycle = 0;
    bool m_cycle_valid = false;
    uint32_t m_samples_until_update = 0;

    // S&H state — latched on phase wrap. The previous and next cycles'
    // values are kept for smoothing across the latch.
    float m_held_prev = 0.0f;
    float m_held_value = 0.0f;
    float m_held_next = 0.0f;
    bool m_held_initialized = false;

    // Noise state: the cycle eases from m_noise_from to m_noise_to; on wrap
    // the target becomes the start and a fresh target is drawn. The knots
    // before and after are kept for smoothing across the wrap.
    float m_noise_prev = 0.0f;
    float m_noise_from = 0.0f;
    float m_noise_to = 0.0f;
    float m_noise_next = 0.0f;

    // Smoothing: the last output value (Steps glide slews it), the Hann
    // weights (filled in prepare) and the cached peak gain.
    static constexpr size_t k_smooth_taps = 33;
    std::array<float, k_smooth_taps> m_smooth_weights{};
    float m_smoothed_value = 0.0f;
    LFOWaveform m_gain_waveform = LFOWaveform::Sine;
    float m_gain_window = -1.0f;
    float m_gain_pulse_width = -1.0f;
    float m_gain = 1.0f;

    // Fade-in envelope state.
    float m_fade_in_value = 1.0f;

    // PRNG state for S&H.
    uint32_t m_prng_state = 0x12345678u;

    // Viz mirrors — written once per block at end of process().
    std::atomic<float> m_phase_atomic{0.0f};
    std::atomic<float> m_fade_in_atomic{1.0f};
};

template <>
inline float LFOSourceImpl::get_parameter<float>(Parameter p, uint32_t modulation_offset) {
    return get_parameter_float(p, modulation_offset);
}

template <>
inline int LFOSourceImpl::get_parameter<int>(Parameter p, uint32_t modulation_offset) {
    return get_parameter_int(p, modulation_offset);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::modulation
