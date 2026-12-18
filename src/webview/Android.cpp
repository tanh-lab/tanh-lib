// SPDX-License-Identifier: Apache-2.0
#include "../platform/Android.h"

#include <jni.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>

#include <array>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "tanh/gui/GUI.h"
namespace thl::inline THL_ABI_NAMESPACE::gui {
namespace {
android::Bridge bridge;
android::Registry<std::shared_ptr<WebOptions>> views;
jobjectArray fetch(JNIEnv* env, jclass, jlong id, jstring path) {
    auto const options = views.get(id);
    if (!options || !options->fetch) { return nullptr; }
    try {
        auto resource = options->fetch(android::utf8(env, path));
        if (!resource) { return nullptr; }
        auto result = env->NewObjectArray(2, env->FindClass("[B"), nullptr);
        env->SetObjectArrayElement(result, 0, android::bytes(env, resource->mime));
        env->SetObjectArrayElement(result, 1, android::bytes(env, resource->bytes));
        return result;
    } catch (...) { return nullptr; }
}
jstring invoke(JNIEnv* env, jclass, jlong id, jstring key, jstring json) {
    auto const options = views.get(id);
    if (!options) { return nullptr; }
    try {
        auto const name = android::utf8(env, key);
        for (auto& [k, fn] : options->bindings) {
            if (k == name) { return android::string(env, fn(android::utf8(env, json))); }
        }
    } catch (...) { return nullptr; }
    return nullptr;
}
template <class... Args>
bool perform(const char* method, const char* signature, Args... args) {
    android::Call call(bridge);
    if (!call.env) { return false; }
    call.env->CallStaticVoidMethod(bridge.type, call.method(method, signature), args...);
    return !call.failed();
}
AppView create_view(WebOptions options) {
    android::Call call(bridge);
    auto* env = call.env;
    if (!env) { throw std::runtime_error("No JVM"); }
    std::vector<std::string> keys;
    keys.reserve(options.bindings.size());
    for (auto const& item : options.bindings) { keys.push_back(item.first); }
    auto const id = views.insert(std::make_shared<WebOptions>(std::move(options)));
    auto local = env->CallStaticObjectMethod(
        bridge.type,
        call.method("create", "(J[Ljava/lang/String;)Landroid/webkit/WebView;"),
        id,
        android::strings(env, keys));
    if (call.failed() || !local) {
        views.get(id, true);
        throw std::runtime_error("No Android WebView");
    }
    auto view = env->NewGlobalRef(local);
    return {.handle = view,
            .evaluate =
                [view](const std::string& js) {
                    android::Call const frame(bridge);
                    return frame.env && perform("evaluate",
                                                "(Landroid/webkit/WebView;Ljava/lang/String;)V",
                                                view,
                                                android::string(frame.env, js));
                },
            .close =
                [view, id] {
                    views.get(id, true);
                    perform("destroy", "(Landroid/webkit/WebView;)V", view);
                    android::Call const frame(bridge);
                    if (frame.env) { frame.env->DeleteGlobalRef(view); }
                }};
}
}  // namespace
bool initialize_android_webview(JNIEnv* env, jobject activity) {
    std::array methods{
        JNINativeMethod{.name = "fetch",
                        .signature = "(JLjava/lang/String;)[[B",
                        .fnPtr = reinterpret_cast<void*>(fetch)},
        JNINativeMethod{.name = "invoke",
                        .signature = "(JLjava/lang/String;Ljava/lang/String;)Ljava/lang/String;",
                        .fnPtr = reinterpret_cast<void*>(invoke)}};
    if (!initialize_android_gui(env, activity) ||
        !bridge.bind(env, methods.data(), methods.size())) {
        return false;
    }
    set_view_factory(create_view);
    return true;
}
bool attach_view(void* view, void* parent) {
    return view && parent &&
           perform("attach", "(Landroid/webkit/WebView;Landroid/view/ViewGroup;)V", view, parent);
}
void detach_view(void* view) {
    if (view) { perform("detach", "(Landroid/webkit/WebView;)V", view); }
}
void show_view(void* view, bool visible) {
    if (view) { perform("show", "(Landroid/webkit/WebView;Z)V", view, visible); }
}
void resize_view(void* view, unsigned width, unsigned height) {
    if (view) { perform("resize", "(Landroid/webkit/WebView;II)V", view, width, height); }
}
void* dialog_parent(void*) {
    return nullptr;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
