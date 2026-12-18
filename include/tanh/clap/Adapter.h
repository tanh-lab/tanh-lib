// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <tanh/core/AbiNamespace.h>
#include <tanh/plugin/Processor.h>
namespace thl::inline THL_ABI_NAMESPACE::plugin {
// Implement once per product. Definition strings and metadata must have static lifetime.
const Definition& definition() noexcept;
TANH_API std::shared_ptr<const void> make_clap_factory(const Definition&);
}  // namespace thl::inline THL_ABI_NAMESPACE::plugin
