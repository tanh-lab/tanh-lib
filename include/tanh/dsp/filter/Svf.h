#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/filter/OnePole.h>

#include <cstddef>

namespace thl::inline THL_ABI_NAMESPACE::dsp::filter {

// TPT (Topology-Preserving Transform) state-variable filter.
//
// Two-pole/two-zero SVF derived by applying the bilinear transform to the
// analogue state-variable prototype and prewarping the cutoff so the digital
// response matches the analogue one at the target frequency. The trapezoidal
// integration scheme makes it unconditionally stable regardless of modulation
// rate.
//
// Simultaneously produces low-pass, band-pass, and high-pass outputs; the
// FilterMode template parameter selects which is returned.
//
// Coefficients:
//   g = tan(pi * f / f_s)   -- prewarped integrator gain (via OnePole::tan)
//   r = 1 / Q               -- damping
//   h = 1 / (1 + r*g + g*g) -- normalisation factor
class Svf {
public:
    void reset() {
        m_state_1 = 0.0f;
        m_state_2 = 0.0f;
    }

    void set(const Svf& f) {
        m_g = f.g();
        m_r = f.r();
        m_h = f.h();
    }

    void set_g_r_h(float g, float r, float h) {
        m_g = g;
        m_r = r;
        m_h = h;
    }

    void set_g_r(float g, float r) {
        m_g = g;
        m_r = r;
        m_h = 1.0f / (1.0f + m_r * m_g + m_g * m_g);
    }

    void set_g_q(float g, float resonance) {
        m_g = g;
        m_r = 1.0f / resonance;
        m_h = 1.0f / (1.0f + m_r * m_g + m_g * m_g);
    }

    template <Approximation approximation>
    void set_f_q(float f, float resonance) {
        m_g = OnePole::tan<approximation>(f);
        m_r = 1.0f / resonance;
        m_h = 1.0f / (1.0f + m_r * m_g + m_g * m_g);
    }

    template <FilterMode mode>
    float process(float in) {
        const float hp = (in - m_r * m_state_1 - m_g * m_state_1 - m_state_2) * m_h;
        const float bp = m_g * hp + m_state_1;
        m_state_1 = m_g * hp + bp;
        const float lp = m_g * bp + m_state_2;
        m_state_2 = m_g * bp + lp;
        return select<mode>(hp, bp, lp);
    }

    struct TapOutputs {
        float m_hp;
        float m_bp;
        float m_lp;
    };

    // Single step returning every tap — for output-morphing filters that blend
    // low/band/high from the same state (see MorphFilter).
    TapOutputs process_all(float in) {
        const float hp = (in - m_r * m_state_1 - m_g * m_state_1 - m_state_2) * m_h;
        const float bp = m_g * hp + m_state_1;
        m_state_1 = m_g * hp + bp;
        const float lp = m_g * bp + m_state_2;
        m_state_2 = m_g * bp + lp;
        return {.m_hp = hp, .m_bp = bp, .m_lp = lp};
    }

    template <FilterMode mode>
    void process(const thl::core::ConstBufferView& in, thl::core::BufferView out) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const out_ptr = out.get_write_pointer(0);
        const size_t size = in.get_num_samples();
        float state_1 = m_state_1;
        float state_2 = m_state_2;
        for (size_t i = 0; i < size; ++i) {
            const float hp = (in_ptr[i] - m_r * state_1 - m_g * state_1 - state_2) * m_h;
            const float bp = m_g * hp + state_1;
            state_1 = m_g * hp + bp;
            const float lp = m_g * bp + state_2;
            state_2 = m_g * bp + lp;
            out_ptr[i] = select<mode>(hp, bp, lp);
        }
        m_state_1 = state_1;
        m_state_2 = state_2;
    }

