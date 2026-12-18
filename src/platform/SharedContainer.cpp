// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <string>

namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace fs = std::filesystem;
fs::path shared_container(const std::string&) {
    return {};
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
