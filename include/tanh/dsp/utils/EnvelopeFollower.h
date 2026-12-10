#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/utils/DspMath.h>
#include <tanh/dsp/utils/TimeConstant.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <cmath>

namespace thl::inline THL_ABI_NAMESPACE::dsp::utils {

/**
 * @brief An envelope with an attack and a release: a one-pole on a level whose coefficient is
 * the attack's while the input lies above the envelope and the release's otherwise (slope(),
 * DspMath.h).
 *
 * The level is whatever the caller detects: an amplitude (|x|, as analysis::Follower) or a power
 * (x², as dynamics::MultibandDynamicsImpl, so that several curves read one envelope). Smoothing
 * the level, not the gain (dynamics::GainSmoother), suits such a shared detector.
 *
 * The times come either in ms (set_times(): one-pole time constants, a step reaches 1 - 1/e,
 * 63 %, after one; 0 follows at once) or as per-sample coefficients (set_coefficients(): the
 * share of the distance covered per sample, 1 follows at once). The envelope is flushed to 0
 * below k_floor, so it never lingers in the subnormal range, and a non-finite input reads as 0.
 *
 * Threads: prepare() and set_times() compute coefficients (std::exp) only when a time changes;
 * all is real-time safe.
 */
class EnvelopeFollower {
public:
    static constexpr float k_floor = 1e-30f;

    /// Needed only for set_times(); recomputes the coefficients of times set before.
    void prepare(double sample_rate) {
        m_sample_rate = sample_rate;
        if (m_from_times) {
            m_attack = coefficient(m_attack_ms);
            m_release = coefficient(m_release_ms);
        }
        reset();
    }

    /// Attack and release in ms (prepare() first for the sample rate).
    void set_times(float attack_ms, float release_ms) TANH_NONBLOCKING_FUNCTION {
        if (!m_from_times || attack_ms != m_attack_ms) { m_attack = coefficient(attack_ms); }
        if (!m_from_times || release_ms != m_release_ms) { m_release = coefficient(release_ms); }
        m_attack_ms = attack_ms;
        m_release_ms = release_ms;
        m_from_times = true;
    }

    /// Attack and release as per-sample coefficients, 0 (frozen) to 1 (at once).
    void set_coefficients(float attack, float release) TANH_NONBLOCKING_FUNCTION {
        m_attack = attack;
        m_release = release;
        m_from_times = false;
    }

    void reset(float level = 0.0f) TANH_NONBLOCKING_FUNCTION { m_envelope = level; }

    /// One sample towards @p level; the envelope.
    [[nodiscard]] float process(float level) TANH_NONBLOCKING_FUNCTION {
        if (!std::isfinite(level)) { level = 0.0f; }
        slope(m_envelope, level, m_attack, m_release);
        if (std::abs(m_envelope) < k_floor) { m_envelope = 0.0f; }
        return m_envelope;
    }

    /// The envelope as last returned.
    [[nodiscard]] float envelope() const TANH_NONBLOCKING_FUNCTION { return m_envelope; }

private:
    [[nodiscard]] float coefficient(float time_ms) const TANH_NONBLOCKING_FUNCTION {
        return 1.0f - one_pole_pole(time_ms, m_sample_rate);
    }

    double m_sample_rate = 48000.0;
    float m_attack_ms = 0.0f;
    float m_release_ms = 0.0f;
    bool m_from_times = false;
    float m_attack = 1.0f;  // slope() coefficients
    float m_release = 1.0f;
    float m_envelope = 0.0f;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
