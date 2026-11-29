#pragma once

// The two line configurations GpioInput requests, one after the other (Linux only): first the
// line as a plain input with its bias, then, once the bias has settled, with both edges and the
// debounce. Header-only and pure, so the tests check them without a GPIO chip.

#if defined(THL_PLATFORM_LINUX)

#include <linux/gpio.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/GpioInput.h>

#include <cstdint>

namespace thl::inline THL_ABI_NAMESPACE::peripherals::detail {

/// An input with the bias and the active level of @p settings: no edge detection, no debounce,
/// so the kernel samples nothing while the bias pulls the line to its level.
inline gpio_v2_line_config bias_only_config(const GpioInputSettings& settings) {
    gpio_v2_line_config config{};
    config.flags = GPIO_V2_LINE_FLAG_INPUT;
    // With ACTIVE_LOW the kernel reports levels and edges in logical terms (rising = became
    // active).
    if (settings.m_active_low) { config.flags |= GPIO_V2_LINE_FLAG_ACTIVE_LOW; }
    switch (settings.m_bias) {
        case Bias::None: config.flags |= GPIO_V2_LINE_FLAG_BIAS_DISABLED; break;
        case Bias::PullUp: config.flags |= GPIO_V2_LINE_FLAG_BIAS_PULL_UP; break;
        case Bias::PullDown: config.flags |= GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN; break;
    }
    return config;
}

/// The configuration GpioInput keeps: bias_only_config() with both edges, so wait_for_edge()
/// sees every change, and the debounce of @p settings (none for 0).
inline gpio_v2_line_config edge_config(const GpioInputSettings& settings) {
    gpio_v2_line_config config = bias_only_config(settings);
    config.flags |= GPIO_V2_LINE_FLAG_EDGE_RISING | GPIO_V2_LINE_FLAG_EDGE_FALLING;
    if (settings.m_debounce_us > 0) {
        config.num_attrs = 1;
        config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_DEBOUNCE;
        config.attrs[0].attr.debounce_period_us = settings.m_debounce_us;
        config.attrs[0].mask = uint64_t{1};  // the request's only line
    }
    return config;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals::detail

#endif
