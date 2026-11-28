#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail {

/**
 * @brief Tabulated windowed-sinc kernel for band-limited reads at a
 * fractional position and a variable cutoff.
 *
 * The prototype is `sinc(u) * kaiser(u / Z)` for |u| < Z zero crossings,
 * tabulated at k_phases entries per zero crossing and linearly interpolated
 * between entries. compute() stretches it by `stretch` >= 1: the cutoff
 * becomes `1 / stretch` of the Nyquist frequency and the kernel spans
 * `2 * Z * stretch` frames. The weights are normalised to sum to one, so DC
 * passes at unity at any cutoff and any fraction. At stretch 1 and fraction
 * 0 the weights are exactly one tap of 1 (a read on a frame returns it).
 *
 * The transition band's width scales with 1 / Z. With the default 8 zero
 * crossings it spans about +-0.32 of the cutoff around its -6 dB point
 * (1.3 x the cutoff is 63 dB down, 1.35 x is 80 dB down); with 4 it is
 * twice as wide (1.6 x is 63 dB down, 1.7 x is 80 dB down); with 16 half.
 * stretch_for_speed() therefore puts the cutoff of a decimating read below
 * the folding frequency, so that with 8 or more zero crossings what folds
 * into the audible band is in the stopband.
 *
 * Shared by VarispeedHead and VarispeedWriter; not API.
 *
 * @par Real-Time Safety
 * prepare() allocates; compute() and the getters are real-time safe.
 */
class SincKernel {
public:
    /// Table entries per zero crossing.
    static constexpr size_t k_phases = 512;
    /// Kaiser window shape: about 80 dB stopband attenuation.
    static constexpr double k_kaiser_beta = 8.0;
    /// Most zero crossings per side prepare() tabulates.
    static constexpr size_t k_max_zero_crossings = 64;
    /// Largest stretch prepare() sizes for.
    static constexpr double k_max_stretch = 128.0;
    /// Cutoff of a fast read as a fraction of its folding frequency.
    static constexpr double k_cutoff_margin = 0.85;
    /// Ratio at which the margin is fully in: it ramps in from ratio 1.
    static constexpr double k_margin_ramp_end = 1.25;

    /**
     * @brief The stretch for a read that advances `ratio` source frames per
     * output frame (|speed| for a play head).
     *
     * 1 up to ratio 1 (the full band, exact at ratio 1). Above, the cutoff is
     * `k_cutoff_margin / ratio` of the Nyquist frequency, the margin ramping
     * in linearly between ratio 1 and k_margin_ramp_end so the stretch is
     * continuous. From ratio 1.25 on, with 8 zero crossings, anything that
     * would fold to below 0.83 x the output's Nyquist frequency (20 kHz at
     * 48 kHz) is at least 80 dB down; with 4 zero crossings that holds only
     * below about 0.55 x (13 kHz), and 60 dB below about 0.64 x (15 kHz).
     * The margin does not depend on Z.
     */
    [[nodiscard]] static double stretch_for_speed(double ratio) noexcept TANH_NONBLOCKING_FUNCTION {
        double const r = std::abs(ratio);
        if (!(r > 1.0)) { return 1.0; }  // also NaN
        double const ramp = std::min(1.0, (r - 1.0) / (k_margin_ramp_end - 1.0));
        return r / (1.0 - (1.0 - k_cutoff_margin) * ramp);
    }

    /// Which frames a set of weights covers: frames `floor(position) + m_first`
    /// up to `floor(position) + m_first + m_count - 1`.
    struct Taps {
        std::int64_t m_first{0};
        size_t m_count{0};
    };

