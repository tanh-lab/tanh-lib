#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

#include "TestHelpers.h"

using namespace thl::modulation;

TEST(LFOSource, SineOutputRange) {
    TestLFOSource lfo;
    lfo.m_frequency = 10.0f;
    lfo.m_waveform = LFOWaveform::Sine;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);

    lfo.process(k_block_size);

    const auto& output = lfo.get_output_buffer();
    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_GE(output[i], -1.0f);
        EXPECT_LE(output[i], 1.0f);
    }
}

TEST(LFOSource, TriangleOutputRange) {
    TestLFOSource lfo;
    lfo.m_frequency = 10.0f;
    lfo.m_waveform = LFOWaveform::Triangle;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);

    lfo.process(k_block_size);

    const auto& output = lfo.get_output_buffer();
    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_GE(output[i], -1.0f);
        EXPECT_LE(output[i], 1.0f);
    }
}

TEST(LFOSource, SawOutputRange) {
    TestLFOSource lfo;
    lfo.m_frequency = 10.0f;
    lfo.m_waveform = LFOWaveform::Saw;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);

    lfo.process(k_block_size);

    const auto& output = lfo.get_output_buffer();
    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_GE(output[i], -1.0f);
        EXPECT_LE(output[i], 1.0f);
    }
}

TEST(LFOSource, SquareOutputValues) {
    TestLFOSource lfo;
    lfo.m_frequency = 10.0f;
    lfo.m_waveform = LFOWaveform::Square;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);

    lfo.process(k_block_size);

    const auto& output = lfo.get_output_buffer();
    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_TRUE(output[i] == 1.0f || output[i] == -1.0f);
    }
}

TEST(LFOSource, DecimationReducesChangePoints) {
    TestLFOSource lfo_fast;
    lfo_fast.m_frequency = 10.0f;
    lfo_fast.m_decimation = 1;
    lfo_fast.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo_fast.process(k_block_size);

    TestLFOSource lfo_slow;
    lfo_slow.m_frequency = 10.0f;
    lfo_slow.m_decimation = 16;
    lfo_slow.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo_slow.process(k_block_size);

    EXPECT_GT(lfo_fast.get_change_points().size(), lfo_slow.get_change_points().size());
}

TEST(LFOSource, ProcessSingleMatchesBulk) {
    TestLFOSource lfo_bulk;
    lfo_bulk.m_frequency = 5.0f;
    lfo_bulk.m_waveform = LFOWaveform::Sine;
    lfo_bulk.m_decimation = 1;
    lfo_bulk.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo_bulk.process(k_block_size);

    TestLFOSource lfo_single;
    lfo_single.m_frequency = 5.0f;
    lfo_single.m_waveform = LFOWaveform::Sine;
    lfo_single.m_decimation = 1;
    lfo_single.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);

    for (size_t i = 0; i < k_block_size; ++i) { lfo_single.process(1, i); }

    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_FLOAT_EQ(lfo_bulk.get_output_buffer()[i], lfo_single.get_output_buffer()[i])
            << "Mismatch at sample " << i;
    }
}

TEST(LFOSource, SawDownDescends) {
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::SawDown;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);

    const auto& output = lfo.get_output_buffer();
    // First sample near +1, decreasing over the block (cycle is 1 Hz at 48 kHz
    // → 48k samples per cycle, so within a 512-sample block we descend a
    // small fraction).
    EXPECT_GT(output[0], output[k_block_size - 1]);
    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_GE(output[i], -1.0f);
        EXPECT_LE(output[i], 1.0f);
    }
}

TEST(LFOSource, PulseWidthAffectsDuty) {
    TestLFOSource lfo;
    lfo.m_frequency = 1000.0f;  // ~10 cycles per 512-sample block at 48 kHz.
    lfo.m_waveform = LFOWaveform::Square;
    lfo.m_pulse_width = 0.25f;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    // Run several blocks so the average converges.
    for (int b = 0; b < 16; ++b) { lfo.process(k_block_size); }

    int high = 0;
    int total = 0;
    for (size_t i = 0; i < k_block_size; ++i) {
        if (lfo.get_output_buffer()[i] > 0.0f) { ++high; }
        ++total;
    }
    const float ratio = static_cast<float>(high) / static_cast<float>(total);
    EXPECT_NEAR(ratio, 0.25f, 0.05f);
}

