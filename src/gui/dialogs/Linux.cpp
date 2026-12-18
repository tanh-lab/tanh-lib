// SPDX-License-Identifier: Apache-2.0
#include <gtk/gtk.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>
#include <tanh/platform/Platform.h>

#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::gui {
bool choose(const FileRequest& r, std::function<void(Paths)> done) {
    if (!done || (r.save && r.multiple)) { return false; }
    return platform::post([r, done = std::move(done)] {
        auto* dialog = gtk_file_chooser_dialog_new(
            r.title.c_str(),
            static_cast<GtkWindow*>(r.parent),
            r.save ? GTK_FILE_CHOOSER_ACTION_SAVE : GTK_FILE_CHOOSER_ACTION_OPEN,
            "Cancel",
            GTK_RESPONSE_CANCEL,
            r.save ? "Save" : "Open",
            GTK_RESPONSE_ACCEPT,
            nullptr);
        auto* chooser = GTK_FILE_CHOOSER(dialog);
        gtk_file_chooser_set_select_multiple(chooser, r.multiple);
        if (!r.path.empty()) {
            gtk_file_chooser_set_current_folder(chooser,
                                                (r.save ? r.path.parent_path() : r.path).c_str());
        }
        if (r.save) {
            gtk_file_chooser_set_do_overwrite_confirmation(chooser, true);
            gtk_file_chooser_set_current_name(chooser, r.path.filename().c_str());
        }
        if (!r.extensions.empty()) {
            auto* filter = gtk_file_filter_new();
            for (auto& ext : r.extensions) {
                gtk_file_filter_add_pattern(filter, ("*." + ext).c_str());
            }
            gtk_file_chooser_add_filter(chooser, filter);
        }
        Paths files;
        if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
            auto* names = gtk_file_chooser_get_filenames(chooser);
            for (auto* item = names; item; item = item->next) {
                files.emplace_back(static_cast<char*>(item->data));
            }
            g_slist_free_full(names, g_free);
        }
        gtk_widget_destroy(dialog);
        done(std::move(files));
    });
}
bool message(void* parent, const std::string& title, const std::string& text) {
    auto* d = gtk_message_dialog_new(static_cast<GtkWindow*>(parent),
                                     GTK_DIALOG_MODAL,
                                     GTK_MESSAGE_INFO,
                                     GTK_BUTTONS_OK,
                                     "%s",
                                     text.c_str());
    gtk_window_set_title(GTK_WINDOW(d), title.c_str());
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
