#include <gtest/gtest.h>
#include <tanh/core/History.h>
#include <tanh/modulation/MotionLane.h>
#include <tanh/modulation/MotionRecorder.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "MotionRecorderTestHelpers.h"

using namespace thl::modulation;
using motion_test::Rig;
using thl::History;

namespace {

// 120 bpm, 4/4: one beat = 24000 samples, one bar = 96000, 100 points per beat.
constexpr uint64_t k_beat = 24000;
constexpr uint64_t k_bar = 4 * k_beat;

// A playing rig at beat 0.
Rig& start(Rig& r) {
    r.play_at(0);
    r.step();
    return r;
}

// A one-bar take drawn at @p x, ended and handed over but not published yet.
void draw_take(Rig& r, float x) {
    ASSERT_TRUE(r.m_rec.record(LoopLength::bars(1)));
    r.m_pad.touch(1, x, x);
    r.run_until(r.now() + k_bar + k_beat);
    r.m_pad.release(1);
    r.step();
    ASSERT_TRUE(r.m_rec.disarm());  // a bars take records until disarm
    r.step();
}

std::vector<float> loaded_x(double beats) {
    return motion_test::beats_lane(beats, 100).m_channels[0];
}

}  // namespace

// Without a history nothing is kept, and a history the recorder is not attached to has no
// effect on it.
TEST(MotionRecorderHistory, WithoutAHistoryNothingCanBeUndone) {
    Rig r(256, 120.0);
    start(r);
    EXPECT_EQ(r.m_rec.history(), nullptr);
    History unrelated;
    r.m_rec.load_lane(motion_test::beats_lane(4.0, 100));
    draw_take(r, 0.3f);
    EXPECT_TRUE(r.m_rec.service());
    const MotionLane take = r.m_rec.lane();
    EXPECT_FALSE(unrelated.undo());
    EXPECT_FALSE(unrelated.redo());
    unrelated.mark_clean();
    EXPECT_EQ(unrelated.num_steps(), 0u);
    EXPECT_EQ(r.m_rec.lane().m_take_id, take.m_take_id);
    r.m_rec.clear();
    EXPECT_FALSE(unrelated.undo());
    EXPECT_TRUE(r.m_rec.lane().empty());
}

TEST(MotionRecorderHistory, SeveralLevelsOverATakeALoadAndAClear) {
    History history;
    Rig r(256, 120.0);
    r.m_rec.set_history(&history);
    EXPECT_EQ(r.m_rec.history(), &history);
    start(r);
    r.m_rec.load_lane(motion_test::beats_lane(4.0, 100));
    draw_take(r, 0.3f);
    EXPECT_TRUE(r.m_rec.service());
    const MotionLane take = r.m_rec.lane();
    r.m_rec.load_lane(motion_test::beats_lane(8.0, 100));
    r.m_rec.clear();
    EXPECT_EQ(history.num_steps(), 4u);

    EXPECT_EQ(history.undo_name(), "Clear motion");
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], loaded_x(8.0));
    EXPECT_EQ(history.undo_name(), "Load motion");
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], take.m_channels[0]);
    EXPECT_EQ(history.undo_name(), "Motion take");
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], loaded_x(4.0));
    ASSERT_TRUE(history.undo());
    EXPECT_TRUE(r.m_rec.lane().empty());
    EXPECT_FALSE(history.can_undo());

    ASSERT_TRUE(history.redo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], loaded_x(4.0));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], take.m_channels[0]);
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], loaded_x(8.0));
    // The restored lane is the newest and plays.
    r.step();
    EXPECT_EQ(r.m_rec.snapshot().m_take_id, r.m_rec.lane().m_take_id);
    ASSERT_TRUE(history.redo());
    EXPECT_TRUE(r.m_rec.lane().empty());
    EXPECT_FALSE(history.can_redo());
}