    template <FilterMode mode>
    void process(const thl::core::ConstBufferView& in,
                 thl::core::BufferView out,
                 size_t stride,
                 size_t num_iterations) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const out_ptr = out.get_write_pointer(0);
        float state_1 = m_state_1;
        float state_2 = m_state_2;
        for (size_t i = 0; i < num_iterations; ++i) {
            const size_t idx = i * stride;
            const float hp = (in_ptr[idx] - m_r * state_1 - m_g * state_1 - state_2) * m_h;
            const float bp = m_g * hp + state_1;
            state_1 = m_g * hp + bp;
            const float lp = m_g * bp + state_2;
            state_2 = m_g * bp + lp;
            out_ptr[idx] = select<mode>(hp, bp, lp);
        }
        m_state_1 = state_1;
        m_state_2 = state_2;
    }

    void process_multimode(const thl::core::ConstBufferView& in,
                           thl::core::BufferView out,
                           float mode) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const out_ptr = out.get_write_pointer(0);
        const size_t size = in.get_num_samples();
        float state_1 = m_state_1;
        float state_2 = m_state_2;

        mode *= mode;
        const float hp_gain = mode < 0.5f ? mode * 2.0f : 2.0f - mode * 2.0f;
        const float lp_gain = mode < 0.5f ? 1.0f - mode * 2.0f : 0.0f;
        const float bp_gain = mode < 0.5f ? 0.0f : mode * 2.0f - 1.0f;

        for (size_t i = 0; i < size; ++i) {
            const float hp = (in_ptr[i] - m_r * state_1 - m_g * state_1 - state_2) * m_h;
            const float bp = m_g * hp + state_1;
            state_1 = m_g * hp + bp;
            const float lp = m_g * bp + state_2;
            state_2 = m_g * bp + lp;
            out_ptr[i] = hp_gain * hp + bp_gain * bp + lp_gain * lp;
        }
        m_state_1 = state_1;
        m_state_2 = state_2;
    }

    template <FilterMode mode>
    void process(const thl::core::ConstBufferView& in,
                 thl::core::BufferView out_1,
                 thl::core::BufferView out_2,
                 float gain_1,
                 float gain_2) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const out_1_ptr = out_1.get_write_pointer(0);
        float* const out_2_ptr = out_2.get_write_pointer(0);
        const size_t size = in.get_num_samples();
        float state_1 = m_state_1;
        float state_2 = m_state_2;
        for (size_t i = 0; i < size; ++i) {
            const float hp = (in_ptr[i] - m_r * state_1 - m_g * state_1 - state_2) * m_h;
            const float bp = m_g * hp + state_1;
            state_1 = m_g * hp + bp;
            const float lp = m_g * bp + state_2;
            state_2 = m_g * bp + lp;
            const float value = select<mode>(hp, bp, lp);
            out_1_ptr[i] += value * gain_1;
            out_2_ptr[i] += value * gain_2;
        }
        m_state_1 = state_1;
        m_state_2 = state_2;
    }

    float g() const { return m_g; }
    float r() const { return m_r; }
    float h() const { return m_h; }

private:
    template <FilterMode mode>
    float select(float hp, float bp, float lp) const {
        if constexpr (mode == FilterMode::LowPass) {
            return lp;
        } else if constexpr (mode == FilterMode::BandPass) {
            return bp;
        } else if constexpr (mode == FilterMode::BandPassNormalized) {
            return bp * m_r;
        } else {
            return hp;
        }
    }

    float m_g = 0.0f;
    float m_r = 0.0f;
    float m_h = 0.0f;
    float m_state_1 = 0.0f;
    float m_state_2 = 0.0f;
};

// Naive (Chamberlin) state-variable filter.
//
// Uses the classic two-integrator topology with forward Euler integration.
// Simpler and cheaper than the TPT form above, but only conditionally stable.
// The cutoff must stay well below Nyquist/2 to avoid blowing up. Suitable
// for low-frequency filtering or quick-and-dirty spectral splitting where the
// frequency never approaches Nyquist.
class NaiveSvf {
public:
    void reset() {
        m_lp = 0.0f;
        m_bp = 0.0f;
    }

