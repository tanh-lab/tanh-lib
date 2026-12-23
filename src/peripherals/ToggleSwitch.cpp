#include <tanh/core/AbiNamespace.h>
#include <tanh/core/threading/Thread.h>
#include <tanh/peripherals/GpioInput.h>
#include <tanh/peripherals/ToggleSwitch.h>

#include <atomic>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

namespace {

// How often the watcher looks at its stop flag while no edge arrives.
constexpr std::chrono::milliseconds k_watch_timeout{100};

}  // namespace

ToggleSwitch::ToggleSwitch(const std::string& chip_path,
                           unsigned line,
                           Callback on_change,
                           const GpioInputSettings& settings)
    : m_on_change(std::move(on_change)) {
    m_input.emplace(chip_path, line, settings);
    m_on.store(m_input->read(), std::memory_order_release);
    const bool started = m_watcher.start(
        core::ThreadOptions{.m_policy = {.m_priority = core::ThreadPriority::Normal},
                            .m_name = "toggle-switch"},
        [this](const core::Thread& self) {
            while (!self.should_stop()) {
                if (const std::optional<bool> level = m_input->wait_for_edge(k_watch_timeout)) {
                    set(*level);
                }
            }
        });
    if (!started) { throw std::runtime_error("ToggleSwitch: could not start the watcher thread"); }
}

ToggleSwitch::ToggleSwitch(Callback on_change) : m_on_change(std::move(on_change)) {}

ToggleSwitch::~ToggleSwitch() {
    m_watcher.request_stop();
    m_watcher.join();
}

void ToggleSwitch::set(bool on) {
    if (m_on.exchange(on, std::memory_order_acq_rel) == on) { return; }
    if (m_on_change) { m_on_change(on); }
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
