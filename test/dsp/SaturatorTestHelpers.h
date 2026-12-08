#pragma once

// What the saturator's tests share: a saturator with plain settable parameters, and the signals
// and measurements they use (test_Saturator.cpp, test_DspAllocation.cpp).

#include <tanh/dsp/fx/Saturator.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace saturator_test {

constexpr double k_rate = 48000.0;

/// A saturator whose parameters are plain members; it keeps the offsets they were read at.
class TestSaturator : public thl::dsp::fx::SaturatorImpl {
public:
    using SaturatorImpl::SaturatorImpl;

    float m_drive_db = 0.0f;
    float m_asymmetry = 0.0f;
    float m_antialiasing = 1.0f;
    std::vector<uint32_t> m_read_offsets;  // Drive's, once per read; reserve() before RT use

    void set_drive_db(float drive_db) TANH_NONBLOCKING_FUNCTION { m_drive_db = drive_db; }
    void set_asymmetry(float asymmetry) TANH_NONBLOCKING_FUNCTION { m_asymmetry = asymmetry; }
    void set_antialiasing(bool on) TANH_NONBLOCKING_FUNCTION { m_antialiasing = on ? 1.0f : 0.0f; }

protected:
    float get_parameter_float(Parameter parameter, uint32_t modulation_offset) override {
        switch (parameter) {
            case Drive:
                if (m_read_offsets.size() < m_read_offsets.capacity()) {
                    m_read_offsets.push_back(modulation_offset);
                }
                return m_drive_db;
            case Asymmetry: return m_asymmetry;
            case Antialiasing: return m_antialiasing;
            default: return 0.0f;
        }
    }
};

/// @p amplitude sin(2 pi @p frequency n / @p rate) for n in [0, @p frames).
inline std::vector<float> sine(size_t frames,
                               double frequency,
                               double amplitude,
                               double rate = k_rate) {
    std::vector<float> signal(frames);
    for (size_t n = 0; n < frames; ++n) {
        signal[n] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * frequency *
                                                            static_cast<double>(n) / rate));
    }
    return signal;
}

inline double db(double ratio) {
    return 20.0 * std::log10(ratio);
}

/// The amplitude of @p signal at @p frequency over its last second (a whole number of periods
/// for a whole number of Hz, so no window is needed).
inline double amplitude_at(std::span<const float> signal, double frequency) {
    const auto frames = static_cast<size_t>(k_rate);
    const std::span<const float> second = signal.last(frames);
    const double w = 2.0 * std::numbers::pi * frequency / k_rate;
    std::complex<double> sum = 0.0;
    for (size_t n = 0; n < frames; ++n) {
        sum += static_cast<double>(second[n]) * std::polar(1.0, -w * static_cast<double>(n));
    }
    return 2.0 * std::abs(sum) / static_cast<double>(frames);
}

}  // namespace saturator_test
