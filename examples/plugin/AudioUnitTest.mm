// SPDX-License-Identifier: Apache-2.0
#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#include <tanh/clap/Adapter.h>
#include <tanh/core/AbiNamespace.h>
#include <tanh/plugin/Processor.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <stdexcept>
#import "auv3_audiounit.h"

namespace {
using namespace thl::plugin;
void check(bool ok, const char* message) {
    if (!ok) { throw std::runtime_error(message); }
}
struct Probe final : Processor {
    Host* m_host = nullptr;
    int m_resets = 0, m_callbacks = 0, m_releases = 0;
    uint32_t m_latency = 0;
    void connect(Host& host) override { m_host = &host; }
    bool prepare(double, uint32_t) override { return true; }
    void reset() noexcept override { ++m_resets; }
    void release() noexcept override { ++m_releases; }
    void main_thread() override {
        ++m_callbacks;
        m_latency = 64;
        m_host->request_restart();
        m_host->mark_state_dirty();
    }
    uint32_t latency() const noexcept override { return m_latency; }
    uint32_t tail_samples() const noexcept override { return 24000; }
    void process(float* const*,
                 float* const* output,
                 uint32_t offset,
                 uint32_t frames,
                 const Transport&) noexcept override {
        for (int ch = 0; ch < 2; ++ch) { std::fill_n(output[ch] + offset, frames, 0.f); }
        m_host->request_callback();
    }
};
Probe* probe = nullptr;
}  // namespace
namespace thl::inline THL_ABI_NAMESPACE::plugin {
const Definition& definition() noexcept {
    static const Definition k_product{.m_id = "org.tanhlab.audio-unit-test",
                                      .m_name = "Probe",
                                      .m_vendor = "tanh",
                                      .m_version = "1",
                                      .m_create = []() -> std::unique_ptr<Processor> {
                                          auto result = std::make_unique<Probe>();
                                          probe = result.get();
                                          return result;
                                      }};
    return k_product;
}
}  // namespace thl::inline THL_ABI_NAMESPACE::plugin

int main() try {
    @autoreleasepool {
        NSError* error = nil;
        const AudioComponentDescription desc{.componentType = kAudioUnitType_Effect,
                                             .componentSubType = 'Tgn1',
                                             .componentManufacturer = 'Tanh'};
        auto* const unit =
            [[ClapAUv3AudioUnit alloc] initWithComponentDescription:desc
                                                            options:0
                                                              error:&error
                                                           clapName:@"Probe"
                                                             clapId:@"org.tanhlab.audio-unit-test"
                                                          clapIndex:0];
        check(unit && probe, "create AU");
        check([unit allocateRenderResourcesAndReturnError:&error], "allocate AU");
        const auto rate = unit.outputBusses[0].format.sampleRate;
        check(rate > 0 && std::abs(unit.tailTime * rate - 24000) < 0.01, "tail samples to seconds");
        AudioTimeStamp time{};
        time.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitRenderActionFlags flags = 0;
        auto* const buffer = [[AVAudioPCMBuffer alloc] initWithPCMFormat:unit.outputBusses[0].format
                                                           frameCapacity:32];
        buffer.frameLength = 32;
        const auto render = unit.internalRenderBlock;
        check(render(&flags, &time, 32, 0, buffer.mutableAudioBufferList, nullptr, nil) == noErr,
              "render");
        NSDate* const limit = [NSDate dateWithTimeIntervalSinceNow:2];
        while (!probe->m_callbacks && limit.timeIntervalSinceNow > 0) {
            [[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
        }
        check(probe->m_callbacks == 1 && std::abs(unit.latency * rate - 64) < 0.01,
              "callback and latency while active");
        const auto before = probe->m_resets;
        [unit reset];
        check(render(&flags, &time, 32, 0, buffer.mutableAudioBufferList, nullptr, nil) == noErr &&
                  probe->m_resets == before + 1,
              "AU reset");
        [unit deallocateRenderResources];
        check(probe->m_releases == 1, "deallocate AU");
    }
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
