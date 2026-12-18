// SPDX-License-Identifier: Apache-2.0
#include <choc/gui/choc_MessageLoop.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::platform {
void initialize_ui() {
    choc::messageloop::initialise();
}
bool post(Task task, unsigned delay_ms) {
    if (!task) { return false; }
    choc::messageloop::postMessage([delay_ms, task = std::move(task)]() mutable {
        if (delay_ms) {
            choc::messageloop::setTimeout(delay_ms, std::move(task));
        } else {
            task();
        }
    });
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
