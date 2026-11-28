#pragma once

#include <tanh/core/AbiNamespace.h>

#include <cmath>
#include <cstddef>
#include <stdexcept>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/// Largest VarispeedSettings::m_max_speed prepare() accepts.
inline constexpr double k_varispeed_max_speed = 64.0;
/// Largest VarispeedSettings::m_zero_crossings prepare() accepts.
inline constexpr size_t k_varispeed_max_zero_crossings = 64;
/// Lowest sample rate prepare() accepts (Hz).
inline constexpr double k_varispeed_min_sample_rate = 1000.0;

/**
 * @brief Tuning of a VarispeedHead or VarispeedWriter, fixed at prepare().
 *
 * The cost per frame grows with the speed: at |speed| s > 1 the kernel has
 * about `2 * m_zero_crossings * s / 0.85` taps, so the worst case is at
 * `m_max_speed` (152 taps per source at the defaults).
 */
struct VarispeedSettings {
    double m_max_speed{8.0};     ///< largest |speed|; sizes the kernel
    size_t m_zero_crossings{8};  ///< sinc zero crossings per side at |speed| <= 1
};

/**
 * @brief Checks what prepare() is given.
 *
 * @throws std::invalid_argument for a sample rate below
 *         k_varispeed_min_sample_rate, a max speed that is not in
 *         (0, k_varispeed_max_speed], or zero crossings not in
 *         [1, k_varispeed_max_zero_crossings].
 */
inline void validate_varispeed_settings(double sample_rate, const VarispeedSettings& settings) {
    if (!(sample_rate >= k_varispeed_min_sample_rate) || !std::isfinite(sample_rate)) {
        throw std::invalid_argument("Varispeed: sample rate below 1000 Hz or not finite");
    }
    if (!(settings.m_max_speed > 0.0) || !(settings.m_max_speed <= k_varispeed_max_speed)) {
        throw std::invalid_argument("Varispeed: max speed not in (0, 64]");
    }
    if (settings.m_zero_crossings < 1 ||
        settings.m_zero_crossings > k_varispeed_max_zero_crossings) {
        throw std::invalid_argument("Varispeed: zero crossings not in [1, 64]");
    }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
