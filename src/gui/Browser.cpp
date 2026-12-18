// SPDX-License-Identifier: Apache-2.0
#include <emscripten/emscripten.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>
EM_JS_DEPS(thl_dialogs, "$stringToNewUTF8");
namespace thl::inline THL_ABI_NAMESPACE::gui {
namespace {
struct Selection {
    std::function<void(Paths)> done;
    Paths paths;
};
}  // namespace
extern "C" EMSCRIPTEN_KEEPALIVE void thl_selection(Selection* selection, const char* path) {
    if (path) {
        selection->paths.emplace_back(path);
        return;
    }
    std::unique_ptr<Selection> owner(selection);
    owner->done(std::move(owner->paths));
}
// clang-format off
EM_JS(int, choose_files, (Selection* token,int save,int multiple,const char* path,const char* extensions), {
    if(typeof document === "undefined")return 0;
    const finish = (paths) => {
        for(const name of paths) {
            const ptr=stringToNewUTF8(name);
            _thl_selection(token,ptr);
            _free(ptr);
        }
        _thl_selection(token,0);
    };
    if(save) {
        const name=UTF8ToString(path);
        try {
            const url=URL.createObjectURL(new Blob([FS.readFile(name)]));
            const anchor=document.createElement("a");
            anchor.download=name.split("/").pop();
            anchor.href=url;
            anchor.click();
            setTimeout(()=>URL.revokeObjectURL(url),1000);
            queueMicrotask(()=>finish([name]));
            return 1;
        }catch(e){return 0;}
    }
    const input=document.createElement("input");
    input.type="file";
    input.multiple=!!multiple;
    input.accept=UTF8ToString(extensions);
    let completed=false;
    input.oncancel=()=>{if(!completed){completed=true;finish([]);}};
    input.onchange=async()=>{
        if(completed)return;
        completed=true;
        const paths=[];
        for(const file of input.files) {
            try {
                const name=file.name.split("/").pop();
                if(!name||name==="."||name==="..")continue;
                const dir="/tmp/"+crypto.randomUUID();
                FS.mkdir(dir);
                const dest=dir+"/"+name;
                FS.writeFile(dest,new Uint8Array(await file.arrayBuffer()));
                paths.push(dest);
            }catch(e){}
        }
        finish(paths);
    };
    input.click();
    return 1;
});
// clang-format on
void initialize_browser_gui() {
    platform::initialize_browser();
    set_dialogs({[](FileRequest r, std::function<void(Paths)> done) {
                     std::string extensions;
                     for (auto& ext : r.extensions) {
                         if (!extensions.empty()) { extensions += ","; }
                         extensions += "." + ext;
                     }
                     auto token = std::make_unique<Selection>(Selection{std::move(done), {}});
                     if (!choose_files(token.get(),
                                       r.save,
                                       r.multiple,
                                       r.path.c_str(),
                                       extensions.c_str())) {
                         return false;
                     }
                     token.release();
                     return true;
                 },
                 [](void*, std::string title, std::string text) {
                     return EM_ASM_INT(
                                {
                                    if (typeof window == "undefined") { return 0; }
                                    window.alert(UTF8ToString($0));
                                    return 1;
                                },
                                (title + "\n" + text).c_str()) != 0;
                 }});
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