TEST(LFOSource, SampleAndHoldStaysConstantBetweenWraps) {
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;  // ~48000 samples per cycle, way longer than block.
    lfo.m_waveform = LFOWaveform::SampleAndHold;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);

    // Output should be constant across the block (no phase wrap within 512 samples).
    const float first = lfo.get_output_buffer()[0];
    for (size_t i = 1; i < k_block_size; ++i) {
        EXPECT_FLOAT_EQ(lfo.get_output_buffer()[i], first);
    }
    EXPECT_GE(first, -1.0f);
    EXPECT_LE(first, 1.0f);
}

TEST(LFOSource, PhaseOffsetShiftsOutput) {
    TestLFOSource lfo_a;
    lfo_a.m_frequency = 10.0f;
    lfo_a.m_waveform = LFOWaveform::Sine;
    lfo_a.m_phase_offset = 0.0f;
    lfo_a.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo_a.process(k_block_size);

    TestLFOSource lfo_b;
    lfo_b.m_frequency = 10.0f;
    lfo_b.m_waveform = LFOWaveform::Sine;
    lfo_b.m_phase_offset = 0.25f;  // 90° → cosine.
    lfo_b.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo_b.process(k_block_size);

    // Sine at phase 0 = 0, sine at phase 0.25 = +1.
    EXPECT_NEAR(lfo_a.get_output_buffer()[0], 0.0f, 0.01f);
    EXPECT_NEAR(lfo_b.get_output_buffer()[0], 1.0f, 0.01f);
}

TEST(LFOSource, BiasShiftsDC) {
    TestLFOSource lfo;
    lfo.m_frequency = 200.0f;  // Many cycles per block — mean approaches 0.
    lfo.m_waveform = LFOWaveform::Sine;
    lfo.m_bias = 0.3f;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);

    float sum = 0.0f;
    for (size_t i = 0; i < k_block_size; ++i) { sum += lfo.get_output_buffer()[i]; }
    const float mean = sum / static_cast<float>(k_block_size);
    EXPECT_NEAR(mean, 0.3f, 0.05f);
}

TEST(LFOSource, DepthScalesOutput) {
    TestLFOSource lfo;
    lfo.m_frequency = 10.0f;
    lfo.m_waveform = LFOWaveform::Saw;
    lfo.m_depth = 0.0f;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);

    for (size_t i = 0; i < k_block_size; ++i) { EXPECT_FLOAT_EQ(lfo.get_output_buffer()[i], 0.0f); }
}

TEST(LFOSource, UnipolarMapsZeroToOne) {
    TestLFOSource lfo;
    lfo.m_frequency = 10.0f;
    lfo.m_waveform = LFOWaveform::Sine;
    lfo.m_polarity = LFOPolarity::Unipolar;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);

    for (size_t i = 0; i < k_block_size; ++i) {
        EXPECT_GE(lfo.get_output_buffer()[i], 0.0f);
        EXPECT_LE(lfo.get_output_buffer()[i], 1.0f);
    }
}

TEST(LFOSource, FadeInRampsLinearly) {
    TestLFOSource lfo;
    lfo.m_frequency = 200.0f;  // Hold output near peak quickly via square.
    lfo.m_waveform = LFOWaveform::Square;
    lfo.m_fade_in = 0.01f;  // 10 ms, ~480 samples at 48 kHz.
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.reset_fade_in();
    lfo.process(k_block_size);

    // First sample should be near zero (fade just starting).
    EXPECT_NEAR(std::abs(lfo.get_output_buffer()[0]), 0.0f, 0.05f);
    // Last sample of block should have grown (block is roughly the fade-in length).
    EXPECT_GT(std::abs(lfo.get_output_buffer()[k_block_size - 1]),
              std::abs(lfo.get_output_buffer()[0]));
}

TEST(LFOSource, FadeInCompletes) {
    TestLFOSource lfo;
    lfo.m_frequency = 200.0f;
    lfo.m_waveform = LFOWaveform::Square;
    lfo.m_fade_in = 0.001f;  // 1 ms, finishes well within a block.
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.reset_fade_in();
    lfo.process(k_block_size);

    EXPECT_FLOAT_EQ(lfo.current_fade_in(), 1.0f);
}

