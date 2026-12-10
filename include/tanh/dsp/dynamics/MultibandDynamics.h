#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Buffer.h>
#include <tanh/core/BufferView.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/dynamics/GainComputer.h>
#include <tanh/dsp/dynamics/LevelDetector.h>
#include <tanh/dsp/utils/BandSplitter.h>
#include <tanh/dsp/utils/Decibels.h>
#include <tanh/dsp/utils/DelayProcessor.h>
#include <tanh/dsp/utils/EnvelopeFollower.h>
#include <tanh/dsp/utils/ParameterValue.h>
#include <tanh/dsp/utils/SmoothedValue.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace thl::inline THL_ABI_NAMESPACE::dsp::dynamics {

/**
 * @brief Three-band upward and downward compression: quiet parts of every band raised, loud
 * parts lowered, both at once.
 *
 * The input is split into a low, a mid and a high band (BandSplitter: fourth-order
 * Linkwitz-Riley crossovers in series, so the bands sum to the input through all-passes). Each
 * band has one detector: its channels' powers (LevelDetector), their mean
 * (link_powers(), StereoLink::Average) and an attack and release on that power
 * (utils::EnvelopeFollower), so both curves read the same level and every channel gets the same
 * gain. The defaults of attack and release differ per band (k_band_default_times_ms): slow in
 * the low band, where a fast detector would follow single cycles and distort, fast in the high
 * band. Time scales them all.
 *
 * Two static curves (GainComputer) share the knee:
 *
 * - Below: upward compression under the Below threshold at 1:ratio, capped at the upward range;
 * - Above: downward compression over the Above threshold at ratio:1 (infinity limits), capped
 *   at the downward range.
 *
 * A band's gain in dB is amount · (fade · below + above + makeup) + band gain:
 *
 * - fade rises from 0 at the noise floor to 1 at k_noise_floor_fade_db above it
 *   (utils::smoothstep()), so silence and noise are not raised to the full upward gain, and the
 *   first sound after a silence starts from a lower gain;
 * - with auto makeup, makeup is minus the curves' gain at the reference level, so a band at that
 *   level keeps it whatever the thresholds and ratios;
 * - amount 0 leaves the band gains alone (and the crossovers' all-passes).
 *
 * Solo: once any band is soloed, the others are muted. Bypassing Below or Above drops that
 * curve, and its makeup. Input gain drives the detectors and the output alike.
 *
 * Smoothing: amount, makeup, band gains, solo, input and output gain glide over
 * k_ramp_seconds. A change of a threshold, ratio, knee, range or bypass takes effect at once
 * but starts from the gain the band had: the difference to the new curves at the band's level
 * fades out over the same time, so any number of changes, even during a fade, are continuous.
 * The detected gain is not smoothed further, so a hit is brought down at the attack time.
 *
 * Lookahead delays the bands' audio, not their detectors, so a band's gain falls before a loud
 * sound reaches it and a hit after a quiet passage overshoots less. latency_samples() is the
 * lookahead (its maximum, k_max_lookahead_ms, is max_latency_samples()); the default, 0, adds no
 * latency. A change of the lookahead crossfades from the old delay to the new over
 * k_ramp_seconds (DelayProcessor); latency_samples() moves at once. Even so, like any strong
 * upward compressor it can peak above its input: follow it with a limiter where peaks matter.
 *
 * A derived class gives the global parameters through get_parameter_float() and each band's
 * through get_band_parameter_float(); all are read at the start of every process() call, at
 * @p modulation_offset (process_modulated() applies them at its change points). A NaN becomes
 * the parameter's default (k_parameter_ranges, k_band_parameter_ranges), the rest is clamped.
 * The crossovers are CrossoverLow and CrossoverHigh, applied together
 * (BandSplitter::set_frequencies()). A non-finite input sample is read as silence, so it cannot
 * leave the crossovers non-finite.
 *
 * process_with_dry() writes the sum of the bands before any gain: the input through the
 * crossovers' all-passes, in phase with the output (a dry signal matches the phase only, never
 * the latency: BaseProcessor::process_with_dry()).
 *
 * The meters (any thread) hold each band's detected level and gain at the end of the last block,
 * for a display of the level against the two thresholds.
 *
 * Threads: prepare() allocates (audio stopped); process() and reset() are real-time safe.
 */
class TANH_API MultibandDynamicsImpl : public utils::BandSplitter {
public:
    static constexpr size_t k_num_bands = 3;
    static constexpr size_t k_crossover_order = 4;
    static constexpr size_t k_max_channels = 16;
    static constexpr double k_ramp_seconds = 0.02;
    /// Over this many dB above the noise floor the upward gain fades in (a smoothstep).
    static constexpr float k_noise_floor_fade_db = 12.0f;
    static constexpr float k_max_lookahead_ms = 10.0f;

