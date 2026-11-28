// Parsing, building, pattern matching and dispatching allocate nothing. This file replaces
// the global operator new and operator delete to count the calling thread's allocations,
// which is why it is an executable of its own (test_osc_allocation), as test_core_allocation
// is. Not built with ThreadSanitizer, LeakSanitizer or MemorySanitizer, whose runtimes define
// these operators themselves (see CMakeLists.txt).

#include <gtest/gtest.h>
#include <tanh/osc/Dispatcher.h>
#include <tanh/osc/Endpoint.h>
#include <tanh/osc/Message.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <span>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

using namespace thl::osc;

namespace {

// Thread-local and constant-initialised, so reading it allocates nothing and another thread's
// allocations are not counted.
constinit thread_local uint64_t t_allocations = 0;

void* allocate(std::size_t size) noexcept {
    ++t_allocations;
    return std::malloc(std::max<std::size_t>(size, 1));
}

void* allocate(std::size_t size, std::align_val_t alignment) noexcept {
    ++t_allocations;
#if defined(_WIN32)
    return _aligned_malloc(std::max<std::size_t>(size, 1), static_cast<std::size_t>(alignment));
#else
    void* block = nullptr;
    const std::size_t at_least_a_pointer =
        std::max(static_cast<std::size_t>(alignment), sizeof(void*));
    // NOLINTNEXTLINE(misc-include-cleaner) POSIX declares it in <stdlib.h>, behind <cstdlib>
    if (posix_memalign(&block, at_least_a_pointer, std::max<std::size_t>(size, 1)) != 0) {
        return nullptr;
    }
    return block;
#endif
}

void release(void* block) noexcept {
    std::free(block);
}

void release_aligned(void* block) noexcept {
#if defined(_WIN32)
    _aligned_free(block);
#else
    std::free(block);
#endif
}

void* or_bad_alloc(void* block) {
    if (block == nullptr) { throw std::bad_alloc(); }
    return block;
}

}  // namespace

