// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>

#include <cstdlib>
#include <utility>

#include "Paths.h"

namespace thl::inline THL_ABI_NAMESPACE::platform {
namespace fs = std::filesystem;
namespace {
AppServices services;
}
void initialize_ui(AppServices s) {
    services = std::move(s);
}
fs::path directory(Directory d) {
    if (services.directory) { return services.directory(d); }
    if (d == Directory::Temporary) { return temporary_directory(); }
    if (d == Directory::Home) {
        if (auto* home = std::getenv("HOME")) { return home; }
    }
    return {};
}
bool reveal(const fs::path&) {
    return false;
}
bool post(Task task, unsigned delay_ms) {
    if (!task) { return false; }
    return services.post && services.post(std::move(task), delay_ms);
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
