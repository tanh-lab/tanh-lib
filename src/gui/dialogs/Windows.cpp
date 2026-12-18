// SPDX-License-Identifier: Apache-2.0
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>
// clang-format off
#include <windows.h>
#include <commdlg.h>
// clang-format on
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
        std::vector<wchar_t> buf(65536);
        auto title = std::filesystem::u8path(r.title).wstring();
        auto path = r.save ? r.path.parent_path() : r.path;
        if (r.save) { wcsncpy_s(buf.data(), buf.size(), r.path.filename().c_str(), _TRUNCATE); }
        OPENFILENAMEW dialog{sizeof(OPENFILENAMEW)};
        dialog.hwndOwner = static_cast<HWND>(r.parent);
        dialog.lpstrTitle = title.c_str();
        dialog.lpstrInitialDir = path.c_str();
        dialog.lpstrFile = buf.data();
        dialog.nMaxFile = DWORD(buf.size());
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR |
                       (r.save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST) |
                       (r.multiple ? OFN_ALLOWMULTISELECT : 0);
        std::wstring filter;
        for (auto& ext : r.extensions) {
            if (!filter.empty()) { filter += L";"; }
            filter += L"*." + std::filesystem::u8path(ext).wstring();
        }
        if (!filter.empty()) {
            filter += L'\0';
            filter += filter;
            dialog.lpstrFilter = filter.c_str();
        }
        Paths files;
        if (r.save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog)) {
            std::filesystem::path first = buf.data();
            auto* next = buf.data() + first.native().size() + 1;
            if (!r.multiple || !*next) {
                files.push_back(first);
            } else {
                while (*next) {
                    files.push_back(first / next);
                    next += wcslen(next) + 1;
                }
            }
        }
        done(std::move(files));
    });
}
bool message(void* parent, const std::string& title, const std::string& text) {
    MessageBoxW(static_cast<HWND>(parent),
                std::filesystem::u8path(text).c_str(),
                std::filesystem::u8path(title).c_str(),
                MB_OK);
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
