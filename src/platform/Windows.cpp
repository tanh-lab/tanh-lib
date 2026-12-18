// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include "Paths.h"
// clang-format off
#include <windows.h>
#include <shlobj.h>
// clang-format on

namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace fs = std::filesystem;
fs::path directory(Directory d) {
    if (d == Directory::Temporary) { return temporary_directory(); }
    PWSTR path = nullptr;
    auto& id = d == Directory::Home      ? FOLDERID_Profile
               : d == Directory::Music   ? FOLDERID_Music
               : d == Directory::Desktop ? FOLDERID_Desktop
                                         : FOLDERID_RoamingAppData;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &path))) {
        fs::path result(path);
        CoTaskMemFree(path);
        return result;
    }
    return {};
}
bool reveal(const fs::path& path) {
    if (path.empty()) { return false; }
    return reinterpret_cast<intptr_t>(
               ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOW)) > 32;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