    template <Approximation approximation>
    void set_f_q(float f, float resonance) {
        f = f < 0.497f ? f : 0.497f;
        if constexpr (approximation == Approximation::Exact) {
            m_f = 2.0f * std::sin(detail::k_pi_f * f);
        } else {
            m_f = 2.0f * detail::k_pi_f * f;
        }
        m_damp = 1.0f / resonance;
    }

    template <FilterMode mode>
    float process(float in) {
        const float bp_normalized = m_bp * m_damp;
        const float notch = in - bp_normalized;
        m_lp += m_f * m_bp;
        const float hp = notch - m_lp;
        m_bp += m_f * hp;
        return select<mode>(hp, m_bp, bp_normalized, m_lp);
    }

    float lp() const { return m_lp; }
    float bp() const { return m_bp; }

    template <FilterMode mode>
    void process(const thl::core::ConstBufferView& in, thl::core::BufferView out) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const out_ptr = out.get_write_pointer(0);
        const size_t size = in.get_num_samples();
        float lp = m_lp;
        float bp = m_bp;
        for (size_t i = 0; i < size; ++i) {
            const float bp_normalized = bp * m_damp;
            const float notch = in_ptr[i] - bp_normalized;
            lp += m_f * bp;
            const float hp = notch - lp;
            bp += m_f * hp;
            out_ptr[i] = select<mode>(hp, bp, bp_normalized, lp);
        }
        m_lp = lp;
        m_bp = bp;
    }

    /// One sample of split().
    void split(float in, float& low, float& high) {
        const float bp_normalized = m_bp * m_damp;
        const float notch = in - bp_normalized;
        m_lp += m_f * m_bp;
        const float hp = notch - m_lp;
        m_bp += m_f * hp;
        low = m_lp;
        high = hp;
    }

    void split(const thl::core::ConstBufferView& in,
               thl::core::BufferView low,
               thl::core::BufferView high) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const low_ptr = low.get_write_pointer(0);
        float* const high_ptr = high.get_write_pointer(0);
        const size_t size = in.get_num_samples();
        float lp = m_lp;
        float bp = m_bp;
        for (size_t i = 0; i < size; ++i) {
            const float bp_normalized = bp * m_damp;
            const float notch = in_ptr[i] - bp_normalized;
            lp += m_f * bp;
            const float hp = notch - lp;
            bp += m_f * hp;
            low_ptr[i] = lp;
            high_ptr[i] = hp;
        }
        m_lp = lp;
        m_bp = bp;
    }

    template <FilterMode mode>
    void process(const thl::core::ConstBufferView& in, thl::core::BufferView out, size_t decimate) {
        const float* const in_ptr = in.get_read_pointer(0);
        float* const out_ptr = out.get_write_pointer(0);
        const size_t size = in.get_num_samples();
        float lp = m_lp;
        float bp = m_bp;
        size_t n = decimate - 1;
        size_t out_idx = 0;
        for (size_t i = 0; i < size; ++i) {
            const float bp_normalized = bp * m_damp;
            const float notch = in_ptr[i] - bp_normalized;
            lp += m_f * bp;
            const float hp = notch - lp;
            bp += m_f * hp;

            ++n;
            if (n == decimate) {
                out_ptr[out_idx++] = select<mode>(hp, bp, bp_normalized, lp);
                n = 0;
            }
        }
        m_lp = lp;
        m_bp = bp;
    }

private:
    template <FilterMode mode>
    static float select(float hp, float bp, float bp_normalized, float lp) {
        if constexpr (mode == FilterMode::LowPass) {
            return lp;
        } else if constexpr (mode == FilterMode::BandPass) {
            return bp;
        } else if constexpr (mode == FilterMode::BandPassNormalized) {
            return bp_normalized;
        } else {
            return hp;
        }
    }

    float m_f = 0.0f;
    float m_damp = 0.0f;
    float m_lp = 0.0f;
    float m_bp = 0.0f;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::filter
