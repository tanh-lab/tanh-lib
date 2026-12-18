// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>
#include <windows.h>
namespace thl::inline THL_ABI_NAMESPACE::gui {
bool attach_view(void* view, void* parent) {
    if (!view || !parent) { return false; }
    auto hwnd = static_cast<HWND>(view);
    SetWindowLongPtr(hwnd, GWL_STYLE, (GetWindowLongPtr(hwnd, GWL_STYLE) & ~WS_POPUP) | WS_CHILD);
    SetLastError(0);
    if (!SetParent(hwnd, static_cast<HWND>(parent)) && GetLastError()) { return false; }
    return true;
}
void detach_view(void* view) {
    if (!view) { return; }
    SetParent(static_cast<HWND>(view), nullptr);
}
void resize_view(void* view, unsigned width, unsigned height) {
    if (!view) { return; }
    MoveWindow(static_cast<HWND>(view), 0, 0, width, height, TRUE);
}
void show_view(void* view, bool visible) {
    if (!view) { return; }
    ShowWindow(static_cast<HWND>(view), visible ? SW_SHOW : SW_HIDE);
}
void* dialog_parent(void* view) {
    return view;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
