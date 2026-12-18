// SPDX-License-Identifier: Apache-2.0
#import <AppKit/AppKit.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>
#include "../../platform/AppleHandle.h"
#include "Apple.h"

namespace thl::inline THL_ABI_NAMESPACE::gui {
bool choose(const FileRequest& r, std::function<void(Paths)> done) {
    if (!done || (r.save && r.multiple)) { return false; }
    auto* const types = content_types(r);
    auto const finish = completion(std::move(done));
    NSSavePanel* const panel = r.save ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
    if (!r.save) { ((NSOpenPanel*)panel).allowsMultipleSelection = r.multiple; }
    panel.title = string(r.title);
    if (types.count) { panel.allowedContentTypes = types; }
    if (!r.path.empty()) {
        panel.directoryURL = [NSURL fileURLWithPath:string(r.save ? r.path.parent_path() : r.path)];
        if (r.save) { panel.nameFieldStringValue = string(r.path.filename()); }
    }
    const bool save = r.save;
    const auto complete = ^(NSModalResponse result) {
        if (result != NSModalResponseOK) {
            finish(@[]);
        } else if (save) {
            NSURL* const url = panel.URL;
            finish(url ? @[url] : @[]);
        } else {
            finish(((NSOpenPanel*)panel).URLs);
        }
    };
    if (r.parent) {
        [panel beginSheetModalForWindow:platform::borrow_object<NSWindow>(r.parent)
                      completionHandler:complete];
    } else {
        [panel beginWithCompletionHandler:complete];
    }
    return true;
}
bool message(void* parent, const std::string& title, const std::string& text) {
    auto* const alert = [NSAlert new];
    alert.messageText = string(title);
    alert.informativeText = string(text);
    if (parent) {
        [alert beginSheetModalForWindow:platform::borrow_object<NSWindow>(parent)
                      completionHandler:nil];
    } else {
        [alert runModal];
    }
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
