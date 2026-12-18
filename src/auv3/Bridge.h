// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <clap/plugin.h>

// Private contract between the two halves of the bundled AUv3. Standard CLAP
// hosts must keep seeing the activation-time latency until they reactivate.
namespace tanh_auv3 {
inline constexpr const char* k_bridge_id = "org.tanhlab.auv3.bridge/1";
struct Bridge {
    uint32_t (*m_latency)(const clap_plugin_t*) noexcept;       // main thread
    double (*m_value)(const clap_plugin_t*, clap_id) noexcept;  // render thread
};
}  // namespace tanh_auv3
