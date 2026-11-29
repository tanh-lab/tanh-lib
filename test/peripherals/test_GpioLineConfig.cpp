// The two line configurations GpioInput requests (src/peripherals/GpioLineConfig.h): the first
// must leave the kernel nothing to sample while the bias settles (no edges, no debounce), the
// second must keep that bias and add both edges and the debounce. The requests themselves, the
// wait between them and what a line then reads need a GPIO chip: PeripheralsDevice.*.
#include <gtest/gtest.h>
#include <linux/gpio.h>
#include <tanh/peripherals/GpioInput.h>

#include <array>
#include <cstdint>

#include "GpioLineConfig.h"

using thl::peripherals::Bias;
using thl::peripherals::GpioInputSettings;
using thl::peripherals::detail::bias_only_config;
using thl::peripherals::detail::edge_config;

namespace {

constexpr uint64_t k_edge_flags = GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING;
constexpr uint64_t k_bias_flags = GPIO_V2_LINE_FLAG_BIAS_PULL_UP |
                                  GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN |
                                  GPIO_V2_LINE_FLAG_BIAS_DISABLED;

struct BiasFlag {
    Bias m_bias;
    uint64_t m_flag;
};

constexpr std::array k_bias_flag_of{
    BiasFlag{.m_bias = Bias::None, .m_flag = GPIO_V2_LINE_FLAG_BIAS_DISABLED},
    BiasFlag{.m_bias = Bias::PullUp, .m_flag = GPIO_V2_LINE_FLAG_BIAS_PULL_UP},
    BiasFlag{.m_bias = Bias::PullDown, .m_flag = GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN},
};

}  // namespace

TEST(GpioLineConfig, TheFirstRequestIsAPlainInputWithTheBias) {
    for (const BiasFlag& expected : k_bias_flag_of) {
        for (const bool active_low : {false, true}) {
            const GpioInputSettings settings{
                .m_bias = expected.m_bias,
                .m_active_low = active_low,
                .m_debounce_us = 20000,
            };
            const gpio_v2_line_config config = bias_only_config(settings);
            EXPECT_NE(config.flags & GPIO_V2_LINE_FLAG_INPUT, 0u);
            EXPECT_EQ(config.flags & k_bias_flags, expected.m_flag);
            EXPECT_EQ((config.flags & GPIO_V2_LINE_FLAG_ACTIVE_LOW) != 0, active_low);
            // Nothing the kernel would sample before the bias has settled.
            EXPECT_EQ(config.flags & k_edge_flags, 0u);
            EXPECT_EQ(config.num_attrs, 0u);
        }
    }
}

TEST(GpioLineConfig, TheSecondKeepsTheBiasAndAddsBothEdgesAndTheDebounce) {
    for (const BiasFlag& expected : k_bias_flag_of) {
        for (const bool active_low : {false, true}) {
            const GpioInputSettings settings{
                .m_bias = expected.m_bias,
                .m_active_low = active_low,
                .m_debounce_us = 20000,
            };
            const gpio_v2_line_config config = edge_config(settings);
            // The first request's flags, so the reconfiguration changes no bias.
            EXPECT_EQ(config.flags & ~k_edge_flags, bias_only_config(settings).flags);
            EXPECT_EQ(config.flags & k_edge_flags, k_edge_flags);
            ASSERT_EQ(config.num_attrs, 1u);
            EXPECT_EQ(config.attrs[0].attr.id,
                      static_cast<uint32_t>(GPIO_V2_LINE_ATTR_ID_DEBOUNCE));
            EXPECT_EQ(config.attrs[0].attr.debounce_period_us, 20000u);
            EXPECT_EQ(config.attrs[0].mask, 1u);
        }
    }
}

TEST(GpioLineConfig, NoDebounceIsEdgesWithoutTheAttribute) {
    const GpioInputSettings settings{.m_debounce_us = 0};
    const gpio_v2_line_config config = edge_config(settings);
    EXPECT_EQ(config.flags & k_edge_flags, k_edge_flags);
    EXPECT_EQ(config.num_attrs, 0u);
}
