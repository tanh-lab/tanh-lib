// SPDX-License-Identifier: Apache-2.0
#pragma once
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/gui/GUI.h>
#include <functional>
#include <string>
#include <utility>
namespace thl::inline THL_ABI_NAMESPACE::gui {
namespace {
NSString* string(const std::string& value) {
    return [NSString stringWithUTF8String:value.c_str()] ?: @"";
}
NSMutableArray<UTType*>* content_types(const FileRequest& r) {
    NSMutableArray<UTType*>* const types = [NSMutableArray array];
    for (const auto& ext : r.extensions) {
        if (auto* const type = [UTType typeWithFilenameExtension:string(ext)]) {
            [types addObject:type];
        }
    }
    return types;
}
using Completion = void (^)(NSArray<NSURL*>*);
Completion completion(std::function<void(Paths)> callback) {
    return ^(NSArray<NSURL*>* urls) {
        Paths files;
        for (NSURL* url in urls) {
            if (url.fileURL) { files.emplace_back(url.fileSystemRepresentation); }
        }
        callback(std::move(files));
    };
}
}  // namespace
}  // namespace thl::inline THL_ABI_NAMESPACE::gui
