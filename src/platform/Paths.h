// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <filesystem>
#include <system_error>
namespace thl::inline THL_ABI_NAMESPACE::platform {
inline std::filesystem::path temporary_directory() {
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec);
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
