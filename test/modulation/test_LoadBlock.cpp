#include <gtest/gtest.h>
#include <tanh/modulation/ModulationMatrix.h>
#include <tanh/modulation/ResolvedTarget.h>
#include <tanh/modulation/SmartHandle.h>
#include <tanh/state/State.h>

#include <cstring>
#include <utility>
#include <vector>

#include "TestHelpers.h"

using namespace thl::modulation;

namespace {

// Per voice: a value held over runs of a few samples (as a source holds it
// between change points), active only in some runs.
class SteppedPolySource : public ModulationSource {
public:
    explicit SteppedPolySource(ModulationScope scope) : ModulationSource(scope, false) {}

    void prepare(double /*sample_rate*/, size_t samples_per_block, uint32_t voice_count) override {
        resize_buffers(samples_per_block, voice_count);
    }

    void process_voice(uint32_t voice, size_t num_samples, size_t offset = 0) override {
        float* out = voice_output(voice);
        for (size_t i = offset; i < offset + num_samples; ++i) {
            const size_t run = (i + voice) / 7;
            out[i] = static_cast<float>((run * 37 + voice * 11) % 100) / 100.0f;
            if (run % 3 != 1) { set_voice_output_active(voice, static_cast<uint32_t>(i)); }
            if ((i + voice) % 7 == 0) {
                record_voice_change_point(voice, static_cast<uint32_t>(i));
            }
        }
    }
};

// Mono: a slow ramp, always active.
class RampSource : public ModulationSource {
public:
    RampSource() : ModulationSource(k_global_scope, false) {}

    void prepare(double /*sample_rate*/, size_t samples_per_block, uint32_t voice_count) override {
        resize_buffers(samples_per_block, voice_count);
    }

    void process(size_t num_samples, size_t offset = 0) override {
        for (size_t i = offset; i < offset + num_samples; ++i) {
            m_output_buffer[i] = static_cast<float>(i / 5) / static_cast<float>(k_block_size);
            set_output_active(static_cast<uint32_t>(i));
        }
        if (num_samples > 0) { record_change_point(static_cast<uint32_t>(offset)); }
    }
};

thl::ParameterDefinition curved_float(ModulationScope scope) {
    return thl::ParameterDefinition::make_float("",
                                                thl::Range::power_law(20.0f, 20000.0f, 0.3f),
                                                440.0f)
        .automatable(false)
        .modulatable(true)
        .modulation_scope(scope);
}

void expect_block_matches_loads(const SmartHandle<float>& handle, uint32_t voice) {
    const std::vector<std::pair<uint32_t, size_t>> runs = {{0, k_block_size},
                                                           {0, 1},
                                                           {13, 50},
                                                           {100, 7},
                                                           {k_block_size - 9, 9}};
    for (const auto& [offset, n] : runs) {
        std::vector<float> block(n);
        handle.load_block(offset, n, voice, block.data());
        for (size_t i = 0; i < n; ++i) {
            const float one = handle.load(static_cast<uint32_t>(offset + i), voice);
            ASSERT_EQ(std::memcmp(&block[i], &one, sizeof(float)), 0)
                << "voice " << voice << " offset " << offset << " sample " << i;
        }
    }
}

}  // namespace

TEST(LoadBlock, MatchesPerSampleLoadsOnAVoiceTarget) {
    thl::State state;
    ModulationMatrix matrix(state);
    const auto voice_scope = matrix.register_scope("voice", 3);
    state.create("freq", curved_float(voice_scope));

    SteppedPolySource replace_source(voice_scope);
    RampSource additive_source;
    matrix.add_source("steps", &replace_source);
    matrix.add_source("ramp", &additive_source);
    auto handle = matrix.get_smart_handle<float>("freq");
    matrix.add_routing({"steps", "freq", 0.8f, 0, DepthMode::Normalized, CombineMode::Replace});
    matrix.add_routing({"ramp", "freq", 0.3f});
    matrix.prepare(k_sample_rate, k_block_size);

    for (int block = 0; block < 3; ++block) {
        matrix.process(k_block_size);
        for (uint32_t voice = 0; voice < 3; ++voice) { expect_block_matches_loads(handle, voice); }
    }
}

TEST(LoadBlock, MatchesPerSampleLoadsOnAMonoTarget) {
    thl::State state;
    ModulationMatrix matrix(state);
    state.create("freq", curved_float(k_global_scope));

    RampSource source;
    matrix.add_source("ramp", &source);
    auto handle = matrix.get_smart_handle<float>("freq");
    matrix.add_routing({"ramp", "freq", 0.5f});
    matrix.prepare(k_sample_rate, k_block_size);

    matrix.process(k_block_size);
    expect_block_matches_loads(handle, 0);
}

TEST(LoadBlock, UnmodulatedTargetGivesItsValue) {
    thl::State state;
    ModulationMatrix matrix(state);
    state.create("freq", curved_float(k_global_scope));
    auto handle = matrix.get_smart_handle<float>("freq");
    matrix.prepare(k_sample_rate, k_block_size);
    matrix.process(k_block_size);
    expect_block_matches_loads(handle, 0);
}

TEST(ChangePointScan, FindsEverySetFlagAtAnySize) {
    for (size_t size : {0U, 1U, 7U, 8U, 9U, 13U, 64U, 67U}) {
        std::vector<uint8_t> flags(size, 0);
        std::vector<uint32_t> expected;
        for (size_t i = 0; i < size; ++i) {
            if (i % 20 == 3 || i % 20 == 4 || i + 1 == size) {
                flags[i] = 1;
                expected.push_back(static_cast<uint32_t>(i));
            }
        }
        std::vector<uint32_t> found;
        found.reserve(size);  // As the matrix reserves its lists.
        detail::collect_set_flags(flags.data(), size, found);
        EXPECT_EQ(found, expected) << "size " << size;
    }
}
