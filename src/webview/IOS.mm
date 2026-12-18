// SPDX-License-Identifier: Apache-2.0
#import <WebKit/WebKit.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/webview/WebView.h>
using namespace thl::gui;
@interface THLWebHandler
    : NSObject <WKURLSchemeHandler, WKScriptMessageHandlerWithReply, WKNavigationDelegate> {
@public
    WebOptions options;
}
@end
@implementation THLWebHandler
- (void)webView:(WKWebView*)view startURLSchemeTask:(id<WKURLSchemeTask>)task {
    NSURL* url = task.request.URL;
    try {
        if (options.fetch && [url.host isEqualToString:@"app"]) {
            auto resource = options.fetch(url.path.UTF8String ?: "/");
            if (resource) {
                NSData* data = [NSData dataWithBytes:resource->bytes.data()
                                              length:resource->bytes.size()];
                // Fetch and WebAssembly streaming inspect the HTTP status and
                // Content-Type header even when loading via a custom URL scheme.
                auto* response = [[NSHTTPURLResponse alloc]
                     initWithURL:url
                      statusCode:200
                     HTTPVersion:@"HTTP/1.1"
                    headerFields:@{
                        @"Content-Type": [NSString stringWithUTF8String:resource->mime.c_str()],
                        @"Content-Length": @(data.length).stringValue
                    }];
                [task didReceiveResponse:response];
                [task didReceiveData:data];
                [task didFinish];
                return;
            }
        }
    } catch (...) {}
    [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain
                                               code:NSURLErrorFileDoesNotExist
                                           userInfo:nil]];
}
- (void)webView:(WKWebView*)view stopURLSchemeTask:(id<WKURLSchemeTask>)task {
}
- (void)webView:(WKWebView*)view
    decidePolicyForNavigationAction:(WKNavigationAction*)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))complete {
    NSURL* url = action.request.URL;
    complete([url.scheme isEqualToString:@"tanh"] && [url.host isEqualToString:@"app"]
                 ? WKNavigationActionPolicyAllow
                 : WKNavigationActionPolicyCancel);
}
- (void)userContentController:(WKUserContentController*)controller
      didReceiveScriptMessage:(WKScriptMessage*)message
                 replyHandler:(void (^)(id, NSString*))reply {
    auto* origin = message.frameInfo.securityOrigin;
    if (!message.frameInfo.mainFrame || ![origin.protocol isEqualToString:@"tanh"] ||
        ![origin.host isEqualToString:@"app"] || ![message.body isKindOfClass:NSString.class]) {
        reply(nil, @"Invalid bridge request");
        return;
    }
    try {
        for (auto& [name, fn] : options.bindings) {
            if (name != message.name.UTF8String) { continue; }
            auto json = fn([(NSString*)message.body UTF8String]);
            reply([NSString stringWithUTF8String:json.c_str()], nil);
            return;
        }
    } catch (...) {}
    reply(nil, @"Binding failed");
}
@end
namespace thl::inline THL_ABI_NAMESPACE::gui {
struct WebView::Impl {
    WKWebView* view;
    THLWebHandler* handler = [THLWebHandler new];
    explicit Impl(WebOptions options) {
        handler->options = std::move(options);
        auto* config = [WKWebViewConfiguration new];
        [config setURLSchemeHandler:handler forURLScheme:@"tanh"];
        auto* controller = config.userContentController;
        for (auto& [name, fn] : handler->options.bindings) {
            auto* key = [NSString stringWithUTF8String:name.c_str()];
            [controller addScriptMessageHandlerWithReply:handler
                                            contentWorld:WKContentWorld.pageWorld
                                                    name:key];
            auto* encoded = [NSJSONSerialization dataWithJSONObject:key
                                                            options:NSJSONWritingFragmentsAllowed
                                                              error:nil];
            auto* literal = [[NSString alloc] initWithData:encoded encoding:NSUTF8StringEncoding];
            auto* source = [NSString
                stringWithFormat:@"(k=>{window[k]=(...a)=>window.webkit.messageHandlers[k]."
                                 @"postMessage(JSON.stringify(a)).then(JSON.parse)})(%@);",
                                 literal];
            [controller addUserScript:[[WKUserScript alloc]
                                            initWithSource:source
                                             injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                          forMainFrameOnly:YES]];
        }
        view = [[WKWebView alloc] initWithFrame:CGRectZero configuration:config];
        view.navigationDelegate = handler;
        view.scrollView.scrollEnabled = NO;
        [view loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"tanh://app/"]]];
    }
    ~Impl() {
        [view stopLoading];
        [view.configuration.userContentController removeAllScriptMessageHandlers];
        handler->options = {};
        [view removeFromSuperview];
    }
};
WebView::WebView(WebOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}
WebView::~WebView() = default;
void* WebView::handle() const {
    return (__bridge void*)m_impl->view;
}
bool WebView::evaluate(const std::string& js) {
    [m_impl->view evaluateJavaScript:[NSString stringWithUTF8String:js.c_str()]
                   completionHandler:nil];
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
