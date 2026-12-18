// SPDX-License-Identifier: Apache-2.0
#import <UIKit/UIKit.h>
#import <objc/runtime.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>
#include "../../platform/AppleHandle.h"
#include "Apple.h"
@interface THLFileDelegate : NSObject <UIDocumentPickerDelegate>
@property(nonatomic, copy) void (^finish)(NSArray<NSURL*>*);
@end
@implementation THLFileDelegate
- (void)documentPicker:(UIDocumentPickerViewController*)picker
    didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    self.finish(urls);
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController*)picker {
    self.finish(@[]);
}
@end

namespace thl::inline THL_ABI_NAMESPACE::gui {
bool choose(const FileRequest& r, std::function<void(Paths)> done) {
    if (!done || (r.save && r.multiple)) { return false; }
    auto* const types = content_types(r);
    auto const finish = completion(std::move(done));
    if (!r.parent || (r.save && r.path.empty())) { return false; }
    if (!types.count) { [types addObject:UTTypeData]; }
    UIDocumentPickerViewController* picker =
        r.save
            ? [[UIDocumentPickerViewController alloc]
                  initForExportingURLs:@[[NSURL fileURLWithPath:string(r.path)]]
                                asCopy:YES]
            : [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:types asCopy:YES];
    picker.allowsMultipleSelection = r.multiple;
    auto* delegate = [THLFileDelegate new];
    delegate.finish = finish;
    objc_setAssociatedObject(picker,
                             @selector(delegate),
                             delegate,
                             OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    picker.delegate = delegate;
    [platform::borrow_object<UIViewController>(r.parent) presentViewController:picker
                                                                      animated:YES
                                                                    completion:nil];
    return true;
}
bool message(void* parent, const std::string& title, const std::string& text) {
    if (!parent) { return false; }
    auto* const alert = [UIAlertController alertControllerWithTitle:string(title)
                                                            message:string(text)
                                                     preferredStyle:UIAlertControllerStyleAlert];
    [alert addAction:[UIAlertAction actionWithTitle:@"OK"
                                              style:UIAlertActionStyleDefault
                                            handler:nil]];
    [platform::borrow_object<UIViewController>(parent) presentViewController:alert
                                                                    animated:YES
                                                                  completion:nil];
    return true;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
