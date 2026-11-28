#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/peripherals/detail/FileDescriptor.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// The bias a GpioInput asks the GPIO controller for (None: bias disabled, no pull resistor).
enum class Bias {
    None,      ///< bias disabled: the line floats unless the circuit drives it
    PullUp,    ///< pulled up to the supply
    PullDown,  ///< pulled down to ground
};

/// How a GpioInput requests its line.
struct GpioInputSettings {
    /// The default suits a switch between the pin and ground.
    Bias m_bias{Bias::PullUp};
    /// Physical low is the active level: pulled up, a closed switch to ground reads true.
    bool m_active_low{true};
    /// Debounce period, done by the kernel (GPIO_V2_LINE_ATTR_ID_DEBOUNCE); 0 switches it off.
    uint32_t m_debounce_us{20000};
};

/// One input line over the Linux GPIO character device (`/dev/gpiochipN`, uAPI v2).
///
/// The line is requested with both edges enabled, so every debounced change is queued by the
/// kernel until wait_for_edge() reads it. Levels are logical: `true` is the active level of
/// GpioInputSettings::m_active_low. Only on Linux: elsewhere the constructor throws.
/// Not real-time safe (system calls); a GpioInput is used from one thread at a time.
class TANH_API GpioInput {
public:
    /// Requests @p line of the GPIO chip at @p chip_path as an input.
    /// @throws std::system_error (a std::runtime_error, with the errno as its code) if the chip
    /// cannot be opened or the line not be requested (missing device, line in use, no
    /// permission); std::runtime_error on every platform other than Linux.
    GpioInput(const std::string& chip_path, unsigned line, const GpioInputSettings& settings = {});
    ~GpioInput();  ///< Releases the line.

    /// Takes over the line of @p other, which is left without one.
    GpioInput(GpioInput&& other) noexcept;
    /// Releases this line and takes over the line of @p other, which is left without one.
    GpioInput& operator=(GpioInput&& other) noexcept;
    GpioInput(const GpioInput&) = delete;
    GpioInput& operator=(const GpioInput&) = delete;

    /// The current logical level: true = active.
    /// @throws std::system_error if the line cannot be read, std::runtime_error if this
    /// GpioInput was moved from.
    [[nodiscard]] bool read() const;

    /// Waits up to @p timeout for a debounced edge; the new logical level, or nullopt on a
    /// timeout, an interrupted wait or a failed read. Edges that arrived since the last call
    /// are returned one per call, oldest first.
    std::optional<bool> wait_for_edge(std::chrono::milliseconds timeout);

private:
    detail::FileDescriptor m_fd;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
