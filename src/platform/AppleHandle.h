// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>

namespace thl::inline THL_ABI_NAMESPACE::platform {
// Borrow the native object behind a host-owned opaque handle. ARC ownership
// stays with the host for both AppKit and UIKit views and presenters.
template <class Object>
Object* borrow_object(void* handle) noexcept {
    return (__bridge Object*)handle;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::platform