// Every replaceable form, so that no block is freed by another allocator than its own.
void* operator new(std::size_t size) {
    return or_bad_alloc(allocate(size));
}
void* operator new[](std::size_t size) {
    return or_bad_alloc(allocate(size));
}
void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
    return allocate(size);
}
void* operator new[](std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
    return allocate(size);
}
void* operator new(std::size_t size, std::align_val_t alignment) {
    return or_bad_alloc(allocate(size, alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment) {
    return or_bad_alloc(allocate(size, alignment));
}
void* operator new(std::size_t size,
                   std::align_val_t alignment,
                   const std::nothrow_t& /*tag*/) noexcept {
    return allocate(size, alignment);
}
void* operator new[](std::size_t size,
                     std::align_val_t alignment,
                     const std::nothrow_t& /*tag*/) noexcept {
    return allocate(size, alignment);
}
void operator delete(void* block) noexcept {
    release(block);
}
void operator delete[](void* block) noexcept {
    release(block);
}
void operator delete(void* block, std::size_t /*size*/) noexcept {
    release(block);
}
void operator delete[](void* block, std::size_t /*size*/) noexcept {
    release(block);
}
void operator delete(void* block, const std::nothrow_t& /*tag*/) noexcept {
    release(block);
}
void operator delete[](void* block, const std::nothrow_t& /*tag*/) noexcept {
    release(block);
}
void operator delete(void* block, std::align_val_t /*alignment*/) noexcept {
    release_aligned(block);
}
void operator delete[](void* block, std::align_val_t /*alignment*/) noexcept {
    release_aligned(block);
}
void operator delete(void* block, std::size_t /*size*/, std::align_val_t /*alignment*/) noexcept {
    release_aligned(block);
}
void operator delete[](void* block, std::size_t /*size*/, std::align_val_t /*alignment*/) noexcept {
    release_aligned(block);
}
void operator delete(void* block,
                     std::align_val_t /*alignment*/,
                     const std::nothrow_t& /*tag*/) noexcept {
    release_aligned(block);
}
void operator delete[](void* block,
                       std::align_val_t /*alignment*/,
                       const std::nothrow_t& /*tag*/) noexcept {
    release_aligned(block);
}

namespace {

/// How many allocations @p f made on this thread.
template <typename F>
uint64_t allocations_of(F&& f) {
    const uint64_t before = t_allocations;
    f();
    return t_allocations - before;
}

std::vector<std::byte> a_message() {
    std::vector<std::byte> buffer(256);
    const std::array<std::byte, 3> blob{std::byte{1}, std::byte{2}, std::byte{3}};
    const auto packet = MessageBuilder(buffer)
                            .address("/param/crank/normal_rpm")
                            .add(int32_t{1})
                            .add(int64_t{2})
                            .add(3.0f)
                            .add(4.0)
                            .add("a string longer than any small-string buffer of a library")
                            .add(true)
                            .add_nil()
                            .add_blob(blob)
                            .finish();
    EXPECT_TRUE(packet.has_value());
    buffer.resize(packet ? packet->size() : 0);
    return buffer;
}

}  // namespace

TEST(OscAllocation, CountsAnAllocation) {
    // The probe itself works.
    EXPECT_EQ(allocations_of([] {
                  const int* volatile block = new int(1);  // volatile: not elided
                  delete block;
              }),
              1u);
}

TEST(OscAllocation, ParsingAndReadingAllocateNothing) {
    const std::vector<std::byte> bytes = a_message();
    double sum = 0.0;
    size_t length = 0;
    const uint64_t count = allocations_of([&] {
        const auto view = MessageView::parse(bytes);
        if (!view) { return; }
        sum += *view->int32(0) + static_cast<double>(*view->int64(1)) + *view->float32(2) +
               *view->float64(3);
        length += view->string(4)->size() + view->blob(7)->size() + view->address().size();
        sum += *view->number(5);
        sum += view->boolean(5).value_or(false) ? 1.0 : 0.0;
        sum += view->type(6) == ArgType::Nil ? 1.0 : 0.0;
    });
    EXPECT_EQ(count, 0u);
    EXPECT_EQ(sum, 1.0 + 2.0 + 3.0 + 4.0 + 1.0 + 1.0 + 1.0);
    EXPECT_GT(length, 0u);
}

TEST(OscAllocation, WalkingBundlesAllocatesNothing) {
    const std::vector<std::byte> message = a_message();
    // A bundle in a bundle around the message.
    std::vector<std::byte> inner(16, std::byte{0});
    std::vector<std::byte> outer(16, std::byte{0});
    const std::string_view tag("#bundle\0", 8);
    for (size_t i = 0; i < tag.size(); ++i) {
        inner[i] = static_cast<std::byte>(tag[i]);
        outer[i] = static_cast<std::byte>(tag[i]);
    }
    const auto append_element = [](std::vector<std::byte>& to, const std::vector<std::byte>& e) {
        const auto size = static_cast<uint32_t>(e.size());
        for (const uint32_t shift : {24U, 16U, 8U, 0U}) {
            to.push_back(static_cast<std::byte>(size >> shift));
        }
        to.insert(to.end(), e.begin(), e.end());
    };
    append_element(inner, message);
    append_element(inner, message);
    append_element(outer, inner);

    size_t messages = 0;
    bool well_formed = false;
    const uint64_t count = allocations_of([&] {
        well_formed = for_each_message(outer, [&](const MessageView& view) {
            messages += view.address().empty() ? 0 : 1;
        });
    });
    EXPECT_EQ(count, 0u);
    EXPECT_TRUE(well_formed);
    EXPECT_EQ(messages, 2u);
}

TEST(OscAllocation, BuildingAllocatesNothing) {
    std::array<std::byte, 512> buffer{};
    const std::array<std::byte, 5> blob{};
    bool built = false;
    const uint64_t count = allocations_of([&] {
        MessageBuilder builder(buffer);
        builder.address("/param/value")
            .add("crank.normal_rpm")
            .add(90.0)
            .add(1.5f)
            .add(int32_t{3})
            .add(int64_t{4})
            .add(false)
            .add_nil()
            .add_blob(blob)
            .add(std::string_view("a string longer than any small-string buffer of a library"));
        built = builder.finish().has_value();
    });
    EXPECT_EQ(count, 0u);
    EXPECT_TRUE(built);
}

TEST(OscAllocation, MatchingAndDispatchingAllocateNothing) {
    Dispatcher dispatcher;
    int calls = 0;
    dispatcher.add("/param//*",
                   [&calls](const MessageView& /*m*/, const Endpoint& /*f*/) { ++calls; });
    dispatcher.add("/{crank,logic}/[a-z]*",
                   [&calls](const MessageView& /*m*/, const Endpoint& /*f*/) { ++calls; });
    const std::vector<std::byte> bytes = a_message();

    bool matched = false;
    size_t matching = 0;
    bool well_formed = false;
    const uint64_t count = allocations_of([&] {
        matched = pattern_matches("/param/*/normal_?pm", "/param/crank/normal_rpm");
        matching = dispatcher.match_count("/param/crank/normal_rpm");
        well_formed = dispatcher.dispatch(bytes, Endpoint::ipv4(127, 0, 0, 1, 9000));
    });
    EXPECT_EQ(count, 0u);
    EXPECT_TRUE(matched);
    EXPECT_EQ(matching, 1u);
    EXPECT_TRUE(well_formed);
    EXPECT_EQ(calls, 1);
}