// The flush before a redo publishes a finished take: a new step, so the redo side is gone.
TEST(MotionRecorderHistory, RedoAfterAFlushThatPublishedATakeFails) {
    History history;
    Rig r(256, 120.0);
    r.m_rec.set_history(&history);
    start(r);
    r.m_rec.load_lane(motion_test::beats_lane(4.0, 100));
    draw_take(r, 0.3f);
    ASSERT_TRUE(history.undo());  // the take is published first, then undone
    EXPECT_EQ(r.m_rec.lane().m_channels[0], loaded_x(4.0));
    ASSERT_TRUE(history.can_redo());
    draw_take(r, 0.6f);
    EXPECT_FALSE(history.redo());
    EXPECT_FALSE(history.can_redo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0][200], 0.6f);
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(r.m_rec.lane().m_channels[0], loaded_x(4.0));
}

TEST(MotionRecorderHistory, DetachingRemovesTheEntries) {
    History history;
    History other;
    MotionRecorder a(2);
    MotionRecorder b(2);
    a.set_history(&history);
    b.set_history(&history);
    a.load_lane(motion_test::beats_lane(4.0, 100));
    b.load_lane(motion_test::beats_lane(8.0, 100));
    a.clear();
    EXPECT_EQ(history.num_steps(), 3u);

    a.set_history(nullptr);  // a's two steps go, b's stays
    EXPECT_EQ(a.history(), nullptr);
    EXPECT_EQ(history.num_steps(), 1u);
    ASSERT_TRUE(history.undo());
    EXPECT_TRUE(b.lane().empty());
    EXPECT_TRUE(a.lane().empty());  // untouched
    EXPECT_FALSE(history.can_undo());
    ASSERT_TRUE(history.redo());

    // Another history: b's entries leave the first one, new ones go to the other.
    b.set_history(&other);
    EXPECT_EQ(history.num_steps(), 0u);
    EXPECT_FALSE(history.undo());
    EXPECT_EQ(b.lane().m_channels[0], loaded_x(8.0));
    b.clear();
    EXPECT_EQ(other.num_steps(), 1u);
    ASSERT_TRUE(other.undo());
    EXPECT_EQ(b.lane().m_channels[0], loaded_x(8.0));
    b.set_history(nullptr);
    EXPECT_EQ(other.num_steps(), 0u);
}

TEST(MotionRecorderHistory, DestroyingARecorderRemovesItsEntries) {
    History history;
    MotionRecorder kept(2);
    kept.set_history(&history);
    auto gone = std::make_unique<MotionRecorder>(2);
    gone->set_history(&history);
    kept.load_lane(motion_test::beats_lane(4.0, 100));
    gone->load_lane(motion_test::beats_lane(8.0, 100));
    gone->clear();
    EXPECT_EQ(history.num_steps(), 3u);
    gone.reset();
    EXPECT_EQ(history.num_steps(), 1u);
    ASSERT_TRUE(history.undo());  // flushes the remaining recorder only
    EXPECT_TRUE(kept.lane().empty());
    EXPECT_FALSE(history.undo());
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(kept.lane().m_channels[0], loaded_x(4.0));
}

// A session restore runs inside History::Suspend: no step; the lane is loaded.
TEST(MotionRecorderHistory, SuspendedLoadLeavesNoStep) {
    History history;
    MotionRecorder rec(2);
    rec.set_history(&history);
    {
        const History::Suspend suspend(history);
        EXPECT_GT(rec.load_lane(motion_test::beats_lane(4.0, 100)), 0u);
    }
    EXPECT_EQ(rec.lane().m_channels[0], loaded_x(4.0));
    EXPECT_EQ(history.num_steps(), 0u);
    rec.clear();
    EXPECT_GT(rec.clear(), 0u);  // an empty lane replacing an empty lane: no step
    EXPECT_EQ(history.num_steps(), 1u);
}

// Smoothing and loop end republish what plays but are not lane changes.
TEST(MotionRecorderHistory, SmoothingAndLoopEndAreNotSteps) {
    History history;
    MotionRecorder rec(2);
    rec.set_history(&history);
    rec.load_lane(motion_test::beats_lane(4.0, 100));
    rec.set_smoothing(0.5f);
    rec.set_loop_end(LoopEnd::Jump);
    EXPECT_EQ(history.num_steps(), 1u);
}