    /// Tabulates the prototype with `zero_crossings` per side (kept within
    /// [1, k_max_zero_crossings]) and sizes it for stretches up to
    /// `max_stretch` (kept within [1, k_max_stretch]). Allocates.
    void prepare(size_t zero_crossings, double max_stretch) {
        m_zero_crossings = std::clamp<size_t>(zero_crossings, 1, k_max_zero_crossings);
        m_max_stretch = std::isfinite(max_stretch) ? std::clamp(max_stretch, 1.0, k_max_stretch)
                                                   : k_max_stretch;
        m_max_half =
            static_cast<size_t>(std::ceil(static_cast<double>(m_zero_crossings) * m_max_stretch));

        size_t const entries = m_zero_crossings * k_phases;
        m_table.assign(entries + 1, 0.0f);
        auto const zc = static_cast<double>(m_zero_crossings);
        double const norm = 1.0 / bessel_i0(k_kaiser_beta);
        for (size_t i = 0; i < entries; ++i) {
            if (i % k_phases == 0) { continue; }  // zero crossings stay exactly 0
            double const u = static_cast<double>(i) / static_cast<double>(k_phases);
            double const x = u / zc;
            double const window = bessel_i0(k_kaiser_beta * std::sqrt(1.0 - x * x)) * norm;
            double const sinc = std::sin(std::numbers::pi * u) / (std::numbers::pi * u);
            m_table[i] = static_cast<float>(sinc * window);
        }
        m_table[0] = 1.0f;
    }

    [[nodiscard]] bool prepared() const noexcept TANH_NONBLOCKING_FUNCTION {
        return !m_table.empty();
    }

    /// Zero crossings per side at stretch 1.
    [[nodiscard]] size_t zero_crossings() const noexcept { return m_zero_crossings; }

    /// Largest stretch compute() honours.
    [[nodiscard]] double max_stretch() const noexcept { return m_max_stretch; }

    /// Most weights compute() writes: the size of its `weights` buffer.
    [[nodiscard]] size_t max_taps() const noexcept { return 2 * m_max_half; }

    /**
     * @brief Weights for a read at `fraction` (in [0, 1]) past a frame.
     *
     * @param fraction position minus floor(position)
     * @param stretch  kernel stretch, clamped to [1, max_stretch()] (NaN
     *                 counts as 1); the cutoff is `1 / stretch` of the
     *                 Nyquist frequency
     * @param weights  at least max_taps() floats; the first `m_count` are written
     * @return the frames the weights apply to, relative to floor(position)
     */
    Taps compute(double fraction,
                 double stretch,
                 std::span<float> weights) const noexcept TANH_NONBLOCKING_FUNCTION {
        double const s = std::isnan(stretch) ? 1.0 : std::clamp(stretch, 1.0, m_max_stretch);
        auto half = static_cast<size_t>(std::ceil(static_cast<double>(m_zero_crossings) * s));
        half = std::clamp<size_t>(half, 1, m_max_half);
        size_t const count = 2 * half;
        if (m_table.empty() || weights.size() < count) { return {}; }

        // Tap j sits at t = j - (half - 1) - fraction frames from the read position;
        // its table index is |t| / stretch * k_phases.
        double const scale = static_cast<double>(k_phases) / s;
        auto const end = static_cast<double>(m_table.size() - 1);
        double const t0 = -static_cast<double>(half - 1) - fraction;
        float sum = 0.0f;
        for (size_t j = 0; j < count; ++j) {
            double const u = std::abs(t0 + static_cast<double>(j)) * scale;
            float w = 0.0f;
            if (u < end) {
                auto const index = static_cast<size_t>(u);
                auto const blend = static_cast<float>(u - static_cast<double>(index));
                w = m_table[index] + blend * (m_table[index + 1] - m_table[index]);
            }
            weights[j] = w;
            sum += w;
        }
        float const gain = 1.0f / sum;
        for (size_t j = 0; j < count; ++j) { weights[j] *= gain; }
        return {.m_first = -static_cast<std::int64_t>(half - 1), .m_count = count};
    }

private:
    // Modified Bessel function of the first kind, order 0 (power series).
    static double bessel_i0(double x) {
        double const q = x * x * 0.25;
        double term = 1.0;
        double sum = 1.0;
        for (int k = 1; k < 64 && term > 1e-17 * sum; ++k) {
            term *= q / (static_cast<double>(k) * static_cast<double>(k));
            sum += term;
        }
        return sum;
    }

    std::vector<float> m_table;  // prototype for u = 0 .. Z, k_phases entries per crossing
    size_t m_zero_crossings{8};
    double m_max_stretch{1.0};
    size_t m_max_half{8};  // ceil(Z * max_stretch)
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail
