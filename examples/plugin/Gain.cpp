// SPDX-License-Identifier: Apache-2.0
#include <tanh/clap/Adapter.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "tanh/core/AbiNamespace.h"
#include "tanh/plugin/Processor.h"
namespace thl::inline THL_ABI_NAMESPACE::plugin {
namespace {
struct Gain final : Processor {
    std::atomic<double> m_gain{1};
    bool prepare(double rate, uint32_t frames) override { return rate > 0 && frames > 0; }
    void process(float* const* in,
                 float* const* out,
                 uint32_t start,
                 uint32_t frames,
                 const Transport&) noexcept override {
        const auto gain = static_cast<float>(m_gain.load());
        for (int ch = 0; ch < 2; ++ch) {
            for (auto i = start; i < start + frames; ++i) { out[ch][i] = in[ch][i] * gain; }
        }
    }
    std::span<const Parameter> parameters() const noexcept override {
        static constexpr std::array k_params{
            Parameter{.m_id = 1, .m_name = "Gain", .m_minimum = 0, .m_maximum = 2, .m_initial = 1}};
        return k_params;
    }
    double value(uint32_t) const noexcept override { return m_gain.load(); }
    void set_value(uint32_t, double v) noexcept override { m_gain.store(v); }
    std::string save() const override {
        double v = m_gain.load();
        return {reinterpret_cast<const char*>(&v), sizeof(v)};
    }
    bool load(std::string_view data) override {
        double v;
        if (data.size() != sizeof(v)) { return false; }
        std::memcpy(&v, data.data(), sizeof(v));
        if (!std::isfinite(v) || v < 0 || v > 2) { return false; }
        m_gain.store(v);
        return true;
    }
};
}  // namespace
const Definition& definition() noexcept {
    static const Definition k_product{
        .m_id = "org.tanhlab.gain",
        .m_name = "TanhGain",
        .m_vendor = "TanhLab",
        .m_version = "1.0.0",
        .m_create = []() -> std::unique_ptr<Processor> { return std::make_unique<Gain>(); }};
    return k_product;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::plugin
