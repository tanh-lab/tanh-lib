// SPDX-License-Identifier: Apache-2.0
#include <gtk/gtkx.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>

#include <cstdint>
namespace thl::inline THL_ABI_NAMESPACE::gui {
bool attach_view(void* view, void* parent) {
    if (!view || !parent) { return false; }
    auto* plug = gtk_plug_new(reinterpret_cast<uintptr_t>(parent));
    gtk_container_add(GTK_CONTAINER(plug), GTK_WIDGET(view));
    gtk_widget_show_all(plug);
    return true;
}
void detach_view(void* view) {
    if (!view) { return; }
    auto* parent = gtk_widget_get_parent(GTK_WIDGET(view));
    if (parent && GTK_IS_PLUG(parent)) {
        gtk_container_remove(GTK_CONTAINER(parent), GTK_WIDGET(view));
        gtk_widget_destroy(parent);
    }
}
void resize_view(void* view, unsigned width, unsigned height) {
    if (!view) { return; }
    gtk_widget_set_size_request(GTK_WIDGET(view), width, height);
}
void show_view(void* view, bool visible) {
    if (!view) { return; }
    gtk_widget_set_visible(GTK_WIDGET(view), visible);
}
void* dialog_parent(void* view) {
    return gtk_widget_get_toplevel(GTK_WIDGET(view));
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