    MultibandDynamicsImpl();

    void prepare(const double& sample_rate,
                 const size_t& samples_per_block,
                 const size_t& num_channels) override;
    void process(thl::core::BufferView buffer,
                 uint32_t modulation_offset = 0) TANH_NONBLOCKING_FUNCTION override;
    void process_with_dry(thl::core::BufferView buffer,
                          uint32_t modulation_offset,
                          thl::core::BufferView dry) TANH_NONBLOCKING_FUNCTION override;
    /// Clears the crossovers and the detectors; the gains and glides end at their targets.
    void reset() TANH_NONBLOCKING_FUNCTION override;

    /// Band @p band's (< k_num_bands) detected level at the end of the last block, in dB (after
    /// the input gain).
    [[nodiscard]] float band_level_db(size_t band) const {
        return m_meters[band].m_level_db.load(std::memory_order_relaxed);
    }
    /// Band @p band's (< k_num_bands) gain at the end of the last block, in dB (band gain and
    /// solo included).
    [[nodiscard]] float band_gain_db(size_t band) const {
        return m_meters[band].m_gain_db.load(std::memory_order_relaxed);
    }

protected:
    enum Parameter {
        Amount = 0,      ///< 0 (no dynamics) to 1
        Time,            ///< factor on every attack and release
        InputGain,       ///< dB
        OutputGain,      ///< dB
        CrossoverLow,    ///< Hz, between the low and the mid band
        CrossoverHigh,   ///< Hz, between the mid and the high band
        Knee,            ///< dB, of both curves
        UpwardRange,     ///< dB, the most a band is raised
        DownwardRange,   ///< dB, the most a band is lowered
        AutoMakeup,      ///< > 0.5 on
        ReferenceLevel,  ///< dBFS, the level auto makeup keeps
        NoiseFloor,      ///< dBFS, below it no upward gain (k_noise_floor_fade_db to full)
        Lookahead,       ///< ms, the latency

        NumParameters
    };

    enum BandParameter {
        BelowThreshold = 0,  ///< dB
        BelowRatio,          ///< 1:ratio upward compression
        AboveThreshold,      ///< dB
        AboveRatio,          ///< ratio:1 downward compression, up to infinity
        Attack,              ///< ms
        Release,             ///< ms
        Gain,                ///< dB, after the dynamics
        BypassBelow,         ///< > 0.5 on
        BypassAbove,         ///< > 0.5 on
        Solo,                ///< > 0.5 on

        NumBandParameters
    };

    /// Every global parameter's default and range. A NaN reads as the default, the rest is
    /// clamped.
    static constexpr std::array<utils::ParameterRange, NumParameters> k_parameter_ranges{{
        {.m_default = 1.0f, .m_min = 0.0f, .m_max = 1.0f},                // Amount
        {.m_default = 1.0f, .m_min = 0.1f, .m_max = 10.0f},               // Time
        {.m_default = 0.0f, .m_min = -24.0f, .m_max = 24.0f},             // InputGain
        {.m_default = 0.0f, .m_min = -24.0f, .m_max = 24.0f},             // OutputGain
        {.m_default = 120.0f, .m_min = 20.0f, .m_max = 2000.0f},          // CrossoverLow
        {.m_default = 2500.0f, .m_min = 200.0f, .m_max = 16000.0f},       // CrossoverHigh
        {.m_default = 6.0f, .m_min = 0.0f, .m_max = 24.0f},               // Knee
        {.m_default = 30.0f, .m_min = 0.0f, .m_max = 48.0f},              // UpwardRange
        {.m_default = 40.0f, .m_min = 0.0f, .m_max = 60.0f},              // DownwardRange
        {.m_default = 1.0f, .m_min = 0.0f, .m_max = 1.0f},                // AutoMakeup
        {.m_default = -18.0f, .m_min = -60.0f, .m_max = 0.0f},            // ReferenceLevel
        {.m_default = -72.0f, .m_min = -120.0f, .m_max = -30.0f},         // NoiseFloor
        {.m_default = 0.0f, .m_min = 0.0f, .m_max = k_max_lookahead_ms},  // Lookahead
    }};

