// SPDX-License-Identifier: Apache-2.0
#include <emscripten/emscripten.h>
#include <emscripten/eventloop.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/platform/Platform.h>
namespace thl::inline THL_ABI_NAMESPACE::platform {
void initialize_browser() {
    namespace fs = std::filesystem;
    fs::create_directories("/home/web_user/tanh");
    initialize_ui({[](Directory d) -> fs::path {
                       switch (d) {
                           case Directory::ApplicationData: return "/home/web_user/tanh";
                           case Directory::Temporary: return "/tmp";
                           case Directory::Home: return "/home/web_user";
                           default: return {};
                       }
                   },
                   [](Task task, unsigned delay) {
                       auto run = [](void* data) {
                           std::unique_ptr<Task> callback(static_cast<Task*>(data));
                           (*callback)();
                       };
                       auto owner = std::make_unique<Task>(std::move(task));
                       emscripten_set_timeout(run, delay, owner.release());
                       return true;
                   }});
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
