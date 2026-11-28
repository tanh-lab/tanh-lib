// The saturator and its oversampler allocate nothing once prepared: process(), the setters,
// reset(), up() and down(). This file replaces the global operator new and operator delete to
// count the calling thread's allocations, which is why it is an executable of its own
// (test_dsp_allocation), as test_core_allocation is. Not built with ThreadSanitizer,
// LeakSanitizer or MemorySanitizer, whose runtimes define these operators themselves (see
// CMakeLists.txt).

#include <gtest/gtest.h>
#include <tanh/core/BufferView.h>
#include <tanh/dsp/fx/Saturator.h>
#include <tanh/dsp/utils/Oversampler.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numbers>
#include <span>
#include <vector>

#if defined(_WIN32)
#include <malloc.h>
#endif

using thl::core::BufferView;
using thl::dsp::fx::SaturatorImpl;
using thl::dsp::utils::Oversampler;

namespace {

/// A saturator with plain settable parameters.
class TestSaturator : public SaturatorImpl {
public:
    using SaturatorImpl::SaturatorImpl;

    float m_drive_db = 0.0f;
    float m_asymmetry = 0.0f;
    float m_antialiasing = 1.0f;

protected:
    float get_parameter_float(Parameter parameter, uint32_t /*modulation_offset*/) override {
        switch (parameter) {
            case Drive: return m_drive_db;
            case Asymmetry: return m_asymmetry;
            case Antialiasing: return m_antialiasing;
            default: return 0.0f;
        }
    }
};

}  // namespace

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

std::vector<float> sine(size_t frames, double frequency) {
    std::vector<float> signal(frames);
    for (size_t n = 0; n < frames; ++n) {
        signal[n] = static_cast<float>(
            0.5 * std::sin(2.0 * std::numbers::pi * frequency * static_cast<double>(n) / 48000.0));
    }
    return signal;
}

}  // namespace

TEST(DspAllocation, CountsAnAllocation) {
    // The probe itself works.
    EXPECT_EQ(allocations_of([] {
                  const int* volatile block = new int(1);  // volatile: not elided
                  delete block;
              }),
              1u);
}

TEST(DspAllocation, SaturatorAllocatesNothingOncePrepared) {
    for (const auto [factor, filter] :
         {std::pair{Oversampler::Factor::Two, Oversampler::Filter::LinearPhase},
          std::pair{Oversampler::Factor::Four, Oversampler::Filter::LinearPhase},
          std::pair{Oversampler::Factor::Two, Oversampler::Filter::LowLatency},
          std::pair{Oversampler::Factor::Four, Oversampler::Filter::LowLatency}}) {
        TestSaturator saturator(factor, filter);
        saturator.prepare(48000.0, 256, 2);
        std::vector<float> left = sine(4096, 440.0);
        std::vector<float> right = sine(4096, 3000.0);
        const uint64_t count = allocations_of([&] {
            // The bypass, the crossfade into the curve, the ramps, switching ADAA, a block
            // longer than max_block, the crossfade out and reset().
            for (size_t start = 0; start + 512 <= left.size(); start += 512) {
                saturator.m_drive_db = start >= 1024 && start < 3072 ? 18.0f : 0.0f;
                saturator.m_asymmetry = start >= 2048 ? 1.0f : 0.0f;
                saturator.m_antialiasing = (start / 512) % 2 == 0 ? 1.0f : 0.0f;
                std::array<float*, 2> channels{left.data() + start, right.data() + start};
                saturator.process(BufferView(channels.data(), 2, 512));
            }
            saturator.reset();
        });
        EXPECT_EQ(count, 0u) << "factor " << static_cast<int>(factor) << ", filter "
                             << static_cast<int>(filter);
    }
}

TEST(DspAllocation, OversamplerAllocatesNothingOncePrepared) {
    for (const Oversampler::Filter filter :
         {Oversampler::Filter::LinearPhase, Oversampler::Filter::LowLatency}) {
        Oversampler oversampler;
        oversampler.prepare(Oversampler::Factor::Four, 1, 256, filter);
        const std::vector<float> input = sine(256, 1000.0);
        std::vector<float> high(256 * 4);
        std::vector<float> output(256);
        const uint64_t count = allocations_of([&] {
            oversampler.up(0, input, high);
            oversampler.down(0, high, output);
            oversampler.reset();
        });
        EXPECT_EQ(count, 0u) << "filter " << static_cast<int>(filter);
    }
}
