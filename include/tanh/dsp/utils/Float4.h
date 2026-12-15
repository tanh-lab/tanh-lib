// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>

#include <array>
#include <cstddef>

#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64)
#include <arm_neon.h>
#define THL_FLOAT4_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define THL_FLOAT4_SSE2 1
#endif

namespace thl::inline THL_ABI_NAMESPACE::dsp::utils {

/**
 * @brief Four floats processed together: NEON on ARM (iOS, macOS, Android,
 *        Linux), SSE2 on x86 (Windows, Linux, macOS), plain floats elsewhere.
 *
 * A thin layer for DSP that runs independent lanes (filters, modes, strings)
 * side by side. Only what that needs: splat, unaligned load and store, the
 * arithmetic operators and the lanes back. Real-time safe: no allocation, no
 * branches on data.
 */
struct Float4 {
#if defined(THL_FLOAT4_NEON)
    float32x4_t m_v;
#elif defined(THL_FLOAT4_SSE2)
    __m128 m_v;
#else
    std::array<float, 4> m_v;
#endif

    /// All four lanes `value`.
    static Float4 splat(float value) {
#if defined(THL_FLOAT4_NEON)
        return {vdupq_n_f32(value)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_set1_ps(value)};
#else
        return {{value, value, value, value}};
#endif
    }

    /// Lanes `a`, `b`, `c`, `d`.
    static Float4 set(float a, float b, float c, float d) {
        const std::array<float, 4> v = {a, b, c, d};
        return load(v.data());
    }

    /// Four floats from `p` (any alignment).
    static Float4 load(const float* p) {
#if defined(THL_FLOAT4_NEON)
        return {vld1q_f32(p)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_loadu_ps(p)};
#else
        return {{p[0], p[1], p[2], p[3]}};
#endif
    }

    /// The four lanes to `p` (any alignment).
    void store(float* p) const {
#if defined(THL_FLOAT4_NEON)
        vst1q_f32(p, m_v);
#elif defined(THL_FLOAT4_SSE2)
        _mm_storeu_ps(p, m_v);
#else
        for (std::size_t i = 0; i < 4; ++i) { p[i] = m_v[i]; }
#endif
    }

    /// The lanes, lane 0 first.
    [[nodiscard]] std::array<float, 4> lanes() const {
        std::array<float, 4> out{};
        store(out.data());
        return out;
    }

    friend Float4 operator+(Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
        return {vaddq_f32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_add_ps(a.m_v, b.m_v)};
#else
        return {
            {a.m_v[0] + b.m_v[0], a.m_v[1] + b.m_v[1], a.m_v[2] + b.m_v[2], a.m_v[3] + b.m_v[3]}};
#endif
    }

    friend Float4 operator-(Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
        return {vsubq_f32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_sub_ps(a.m_v, b.m_v)};
#else
        return {
            {a.m_v[0] - b.m_v[0], a.m_v[1] - b.m_v[1], a.m_v[2] - b.m_v[2], a.m_v[3] - b.m_v[3]}};
#endif
    }

    friend Float4 operator*(Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
        return {vmulq_f32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_mul_ps(a.m_v, b.m_v)};
#else
        return {
            {a.m_v[0] * b.m_v[0], a.m_v[1] * b.m_v[1], a.m_v[2] * b.m_v[2], a.m_v[3] * b.m_v[3]}};
#endif
    }

    Float4& operator+=(Float4 b) { return *this = *this + b; }
};

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