namespace {
/// One second of output (one cycle at 1 Hz).
std::vector<float> run_one_second(TestLFOSource& lfo) {
    std::vector<float> out;
    while (out.size() < static_cast<size_t>(k_sample_rate)) {
        lfo.process(k_block_size);
        const auto& b = lfo.get_output_buffer();
        out.insert(out.end(), b.begin(), b.begin() + k_block_size);
    }
    return out;
}
}  // namespace

TEST(LFOSource, SmoothRoundsSquareEdgesAndKeepsItsPeaksAndTiming) {
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::Square;
    lfo.m_smooth = 0.5f;  // a quarter-cycle window
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    const auto out = run_one_second(lfo);
    const auto n = out.size();
    // Full swing away from the edges, centred on the edge (no delay), and the
    // edge itself is a ramp, not a jump.
    EXPECT_NEAR(out[n / 4], 1.0f, 1e-3f);
    EXPECT_NEAR(out[3 * n / 4], -1.0f, 1e-3f);
    EXPECT_NEAR(out[n / 2], 0.0f, 0.1f);
    float biggest_step = 0.0f;
    for (size_t i = 1; i < n; ++i) {
        biggest_step = std::max(biggest_step, std::abs(out[i] - out[i - 1]));
    }
    EXPECT_LT(biggest_step, 0.2f);
}

TEST(LFOSource, SmoothKeepsASineAtFullSwingWithoutDelay) {
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::Sine;
    lfo.m_smooth = 1.0f;  // the widest window
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    const auto out = run_one_second(lfo);
    const auto n = out.size();
    EXPECT_NEAR(out[n / 4], 1.0f, 0.02f);
    EXPECT_NEAR(out[3 * n / 4], -1.0f, 0.02f);
    EXPECT_NEAR(out[n / 2], 0.0f, 0.02f);
}

TEST(LFOSource, StepsGlideSlewsTowardEachStep) {
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::Steps;
    lfo.m_table = {-1.0f, 1.0f};
    lfo.m_smooth = 0.5f;  // ~0.5 s glide
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    const auto out = run_one_second(lfo);
    // Half a second into the first step it is still gliding up from 0.
    EXPECT_LT(out[out.size() / 2 - 1], 0.0f);
    EXPECT_GT(out[out.size() / 2 - 1], -1.0f);
}

TEST(LFOSource, CurrentPhaseAdvances) {
    TestLFOSource lfo;
    lfo.m_frequency = 100.0f;  // ~480 samples per cycle.
    lfo.m_waveform = LFOWaveform::Sine;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);

    EXPECT_FLOAT_EQ(lfo.current_phase(), 0.0f);
    lfo.process(k_block_size);
    EXPECT_GT(lfo.current_phase(), 0.0f);
}

namespace {
/// Exposes set_phase() (protected: for sources that follow a timeline).
class PhaseLockedLFOSource : public TestLFOSource {
public:
    using LFOSourceImpl::restart_cycle;
    using LFOSourceImpl::set_phase;
};
}  // namespace

TEST(LFOSource, SetPhaseAfterAnEarlyWrapLatchesOnce) {
    // process() ran a hair ahead of the timeline and wrapped (new S&H value) just before
    // the next snap, which still lands at the end of the old cycle: no second value.
    PhaseLockedLFOSource lfo;
    lfo.m_frequency = 480.0f;  // 100 samples per cycle
    lfo.m_waveform = LFOWaveform::SampleAndHold;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.set_phase(0.985);
    lfo.process(4);  // wraps into cycle 1
    const float latched = lfo.get_output_buffer()[3];
    lfo.set_phase(0.9999);  // the timeline is still just inside cycle 0
    lfo.process(8);
    for (size_t i = 0; i < 8; ++i) { EXPECT_FLOAT_EQ(lfo.get_output_buffer()[i], latched); }
}

TEST(LFOSource, SetPhaseIntoALaterCycleLatches) {
    PhaseLockedLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::SampleAndHold;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.set_phase(0.2);
    lfo.process(4);
    const float before = lfo.get_output_buffer()[3];
    lfo.set_phase(7.5);  // a jump several cycles ahead
    lfo.process(4);
    EXPECT_NE(lfo.get_output_buffer()[0], before);
}

