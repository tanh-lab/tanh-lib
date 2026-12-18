// SPDX-License-Identifier: Apache-2.0
#include <emscripten/emscripten.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>
EM_JS_DEPS(thl_webview, "$stringToNewUTF8");
#include <stdexcept>
namespace thl::inline THL_ABI_NAMESPACE::gui {
extern "C" EMSCRIPTEN_KEEPALIVE void thl_web_fetch(WebOptions* options, const char* path) {
    if (!options->fetch) { return; }
    try {
        if (auto data = options->fetch(path)) {
            EM_ASM(
                {
                    Module.thlResource = {};
                    Module.thlResource.bytes = HEAPU8.slice($0, $0 + $1);
                    Module.thlResource.mime = UTF8ToString($2);
                },
                data->bytes.data(),
                data->bytes.size(),
                data->mime.c_str());
        }
    } catch (...) {}
}
extern "C" EMSCRIPTEN_KEEPALIVE void thl_web_invoke(WebOptions* options,
                                                    unsigned i,
                                                    const char* args) {
    try {
        auto result = options->bindings.at(i).second(args);
        EM_ASM({ Module.thlReply = UTF8ToString($0); }, result.c_str());
    } catch (...) {}
}
// clang-format off
EM_JS(void, create_frame,(WebOptions* id),{
    if(!Module.thlFrames)Module.thlFrames=new Map();
    const frame=document.createElement("iframe");
    frame.style.border="0";
    document.body.appendChild(frame);
    const urls=[];
    const state={frame,urls};
    Module.thlFrames.set(id,state);
    state.withString=(text,fn)=>{
        const ptr=stringToNewUTF8(text);
        try{fn(ptr);}finally{_free(ptr);}
    };
    state.resource=path=>{
        Module.thlResource=null;
        state.withString(path,p=>_thl_web_fetch(id,p));
        const result=Module.thlResource;
        Module.thlResource=null;
        return result;
    };
    state.bindings=[];
});
EM_JS(void, add_binding,(WebOptions* id,const char* name,unsigned index),{
    const state=Module.thlFrames.get(id);
    state.bindings.push([UTF8ToString(name),async(...args)=>{
        if(Module.thlFrames.get(id)!==state)throw Error("View closed");
        Module.thlReply=undefined;
        state.withString(JSON.stringify(args),p=>_thl_web_invoke(id,index,p));
        return JSON.parse(Module.thlReply);
    }]);
});
EM_JS(void, load_frame,(WebOptions* id),{
    const state=Module.thlFrames.get(id);
    for(const url of state.urls)URL.revokeObjectURL(url);
    state.urls.length=0;
    const win=state.frame.contentWindow;
    const root=state.resource("/");
    const html=root?new TextDecoder().decode(root.bytes):"<html><body></body></html>";
    const page=new DOMParser().parseFromString(html,"text/html");
    for(const element of page.querySelectorAll("script[src],link[href],img[src],source[src]")){
        const attr=element.hasAttribute("src")?"src":"href";
        const url=new URL(element.getAttribute(attr),"https://tanh.invalid/");
        if(url.origin!=="https://tanh.invalid")continue;
        const file=state.resource(decodeURIComponent(url.pathname));
        if(!file)continue;
        const blob=URL.createObjectURL(new Blob([file.bytes],{type:file.mime}));
        state.urls.push(blob);
        element.setAttribute(attr,blob);
    }
    win.document.open();
    for(const [name,fn] of state.bindings)win[name]=fn;
    win.document.write("<!doctype html>"+page.documentElement.outerHTML);
    win.document.close();
});
// clang-format on
void initialize_browser_webview() {
    initialize_browser_gui();
    set_view_factory([](WebOptions options) {
        auto data = std::make_shared<WebOptions>(std::move(options));
        auto* id = data.get();
        create_frame(id);
        unsigned i = 0;
        for (auto& [key, fn] : data->bindings) { add_binding(id, key.c_str(), i++); }
        load_frame(id);
        return AppView{id,
                       [data](const std::string& code) {
                           return EM_ASM_INT(
                                      {
                                          try {
                                              Module.thlFrames.get($0).frame.contentWindow.eval(
                                                  UTF8ToString($1));
                                              return 1;
                                          } catch (e) { return 0; }
                                      },
                                      data.get(),
                                      code.c_str()) != 0;
                       },
                       [data] {
                           EM_ASM(
                               {
                                   const state = Module.thlFrames.get($0);
                                   Module.thlFrames.delete($0);
                                   state.frame.remove();
                                   for (const url of state.urls) { URL.revokeObjectURL(url); }
                               },
                               data.get());
                       }};
    });
}
bool attach_view(void* view, void* parent) {
    if (!view || !parent) { return false; }
    auto result = EM_ASM_INT(
        {
            const target = document.querySelector(UTF8ToString($1));
            const state = Module.thlFrames.get($0);
            if (!target || !state) { return 0; }
            if (target == state.frame.parentNode) { return 1; }
            if (target.moveBefore && state.frame.isConnected) {
                target.moveBefore(state.frame, null);
                return 1;
            }
            target.appendChild(state.frame);
            return 2;
        },
        view,
        parent);
    // Browsers without moveBefore recreate the iframe's browsing context on insertion.
    if (result == 2) { load_frame(static_cast<WebOptions*>(view)); }
    return result != 0;
}
void detach_view(void* view) {
    if (view) {
        EM_ASM({ Module.thlFrames.get($0).frame.remove(); }, view);
    }
}
void show_view(void* view, bool visible) {
    if (view) {
        EM_ASM({ Module.thlFrames.get($0).frame.hidden = !$1; }, view, visible);
    }
}
void resize_view(void* view, unsigned width, unsigned height) {
    if (view) {
        EM_ASM(
            {
                const f = Module.thlFrames.get($0).frame;
                f.width = $1;
                f.height = $2;
            },
            view,
            width,
            height);
    }
}
void* dialog_parent(void*) {
    return nullptr;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
