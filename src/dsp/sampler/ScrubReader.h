#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/sampler/ScrubHead.h>
#include <tanh/dsp/sampler/detail/SincKernel.h>
#include <tanh/dsp/utils/Float4.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail {

// One immutable polyphase bank across all voices. Round speed up to the next
// quarter-speed filter so a fast swipe never uses too wide a passband.
class ScrubReader {
public:
    static const ScrubReader& shared() {
        static const ScrubReader k_reader;
        return k_reader;
    }

    void read(const SampleView& view,
              const LoopRegion& region,
              double head,
              double speed,
              std::span<float> frame) const noexcept {
        double const rate = std::max(1., std::abs(speed));
        // Finer steps over the transition out of the full-band kernel.
        auto const index = static_cast<size_t>(rate < 1.25 ? std::ceil((rate - 1) * 32)
                                                           : 8 + std::ceil((rate - 1.25) * 4));
        auto const& bank = m_banks[std::min(index, m_banks.size() - 1)];
        double const base = std::floor(head);
        auto const phase = static_cast<size_t>(std::lround((head - base) * k_phases));
        // A symmetric kernel read in reverse has complementary fractional
        // phase. This keeps both directions contiguous in physical memory.
        auto const* weights =
            bank.m_data.data() + (region.m_reverse ? k_phases - phase : phase) * bank.m_count;
        FramePos const first = static_cast<FramePos>(base) + bank.m_first;
        FramePos const last = first + static_cast<FramePos>(bank.m_count);
        FramePos const lo = std::max(first, static_cast<FramePos>(region.m_start));
        FramePos const hi = std::min(last, static_cast<FramePos>(region.m_end));
        weights += region.m_reverse ? last - hi : lo - first;
        auto const start = static_cast<size_t>(region.physical(region.m_reverse ? hi - 1 : lo));
        auto const count = static_cast<size_t>(hi - lo);
        size_t const contiguous = std::min(count, view.m_num_frames - start);
        auto const own = std::min(frame.size(), view.m_num_channels);
        for (size_t ch = 0; ch < own; ++ch) {
            const auto* data = view.m_channels[ch];
            frame[ch] = dot(data + start, weights, contiguous);
            if (contiguous < count) {
                frame[ch] += dot(data, weights + contiguous, count - contiguous);
            }
        }
        for (size_t ch = own; ch < frame.size(); ++ch) { frame[ch] = own == 1 ? frame[0] : 0.f; }
    }

private:
    static float dot(const float* data, const float* weights, size_t count) noexcept {
        using utils::Float4;
        Float4 a = 0.f, b = 0.f;
        size_t i = 0;
        for (; i + 8 <= count; i += 8) {
            a = a + Float4::load(data + i) * Float4::load(weights + i);
            b = b + Float4::load(data + i + 4) * Float4::load(weights + i + 4);
        }
        auto const lanes = (a + b).lanes();
        float result = (lanes[0] + lanes[1]) + (lanes[2] + lanes[3]);
        for (; i < count; ++i) { result += data[i] * weights[i]; }
        return result;
    }
    static constexpr size_t k_phases = 256;
    struct Bank {
        std::vector<float> m_data;
        FramePos m_first{};
        size_t m_count{};
    };
    std::array<Bank, 9 + static_cast<size_t>((ScrubHead::k_max_speed - 1.25) * 4)> m_banks;
    ScrubReader() {
        SincKernel kernel;
        kernel.prepare(8, SincKernel::stretch_for_speed(ScrubHead::k_max_speed));
        std::vector<float> weights(kernel.max_taps());
        for (size_t i = 0; i < m_banks.size(); ++i) {
            auto& bank = m_banks[i];
            double const stretch =
                SincKernel::stretch_for_speed(i < 8 ? 1. + static_cast<double>(i) / 32.
                                                    : 1.25 + .25 * static_cast<double>(i - 8));
            for (size_t phase = 0; phase <= k_phases; ++phase) {
                auto taps = kernel.compute(static_cast<double>(phase) / k_phases, stretch, weights);
                if (!phase) {
                    bank.m_first = taps.m_first;
                    bank.m_count = taps.m_count;
                    bank.m_data.resize((k_phases + 1) * taps.m_count);
                }
                std::copy_n(weights.data(),
                            bank.m_count,
                            bank.m_data.data() + phase * bank.m_count);
            }
        }
    }
};
}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler::detail
