// SPDX-License-Identifier: Apache-2.0
#include "clap/entry.h"

#include <tanh/clap/Adapter.h>

#include <cstring>

#include "clap/factory/plugin-factory.h"
#include "clap/private/macros.h"
#include "clap/version.h"
namespace {
const void* get_factory(const char* id) {
    if (!id || std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) != 0) { return nullptr; }
    try {
        static const auto k_factory = thl::plugin::make_clap_factory(thl::plugin::definition());
        return k_factory.get();
    } catch (...) { return nullptr; }
}
}  // namespace
extern "C" CLAP_EXPORT constinit const clap_plugin_entry_t clap_entry = {
    .clap_version = CLAP_VERSION,
    .init = [](const char*) { return true; },
    .deinit = [] {},
    .get_factory = get_factory};
