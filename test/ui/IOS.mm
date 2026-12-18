// SPDX-License-Identifier: Apache-2.0
#import <UIKit/UIKit.h>
#include <tanh/webview/WebView.h>
namespace gui = thl::gui;
namespace platform = thl::platform;
@interface TestDelegate : UIResponder <UIApplicationDelegate> {
    std::unique_ptr<gui::WebView> browser;
    platform::Timer timer;
}
@property(nonatomic, strong) UIWindow* window;
@end
@implementation TestDelegate
- (BOOL)application:(UIApplication*)app didFinishLaunchingWithOptions:(NSDictionary*)options {
    platform::initialize_ui();
    self.window = [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
    UIViewController* controller = [UIViewController new];
    self.window.rootViewController = controller;
    [self.window makeKeyAndVisible];
    gui::WebOptions page;
    page.fetch = [](const std::string& path) -> std::optional<gui::Resource> {
        if (path != "/") { return {}; }
        return gui::Resource{
            R"page(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"></head>
<body><h2>Loading bridge</h2><p>Waiting for timer</p><button onclick="chooseFile()">Choose file</button>
<script>echoNumber(42).then(v=>document.querySelector("h2").textContent="Bridge "+v).catch(e=>document.querySelector("h2").textContent=e.message)</script></body></html>)page",
            "text/html"};
    };
    page.bindings.emplace_back("echoNumber",
                               [](std::string_view args) { return args == "[42]" ? "42" : "0"; });
    __weak TestDelegate* owner = self;
    page.bindings.emplace_back("chooseFile", [owner](std::string_view) {
        TestDelegate* delegate = owner;
        if (!delegate) { return "false"; }
        gui::FileRequest request;
        request.parent = gui::dialog_parent(delegate->browser->handle());
        return gui::choose(request,
                           [owner](gui::Paths files) {
                               TestDelegate* target = owner;
                               if (target) {
                                   target->browser->evaluate(
                                       files.empty()
                                           ? "document.querySelector('p').textContent='Cancelled'"
                                           : "document.querySelector('p').textContent='Imported'");
                               }
                           })
                   ? "true"
                   : "false";
    });
    browser = std::make_unique<gui::WebView>(std::move(page));
    gui::attach_view(browser->handle(), (__bridge void*)controller.view);
    timer.start(500, [owner, count = 0]() mutable {
        TestDelegate* target = owner;
        if (!target || ++count < 3) { return; }
        target->timer.stop();
        target->browser->evaluate("document.querySelector('p').textContent='Timer passed'");
    });
    return YES;
}
@end
int main(int argc, char** argv) {
    @autoreleasepool {
        return UIApplicationMain(argc, argv, nil, NSStringFromClass(TestDelegate.class));
    }
}
