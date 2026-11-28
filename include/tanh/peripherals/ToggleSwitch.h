#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/core/threading/Thread.h>
#include <tanh/peripherals/GpioInput.h>

#include <atomic>
#include <functional>
#include <optional>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// A two-position switch: on a GPIO line, or virtual (driven by set() from a simulator or OSC).
///
/// is_on() is a lock-free read from any thread. The callback runs on the thread that made the
/// change: the watcher thread for a hardware edge, the caller of set() otherwise; it is not
/// called for the starting position.
class TANH_API ToggleSwitch {
public:
    /// Called with the new position after each change.
    using Callback = std::function<void(bool on)>;

    /// Hardware: a GpioInput on @p line of @p chip_path, read once for the starting position,
    /// then watched on its own thread (edge events, debounced by the kernel). On is the
    /// line's active level (by default: closed to ground).
    /// @throws std::runtime_error as GpioInput does (missing device, not Linux).
    ToggleSwitch(const std::string& chip_path,
                 unsigned line,
                 Callback on_change = {},
                 const GpioInputSettings& settings = {});

    /// Virtual: off until set() says otherwise.
    explicit ToggleSwitch(Callback on_change = {});

    ~ToggleSwitch();  ///< Stops and joins the watcher thread (within 100 ms).

    ToggleSwitch(const ToggleSwitch&) = delete;
    ToggleSwitch& operator=(const ToggleSwitch&) = delete;
    ToggleSwitch(ToggleSwitch&&) = delete;
    ToggleSwitch& operator=(ToggleSwitch&&) = delete;

    /// The current position. Lock-free.
    [[nodiscard]] bool is_on() const noexcept { return m_on.load(std::memory_order_acquire); }

    /// Sets the position from any thread; calls the callback when it changed.
    void set(bool on);

    /// True for a switch on a GPIO line.
    [[nodiscard]] bool is_hardware() const noexcept { return m_input.has_value(); }

private:
    Callback m_on_change;
    std::atomic<bool> m_on{false};
    std::optional<GpioInput> m_input;
    core::Thread m_watcher;  // last: stopped before the input and the callback go
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