TEST(LFOSource, StepsHoldsOneTableEntryPerStep) {
    // 4 steps at 1 Hz: each quarter of the cycle outputs its entry.
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::Steps;
    lfo.m_table = {-1.0f, -0.25f, 0.5f, 1.0f};
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    const auto quarter = static_cast<size_t>(k_sample_rate / 4.0);
    std::vector<float> out;
    while (out.size() < static_cast<size_t>(k_sample_rate)) {
        lfo.process(k_block_size);
        const auto& b = lfo.get_output_buffer();
        out.insert(out.end(), b.begin(), b.begin() + k_block_size);
    }
    for (size_t step = 0; step < 4; ++step) {
        const size_t mid = step * quarter + quarter / 2;
        EXPECT_FLOAT_EQ(out[mid], lfo.m_table[step]) << "step " << step;
    }
}

TEST(LFOSource, TableInterpolatesAndWrapsToTheFirstEntry) {
    // Two entries: the first half ramps -1 -> 1, the second 1 -> -1 (wrap).
    TestLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::Table;
    lfo.m_table = {-1.0f, 1.0f};
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    std::vector<float> out;
    while (out.size() < static_cast<size_t>(k_sample_rate)) {
        lfo.process(k_block_size);
        const auto& b = lfo.get_output_buffer();
        out.insert(out.end(), b.begin(), b.begin() + k_block_size);
    }
    const auto n = static_cast<size_t>(k_sample_rate);
    // Tolerance covers the float phase accumulating over a second.
    EXPECT_NEAR(out[n / 4], 0.0f, 5e-3f);      // halfway up
    EXPECT_NEAR(out[n / 2], 1.0f, 5e-3f);      // second entry
    EXPECT_NEAR(out[3 * n / 4], 0.0f, 5e-3f);  // halfway back down
}

TEST(LFOSource, EmptyTableOutputsZero) {
    TestLFOSource lfo;
    lfo.m_frequency = 5.0f;
    lfo.m_waveform = LFOWaveform::Steps;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);
    for (size_t i = 0; i < k_block_size; ++i) { EXPECT_EQ(lfo.get_output_buffer()[i], 0.0f); }
}

TEST(LFOSource, NoiseIsContinuousAndInRange) {
    // Smooth random: within range, no jumps bigger than the ease allows,
    // and it actually moves.
    TestLFOSource lfo;
    lfo.m_frequency = 20.0f;
    lfo.m_waveform = LFOWaveform::Noise;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    float prev = 0.0f;
    float lo = 1.0f;
    float hi = -1.0f;
    bool first = true;
    for (int block = 0; block < 200; ++block) {
        lfo.process(k_block_size);
        const auto& b = lfo.get_output_buffer();
        for (size_t i = 0; i < k_block_size; ++i) {
            ASSERT_GE(b[i], -1.0f);
            ASSERT_LE(b[i], 1.0f);
            if (!first) { ASSERT_LT(std::abs(b[i] - prev), 0.01f) << "block " << block; }
            prev = b[i];
            first = false;
            lo = std::min(lo, b[i]);
            hi = std::max(hi, b[i]);
        }
    }
    EXPECT_GT(hi - lo, 0.5f);
}

TEST(LFOSource, SetPhaseJumpsTheCycle) {
    // A saw set to phase 0.75 reads 0.5 on the next sample.
    PhaseLockedLFOSource lfo;
    lfo.m_frequency = 1.0f;
    lfo.m_waveform = LFOWaveform::Saw;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);
    lfo.set_phase(0.75);
    lfo.process(k_block_size);
    EXPECT_NEAR(lfo.get_output_buffer()[0], 0.5f, 1e-4f);
}

TEST(LFOSource, RestartCycleDrawsANewSampleAndHoldValue) {
    PhaseLockedLFOSource lfo;
    lfo.m_frequency = 0.1f;  // no natural wrap within the test
    lfo.m_waveform = LFOWaveform::SampleAndHold;
    lfo.prepare(k_sample_rate, k_block_size, /*voice_count=*/1);
    lfo.process(k_block_size);
    const float before = lfo.get_output_buffer()[0];
    lfo.restart_cycle(0.0);
    lfo.process(k_block_size);
    EXPECT_NE(lfo.get_output_buffer()[0], before);
    // A small resync (not a restart) keeps the held value.
    const float held = lfo.get_output_buffer()[0];
    lfo.set_phase(0.001);
    lfo.process(k_block_size);
    EXPECT_EQ(lfo.get_output_buffer()[0], held);
}
