// SPDX-License-Identifier: Apache-2.0
#include <tanh/plugin/Processor.h>

#include <cstdint>

#include "tanh/core/AbiNamespace.h"
namespace thl::inline THL_ABI_NAMESPACE::plugin {
const Parameter* Processor::find(uint32_t id) const noexcept {
    for (const auto& parameter : parameters()) {
        if (parameter.m_id == id) { return &parameter; }
    }
    return nullptr;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::plugin
