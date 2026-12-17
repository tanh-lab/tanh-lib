// SPDX-License-Identifier: Apache-2.0
#include <tanh/platform/Platform.h>

#include <memory>
#include <utility>

#include "tanh/core/AbiNamespace.h"

namespace thl::inline THL_ABI_NAMESPACE::platform {
struct Timer::State {
    Task m_task;
    unsigned m_interval;
    bool m_running = true;
    static bool schedule(const std::shared_ptr<State>& state) {
        return post(
            [weak = std::weak_ptr<State>(state)] {
                auto const current = weak.lock();
                if (!current || !current->m_running) { return; }
                current->m_task();
                // The callback may have stopped, restarted or destroyed the timer.
                if (current->m_running && !schedule(current)) { current->m_running = false; }
            },
            state->m_interval);
    }
};
Timer::Timer() = default;
Timer::~Timer() {
    stop();
}
bool Timer::start(unsigned interval_ms, Task task) {
    stop();
    if (!interval_ms || !task) { return false; }
    m_state = std::make_shared<State>(State{.m_task = std::move(task), .m_interval = interval_ms});
    if (State::schedule(m_state)) { return true; }
    stop();
    return false;
}
void Timer::stop() noexcept {
    if (m_state) { m_state->m_running = false; }
    m_state.reset();
}
bool Timer::running() const noexcept {
    return m_state && m_state->m_running;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
