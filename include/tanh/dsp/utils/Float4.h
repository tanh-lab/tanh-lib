// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <tanh/core/AbiNamespace.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define THL_FLOAT4_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define THL_FLOAT4_SSE2 1
#endif

namespace thl::inline THL_ABI_NAMESPACE::dsp::utils {

/// A lane mask: which of four lanes a comparison held for.
struct Mask4 {
#if defined(THL_FLOAT4_NEON)
    uint32x4_t m_v;
#elif defined(THL_FLOAT4_SSE2)
    __m128 m_v;
#else
    std::array<bool, 4> m_v;
#endif
};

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
    using Native = float32x4_t;
#elif defined(THL_FLOAT4_SSE2)
    using Native = __m128;
#else
    using Native = std::array<float, 4>;
#endif
    Native m_v;

    Float4() = default;
    Float4(Native v) : m_v(v) {}  // NOLINT(google-explicit-constructor)
    /// Every lane `value` (so float constants mix with Float4).
    Float4(float value) : m_v(splat(value).m_v) {}  // NOLINT(google-explicit-constructor)

    /// All four lanes `value`.
    static Float4 splat(float value) {
#if defined(THL_FLOAT4_NEON)
        return Float4(Native(vdupq_n_f32(value)));
#elif defined(THL_FLOAT4_SSE2)
        return {Native(_mm_set1_ps(value))};
#else
        return Float4(Native{value, value, value, value});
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
        return Float4(Native(vld1q_f32(p)));
#elif defined(THL_FLOAT4_SSE2)
        return {Native(_mm_loadu_ps(p))};
#else
        return Float4(Native{p[0], p[1], p[2], p[3]});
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
        return Float4(Native{a.m_v[0] + b.m_v[0],
                             a.m_v[1] + b.m_v[1],
                             a.m_v[2] + b.m_v[2],
                             a.m_v[3] + b.m_v[3]});
#endif
    }

    friend Float4 operator-(Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
        return {vsubq_f32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_sub_ps(a.m_v, b.m_v)};
#else
        return Float4(Native{a.m_v[0] - b.m_v[0],
                             a.m_v[1] - b.m_v[1],
                             a.m_v[2] - b.m_v[2],
                             a.m_v[3] - b.m_v[3]});
#endif
    }

    friend Float4 operator*(Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
        return {vmulq_f32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_mul_ps(a.m_v, b.m_v)};
#else
        return Float4(Native{a.m_v[0] * b.m_v[0],
                             a.m_v[1] * b.m_v[1],
                             a.m_v[2] * b.m_v[2],
                             a.m_v[3] * b.m_v[3]});
#endif
    }

