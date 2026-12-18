// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>

#include <functional>
#include <string>
#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::gui {
namespace {
Dialogs dialogs;
}
void set_dialogs(Dialogs d) {
    dialogs = std::move(d);
}
bool choose(const FileRequest& r, std::function<void(Paths)> done) {
    if (!done || (r.save && r.multiple)) { return false; }
    return dialogs.choose && dialogs.choose(r, std::move(done));
}
bool message(void* parent, const std::string& title, const std::string& text) {
    return dialogs.message && dialogs.message(parent, title, text);
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