    /// Every band parameter's default and range, the same for every band, except the defaults of
    /// Attack and Release, which are k_band_default_times_ms (the mid band's are in here).
    static constexpr std::array<utils::ParameterRange, NumBandParameters> k_band_parameter_ranges{{
        {.m_default = -40.0f, .m_min = -90.0f, .m_max = 0.0f},  // BelowThreshold
        {.m_default = 4.0f, .m_min = 1.0f, .m_max = 20.0f},     // BelowRatio
        {.m_default = -30.0f, .m_min = -60.0f, .m_max = 0.0f},  // AboveThreshold
        {.m_default = 8.0f,
         .m_min = 1.0f,
         .m_max = std::numeric_limits<float>::infinity()},      // AboveRatio
        {.m_default = 3.0f, .m_min = 0.0f, .m_max = 200.0f},    // Attack
        {.m_default = 60.0f, .m_min = 1.0f, .m_max = 2000.0f},  // Release
        {.m_default = 0.0f, .m_min = -24.0f, .m_max = 24.0f},   // Gain
        {.m_default = 0.0f, .m_min = 0.0f, .m_max = 1.0f},      // BypassBelow
        {.m_default = 0.0f, .m_min = 0.0f, .m_max = 1.0f},      // BypassAbove
        {.m_default = 0.0f, .m_min = 0.0f, .m_max = 1.0f},      // Solo
    }};

    /// The default Attack and Release (ms) of the low, mid and high band.
    static constexpr std::array<std::array<float, k_num_bands>, 2> k_band_default_times_ms{{
        {15.0f, 3.0f, 1.0f},     // Attack
        {150.0f, 60.0f, 30.0f},  // Release
    }};

    virtual float get_parameter_float(Parameter parameter, uint32_t modulation_offset = 0) = 0;
    virtual float get_band_parameter_float(BandParameter parameter,
                                           size_t band,
                                           uint32_t modulation_offset = 0) = 0;

    float get_crossover_parameter_float(size_t crossover, uint32_t modulation_offset) override;

private:
    /// A band's two curves, as read last.
    struct Curves {
        GainComputer m_below;  // UpwardCompression
        GainComputer m_above;  // DownwardCompression
        bool m_below_on = true;
        bool m_above_on = true;
    };

    struct Band {
        Curves m_curves;  // as read last
        bool m_solo = false;
        utils::EnvelopeFollower m_follower;  // of the channels' mean power
        utils::DelayProcessor m_lookahead;
        utils::SmoothedValue m_curve_offset;  // dB, the gain before a curve change, fading to 0
        utils::SmoothedValue m_makeup;        // dB
        utils::SmoothedValue m_gain;          // dB
        utils::SmoothedValue m_level;         // 1, or 0 while another band is soloed
        float m_last_gain_db = 0.0f;          // for the meter
    };

    struct Meter {
        std::atomic<float> m_level_db{utils::k_min_db};
        std::atomic<float> m_gain_db{0.0f};
    };

    [[nodiscard]] float value(Parameter parameter,
                              uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION;
    [[nodiscard]] float band_value(BandParameter parameter,
                                   size_t band,
                                   uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION;
    void read_parameters(uint32_t modulation_offset) TANH_NONBLOCKING_FUNCTION;
    /// @p curves' gain in dB at @p level_db: no makeup, band gain or solo.
    [[nodiscard]] float curve_db(const Curves& curves,
                                 float level_db) const TANH_NONBLOCKING_FUNCTION;
    /// The noise floor's fade of the upward gain at @p level_db: 0 to 1.
    [[nodiscard]] float floor_fade(float level_db) const TANH_NONBLOCKING_FUNCTION;
    void process_band_dynamics(thl::core::BufferView band_buffer,
                               size_t band_index) TANH_NONBLOCKING_FUNCTION;

    double m_sample_rate = 48000.0;
    size_t m_num_channels = 0;        // prepared, at most k_max_channels
    float m_noise_floor_db = -72.0f;  // as read last
    std::array<Band, k_num_bands> m_bands;
    std::array<Meter, k_num_bands> m_meters;

    // Detection, one sample of every channel at a time.
    std::array<LevelDetector, k_max_channels> m_detectors;  // Peak: the squares
    std::array<float, k_max_channels> m_powers{};

    // Glides shared by the bands, and the block's values of the first two.
    utils::SmoothedValue m_amount;
    utils::SmoothedValue m_input_gain;   // linear
    utils::SmoothedValue m_output_gain;  // linear
    thl::core::Buffer<float> m_amounts;
    thl::core::Buffer<float> m_input_gains;

    thl::core::Buffer<float> m_band;   // every band but the first
    thl::core::Buffer<float> m_gains;  // one band's gain for the block
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::dynamics
