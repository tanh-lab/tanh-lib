// SPDX-License-Identifier: Apache-2.0
#include <gio/gio.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include "Paths.h"

namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace fs = std::filesystem;
fs::path directory(Directory d) {
    if (d == Directory::Temporary) { return temporary_directory(); }
    if (d == Directory::ApplicationData) { return g_get_user_data_dir(); }
    if (d == Directory::Home) { return g_get_home_dir(); }
    if (auto* path = g_get_user_special_dir(d == Directory::Desktop ? G_USER_DIRECTORY_DESKTOP
                                                                    : G_USER_DIRECTORY_MUSIC)) {
        return path;
    }
    return {};
}
bool reveal(const fs::path& path) {
    if (path.empty()) { return false; }
    auto* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
    if (!uri) { return false; }
    bool ok = g_app_info_launch_default_for_uri(uri, nullptr, nullptr);
    g_free(uri);
    return ok;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
