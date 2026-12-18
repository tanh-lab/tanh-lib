// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>
#include "../platform/AppleHandle.h"
#if THL_PLATFORM_MACOS
#import <AppKit/AppKit.h>
using NativeView = NSView;
#elif THL_PLATFORM_IOS
#import <UIKit/UIKit.h>
using NativeView = UIView;
#endif
namespace thl::inline THL_ABI_NAMESPACE::gui {
bool attach_view(void* view, void* parent) {
    if (!view || !parent) { return false; }
    auto* const v = platform::borrow_object<NativeView>(view);
    auto* const p = platform::borrow_object<NativeView>(parent);
    v.frame = p.bounds;
#if THL_PLATFORM_MACOS
    v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
#else
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
#endif
    [p addSubview:v];
    return true;
}
void detach_view(void* view) {
    if (!view) { return; }
    [platform::borrow_object<NativeView>(view) removeFromSuperview];
}
void resize_view(void* view, unsigned width, unsigned height) {
    if (!view) { return; }
    (platform::borrow_object<NativeView>(view)).frame = CGRectMake(0, 0, width, height);
}
void show_view(void* view, bool visible) {
    if (!view) { return; }
    (platform::borrow_object<NativeView>(view)).hidden = !visible;
}
void* dialog_parent(void* view) {
#if THL_PLATFORM_MACOS
    return (__bridge void*)(platform::borrow_object<NSView>(view)).window;
#elif THL_PLATFORM_IOS
    UIResponder* responder = platform::borrow_object<UIView>(view);
    while (responder && ![responder isKindOfClass:UIViewController.class]) {
        responder = responder.nextResponder;
    }
    return (__bridge void*)responder;
#endif
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