    friend Float4 operator/(Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
        return {vdivq_f32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
        return {_mm_div_ps(a.m_v, b.m_v)};
#else
        return Float4(Native{a.m_v[0] / b.m_v[0],
                             a.m_v[1] / b.m_v[1],
                             a.m_v[2] / b.m_v[2],
                             a.m_v[3] / b.m_v[3]});
#endif
    }

    Float4& operator+=(Float4 b) { return *this = *this + b; }
    Float4& operator-=(Float4 b) { return *this = *this - b; }
    Float4& operator*=(Float4 b) { return *this = *this * b; }

#if defined(THL_FLOAT4_NEON)
#define THL_FLOAT4_COMPARE(op, neon, sse) \
    friend Mask4 operator op(Float4 a, Float4 b) { return {neon(a.m_v, b.m_v)}; }
#elif defined(THL_FLOAT4_SSE2)
#define THL_FLOAT4_COMPARE(op, neon, sse) \
    friend Mask4 operator op(Float4 a, Float4 b) { return {sse(a.m_v, b.m_v)}; }
#else
#define THL_FLOAT4_COMPARE(op, neon, sse)          \
    friend Mask4 operator op(Float4 a, Float4 b) { \
        return Mask4{{a.m_v[0] op b.m_v[0],        \
                      a.m_v[1] op b.m_v[1],        \
                      a.m_v[2] op b.m_v[2],        \
                      a.m_v[3] op b.m_v[3]}};      \
    }
#endif
    THL_FLOAT4_COMPARE(<, vcltq_f32, _mm_cmplt_ps)
    THL_FLOAT4_COMPARE(<=, vcleq_f32, _mm_cmple_ps)
    THL_FLOAT4_COMPARE(>, vcgtq_f32, _mm_cmpgt_ps)
    THL_FLOAT4_COMPARE(>=, vcgeq_f32, _mm_cmpge_ps)
#undef THL_FLOAT4_COMPARE
};

/// Per lane: `a` where `mask` holds, else `b`.
inline Float4 select(Mask4 mask, Float4 a, Float4 b) {
#if defined(THL_FLOAT4_NEON)
    return {vbslq_f32(mask.m_v, a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
    return {_mm_or_ps(_mm_and_ps(mask.m_v, a.m_v), _mm_andnot_ps(mask.m_v, b.m_v))};
#else
    Float4 r = a;
    for (std::size_t i = 0; i < 4; ++i) { r.m_v[i] = mask.m_v[i] ? a.m_v[i] : b.m_v[i]; }
    return r;
#endif
}

inline Mask4 operator&&(Mask4 a, Mask4 b) {
#if defined(THL_FLOAT4_NEON)
    return {vandq_u32(a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_SSE2)
    return {_mm_and_ps(a.m_v, b.m_v)};
#else
    return Mask4{
        {a.m_v[0] && b.m_v[0], a.m_v[1] && b.m_v[1], a.m_v[2] && b.m_v[2], a.m_v[3] && b.m_v[3]}};
#endif
}

/// Whether the mask holds in any lane / in lane `i`.
inline bool any(Mask4 mask) {
#if defined(THL_FLOAT4_NEON)
    return vmaxvq_u32(mask.m_v) != 0;
#elif defined(THL_FLOAT4_SSE2)
    return _mm_movemask_ps(mask.m_v) != 0;
#else
    return mask.m_v[0] || mask.m_v[1] || mask.m_v[2] || mask.m_v[3];
#endif
}
inline bool lane(Mask4 mask, std::size_t i) {
#if defined(THL_FLOAT4_NEON)
    std::array<uint32_t, 4> bits{};
    vst1q_u32(bits.data(), mask.m_v);
    return bits[i] != 0;
#elif defined(THL_FLOAT4_SSE2)
    return ((_mm_movemask_ps(mask.m_v) >> i) & 1) != 0;
#else
    return mask.m_v[i];
#endif
}

/// a * b + c, rounded as the compiler rounds that expression on one float:
/// once (fused) on ARM with clang or gcc, which fuse by default, twice with
/// MSVC (which does not) and on x86 (SSE2 has no fused multiply-add). Lanes
/// then match plain-float code bit for bit.
inline Float4 mul_add(Float4 a, Float4 b, Float4 c) {
#if defined(THL_FLOAT4_NEON) && !(defined(_MSC_VER) && !defined(__clang__))
    return {vfmaq_f32(c.m_v, a.m_v, b.m_v)};
#elif defined(THL_FLOAT4_NEON) || defined(THL_FLOAT4_SSE2)
    return a * b + c;
#else
    // One expression per lane, so it rounds as mul_add(float) does.
    Float4 r = c;
    for (std::size_t i = 0; i < 4; ++i) { r.m_v[i] = a.m_v[i] * b.m_v[i] + c.m_v[i]; }
    return r;
#endif
}

inline Float4 abs(Float4 a) {
#if defined(THL_FLOAT4_NEON)
    return {vabsq_f32(a.m_v)};
#elif defined(THL_FLOAT4_SSE2)
    return {_mm_andnot_ps(_mm_set1_ps(-0.0f), a.m_v)};
#else
    return Float4(Float4::Native{std::fabs(a.m_v[0]),
                                 std::fabs(a.m_v[1]),
                                 std::fabs(a.m_v[2]),
                                 std::fabs(a.m_v[3])});
#endif
}

// The same operations on one float, so DSP written once runs on float (one
// lane) or Float4 (four).
inline float select(bool mask, float a, float b) {
    return mask ? a : b;
}
inline bool any(bool mask) {
    return mask;
}
inline bool lane(bool mask, std::size_t /*i*/) {
    return mask;
}
inline float mul_add(float a, float b, float c) {
    return a * b + c;
}
inline float abs(float a) {
    return std::fabs(a);
}

/// How many lanes a sample type has.
template <typename T>
inline constexpr std::size_t k_lanes = 1;
template <>
inline constexpr std::size_t k_lanes<Float4> = 4;

/// Lane `i` of `v`, and `v` with lane `i` set (one float has lane 0 only).
inline float get_lane(float v, std::size_t /*i*/) {
    return v;
}
inline float get_lane(Float4 v, std::size_t i) {
    return v.lanes()[i];
}
inline void set_lane(float& v, std::size_t /*i*/, float x) {
    v = x;
}
inline void set_lane(Float4& v, std::size_t i, float x) {
    auto l = v.lanes();
    l[i] = x;
    v = Float4::load(l.data());
}
/// A T from one float per lane.
template <typename T>
T from_lanes(const std::array<float, k_lanes<T>>& v);
template <>
inline float from_lanes<float>(const std::array<float, 1>& v) {
    return v[0];
}
template <>
inline Float4 from_lanes<Float4>(const std::array<float, 4>& v) {
    return Float4::load(v.data());
}
/// One T with every lane `x`.
template <typename T>
T splat(float x);
template <>
inline float splat<float>(float x) {
    return x;
}
template <>
inline Float4 splat<Float4>(float x) {
    return Float4::splat(x);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::utils
