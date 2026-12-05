#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "tanh/core/History.h"
#include "tanh/state/State.h"
#include "tanh/state/StateHistory.h"

using namespace thl;
using namespace std::chrono_literals;

namespace {

ParameterDefinition float_def(std::string name,
                              float value,
                              Persistence persistence = Persistence::Preset) {
    auto def = ParameterDefinition::make_float(std::move(name), Range::linear(0.0f, 1.0f), value);
    def.persistence(persistence);
    return def;
}

ParameterDefinition int_def(std::string name, int value) {
    return ParameterDefinition::make_int(std::move(name), Range::discrete(0, 10), value);
}

/// A clock the test moves by hand.
struct FakeClock {
    std::chrono::steady_clock::time_point m_now{};
    StateHistory::Clock fn() {
        return [this] { return m_now; };
    }
};

/// Counts notifications per key.
class KeyCounter : public ParameterListener {
public:
    void on_parameter_changed(const Parameter& param) override {
        ++m_counts[std::string(param.key())];
        ++m_total;
    }
    void reset() {
        m_counts.clear();
        m_total = 0;
    }
    std::map<std::string, int> m_counts;
    int m_total = 0;
};

}  // namespace

// ── Lone writes ──────────────────────────────────────────────────────────────

TEST(StateHistory, LoneWriteIsOneStepNamedAfterParameter) {
    State state;
    History history;
    state.create("filter.cutoff", float_def("Cutoff", 0.5f));
    StateHistory recorder(state, history);

    state.set("filter.cutoff", 0.75f);
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Cutoff", history.undo_name());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("filter.cutoff"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.75f, state.get<float>("filter.cutoff"));
}

TEST(StateHistory, UnnamedParameterStepIsNamedAfterKey) {
    State state;
    History history;
    state.create("a.b", 1.0);
    StateHistory recorder(state, history);

    state.set("a.b", 2.0);
    EXPECT_EQ("a.b", history.undo_name());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(1.0, state.get<double>("a.b"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(2.0, state.get<double>("a.b"));
}

TEST(StateHistory, WriteOfTheSameValueLeavesNoStep) {
    State state;
    History history;
    state.create("x", 0.25);
    StateHistory recorder(state, history);

    state.set("x", 0.25);
    EXPECT_EQ(0u, history.num_steps());
}

TEST(StateHistory, SameKeyMergesInsideTheSlidingWindow) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);
    FakeClock clock;
    recorder.set_clock(clock.fn());

    state.set("x", 1.0);
    clock.m_now += 300ms;
    state.set("x", 2.0);
    clock.m_now += 400ms;  // 700 ms after the first write, 400 after the previous
    state.set("x", 3.0);
    EXPECT_EQ(1u, history.num_steps());

    clock.m_now += 501ms;
    state.set("x", 4.0);
    EXPECT_EQ(2u, history.num_steps());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(3.0, state.get<double>("x"));
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(3.0, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(4.0, state.get<double>("x"));
}

TEST(StateHistory, MergedWritesBackOnTheStartValueLeaveNoStep) {
    State state;
    History history;
    state.create("on", false);
    StateHistory recorder(state, history);
    FakeClock clock;
    recorder.set_clock(clock.fn());

    state.set("on", true);
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_FALSE(history.is_clean());
    clock.m_now += 100ms;
    state.set("on", false);
    EXPECT_EQ(0u, history.num_steps());
    EXPECT_FALSE(history.can_undo());
    EXPECT_TRUE(history.is_clean());
}

TEST(StateHistory, MergeWindowZeroNeverMerges) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);
    FakeClock clock;
    recorder.set_clock(clock.fn());
    recorder.set_merge_window(0ms);

    state.set("x", 1.0);
    state.set("x", 2.0);
    EXPECT_EQ(2u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(1.0, state.get<double>("x"));
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("x"));
}

TEST(StateHistory, DifferentKeysDoNotMerge) {
    State state;
    History history;
    state.create("x", 0.0);
    state.create("y", 0.0);
    StateHistory recorder(state, history);
    FakeClock clock;
    recorder.set_clock(clock.fn());

    state.set("x", 1.0);
    state.set("y", 1.0);
    EXPECT_EQ(2u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(1.0, state.get<double>("x"));
    EXPECT_EQ(0.0, state.get<double>("y"));
}

TEST(StateHistory, NoMergeAfterUndo) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);
    FakeClock clock;
    recorder.set_clock(clock.fn());

    state.set("x", 1.0);
    state.set("x", 2.0);
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("x"));
    state.set("x", 5.0);
    state.set("x", 6.0);  // merges into the step of 5, not the undone one
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(6.0, state.get<double>("x"));
}

// ── Gestures ─────────────────────────────────────────────────────────────────

TEST(StateHistory, GestureIsOneStep) {
    State state;
    History history;
    state.create("vol", float_def("Volume", 0.5f));
    StateHistory recorder(state, history);

    state.set_gesture("vol", true);
    state.set("vol", 0.6f);
    state.set("vol", 0.7f);
    state.set("vol", 0.8f);
    EXPECT_EQ(0u, history.num_steps());
    state.set_gesture("vol", false);
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Volume", history.undo_name());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("vol"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.8f, state.get<float>("vol"));
}

TEST(StateHistory, XyGestureOnTwoKeysWithInterleavedWritesIsOneStep) {
    State state;
    History history;
    state.create("pad.x", float_def("Pad X", 0.1f));
    state.create("pad.y", float_def("Pad Y", 0.2f));
    StateHistory recorder(state, history);

    state.set_gesture("pad.x", true);
    state.set_gesture("pad.y", true);
    state.set("pad.x", 0.3f);
    state.set("pad.y", 0.4f);
    state.set("pad.x", 0.5f);
    state.set("pad.y", 0.6f);
    state.set_gesture("pad.x", false);
    EXPECT_EQ(0u, history.num_steps());  // pad.y is still held
    state.set("pad.y", 0.7f);
    state.set_gesture("pad.y", false);
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Pad X", history.undo_name());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.1f, state.get<float>("pad.x"));
    EXPECT_EQ(0.2f, state.get<float>("pad.y"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.5f, state.get<float>("pad.x"));
    EXPECT_EQ(0.7f, state.get<float>("pad.y"));
}

TEST(StateHistory, GestureBackOnItsStartValueLeavesNoStep) {
    State state;
    History history;
    state.create("vol", float_def("Volume", 0.5f));
    state.create("pan", float_def("Pan", 0.5f));
    StateHistory recorder(state, history);

    state.set_gesture("vol", true);
    state.set("vol", 0.9f);
    state.set("vol", 0.5f);
    state.set_gesture("vol", false);
    EXPECT_EQ(0u, history.num_steps());

    // Two keys, one back on its start: only the other is in the step.
    state.set_gesture("vol", true);
    state.set("vol", 0.9f);
    state.set("pan", 0.1f);
    state.set("vol", 0.5f);
    state.set_gesture("vol", false);
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Pan", history.undo_name());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("pan"));
    EXPECT_EQ(0.5f, state.get<float>("vol"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.1f, state.get<float>("pan"));
    EXPECT_EQ(0.5f, state.get<float>("vol"));
}

TEST(StateHistory, GestureStartTwiceIsOneGesture) {
    State state;
    History history;
    state.create("vol", float_def("Volume", 0.5f));
    StateHistory recorder(state, history);

    state.set_gesture("vol", true);
    state.set("vol", 0.6f);
    state.set_gesture("vol", true);  // repeated start: the before stays 0.5
    state.set("vol", 0.7f);
    state.set_gesture("vol", false);
    EXPECT_EQ(1u, history.num_steps());
    state.set_gesture("vol", false);  // an end without a start
    EXPECT_EQ(1u, history.num_steps());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("vol"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.7f, state.get<float>("vol"));
}

TEST(StateHistory, GestureReadsTheStateAtStartAndEnd) {
    State state;
    History history;
    state.create("vol", float_def("Volume", 0.5f));
    StateHistory recorder(state, history);
    auto handle = state.get_handle<float>("vol");

    handle.store(0.4f);  // silent: the kept value stays 0.5
    state.set_gesture("vol", true);
    handle.store(0.9f);  // a gesture whose write never notifies
    state.set_gesture("vol", false);
    EXPECT_EQ(1u, history.num_steps());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.4f, state.get<float>("vol"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.9f, state.get<float>("vol"));
}

TEST(StateHistory, UndoWhileAGestureIsOpenClosesItAndUndoesIt) {
    State state;
    History history;
    state.create("vol", float_def("Volume", 0.5f));
    StateHistory recorder(state, history);

    state.set_gesture("vol", true);
    state.set("vol", 0.8f);
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("vol"));
    EXPECT_EQ(1u, history.num_steps());

    state.set_gesture("vol", false);  // late end: ignored
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_TRUE(history.can_redo());

    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.8f, state.get<float>("vol"));
}

// ── History steps ────────────────────────────────────────────────────────────

TEST(StateHistory, NestedStepsAreOneStep) {
    State state;
    History history;
    state.create("a", 0.0);
    state.create("b", 0);
    StateHistory recorder(state, history);

    {
        History::Scope outer(history, "Outer");
        state.set("a", 1.0);
        {
            History::Scope inner(history, "Inner");
            state.set("b", 2);
            state.set("a", 3.0);
        }
        EXPECT_EQ(0u, history.num_steps());
    }
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Outer", history.undo_name());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("a"));
    EXPECT_EQ(0, state.get<int>("b"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(3.0, state.get<double>("a"));
    EXPECT_EQ(2, state.get<int>("b"));
}

TEST(StateHistory, RandomizeInsideAScopeIsUndoneAtOnceAndANestedGroupHearsEveryKey) {
    constexpr int k_count = 16;
    State state;
    History history;
    std::vector<std::string> keys;
    for (int i = 0; i < k_count; ++i) {
        keys.push_back("synth.osc.p" + std::to_string(i));
        state.create(keys.back(), float_def("P" + std::to_string(i), 0.0f));
    }
    StateHistory recorder(state, history);
    KeyCounter group_listener;
    state.get_group("synth")->get_group("osc")->add_listener(&group_listener);

    {
        History::Scope scope(history, "Randomize");
        for (int i = 0; i < k_count; ++i) { state.set(keys[i], static_cast<float>(i + 1) / 32.0f); }
    }
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Randomize", history.undo_name());

    group_listener.reset();
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(k_count, group_listener.m_total);
    for (int i = 0; i < k_count; ++i) {
        EXPECT_EQ(0.0f, state.get<float>(keys[i]));
        EXPECT_EQ(1, group_listener.m_counts[keys[i]]) << keys[i];
    }

    group_listener.reset();
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(k_count, group_listener.m_total);
    for (int i = 0; i < k_count; ++i) {
        EXPECT_EQ(static_cast<float>(i + 1) / 32.0f, state.get<float>(keys[i]));
        EXPECT_EQ(1, group_listener.m_counts[keys[i]]) << keys[i];
    }
    state.get_group("synth")->get_group("osc")->remove_listener(&group_listener);
}

TEST(StateHistory, FunctionEntryMixedWithParameterSteps) {
    State state;
    History history;
    state.create("a", 0.0);
    state.create("b", 0.0);
    StateHistory recorder(state, history);
    std::vector<std::string> log;
    double a_seen = -1.0;

    state.set("a", 1.0);
    history.push(
        "Function",
        [&] { log.emplace_back("undo fn"); },
        [&] { log.emplace_back("redo fn"); });
    state.set("b", 1.0);
    EXPECT_EQ(3u, history.num_steps());
    EXPECT_EQ("b", history.undo_name());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("b"));
    EXPECT_EQ("Function", history.undo_name());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(std::vector<std::string>{"undo fn"}, log);
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("a"));
    for (int i = 0; i < 3; ++i) { ASSERT_TRUE(history.redo()); }
    EXPECT_EQ(1.0, state.get<double>("a"));
    EXPECT_EQ(1.0, state.get<double>("b"));
    EXPECT_EQ((std::vector<std::string>{"undo fn", "redo fn"}), log);

    // Inside a step the parameters are one entry, placed where the step closes: after the
    // function entry, so undo reverts them first.
    history.clear();
    {
        History::Scope scope(history, "Mixed");
        state.set("a", 2.0);
        history.push("Function", [&] { a_seen = state.get<double>("a"); }, [] {});
        state.set("b", 2.0);
    }
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(1.0, a_seen);
    EXPECT_EQ(1.0, state.get<double>("a"));
    EXPECT_EQ(1.0, state.get<double>("b"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(2.0, state.get<double>("a"));
    EXPECT_EQ(2.0, state.get<double>("b"));
}

// ── What is not recorded ─────────────────────────────────────────────────────

TEST(StateHistory, SessionParameterLeavesNoStep) {
    State state;
    History history;
    state.create("ui.zoom", float_def("Zoom", 0.5f, Persistence::Session));
    state.create("vol", float_def("Volume", 0.5f));
    StateHistory recorder(state, history);

    state.set("ui.zoom", 0.9f);
    EXPECT_EQ(0u, history.num_steps());

    {
        History::Scope scope(history, "Both");
        state.set("ui.zoom", 0.1f);
        state.set("vol", 0.1f);
    }
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("vol"));
    EXPECT_EQ(0.1f, state.get<float>("ui.zoom"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.1f, state.get<float>("vol"));
    EXPECT_EQ(0.1f, state.get<float>("ui.zoom"));
}

TEST(StateHistory, SuspendedWriteLeavesNoStepAndIsTheNextBefore) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);

    {
        History::Suspend suspend(history);
        state.set("x", 0.2);
    }
    EXPECT_EQ(0u, history.num_steps());

    state.set("x", 0.3);
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.2, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.3, state.get<double>("x"));
}

TEST(StateHistory, WriteFromAnotherThreadLeavesNoStepAndIsTheNextBefore) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);

    std::thread writer([&] { state.set("x", 0.2); });
    writer.join();
    EXPECT_EQ(0u, history.num_steps());
    EXPECT_EQ(0.2, state.get<double>("x"));

    state.set("x", 0.3);
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.2, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.3, state.get<double>("x"));
}

TEST(StateHistory, OwnUndoIsNotRecorded) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);

    state.set("x", 1.0);
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_TRUE(history.can_redo());
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_FALSE(history.can_redo());
    EXPECT_EQ(1.0, state.get<double>("x"));
}

TEST(StateHistory, DerivedWriteOfAListenerDuringUndoIsNotRecorded) {
    State state;
    History history;
    state.create("x", 0.0);
    state.create("double_x", 0.0);
    StateHistory recorder(state, history);
    CallbackListener derive([&](const Parameter& param) {
        if (param.key() == "x") {
            History::Suspend suspend(history);  // what the application does outside an apply
            state.set("double_x", param.to<double>() * 2.0);
        }
    });
    state.add_listener(&derive);

    state.set("x", 1.0);
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("x"));
    EXPECT_EQ(0.0, state.get<double>("double_x"));
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(2.0, state.get<double>("double_x"));
    state.remove_listener(&derive);
}

// ── Limits and the clean point ───────────────────────────────────────────────

TEST(StateHistory, StepLimitDropsTheOldest) {
    State state;
    History history;
    for (int i = 0; i < 5; ++i) { state.create("k" + std::to_string(i), 0.0); }
    StateHistory recorder(state, history);
    history.set_limits(3, std::size_t{1} << 30);

    for (int i = 0; i < 5; ++i) { state.set("k" + std::to_string(i), 1.0); }
    EXPECT_EQ(3u, history.num_steps());
    while (history.undo()) {}
    EXPECT_EQ(1.0, state.get<double>("k0"));
    EXPECT_EQ(1.0, state.get<double>("k1"));
    for (int i = 2; i < 5; ++i) { EXPECT_EQ(0.0, state.get<double>("k" + std::to_string(i))); }
}

TEST(StateHistory, ByteLimitDropsTheOldest) {
    State state;
    History history;
    for (int i = 0; i < 5; ++i) { state.create("k" + std::to_string(i), 0.0); }
    StateHistory recorder(state, history);

    state.set("k0", 1.0);
    const std::size_t one = history.num_bytes();
    ASSERT_GT(one, 0u);
    history.set_limits(200, one * 2 + one / 2);
    for (int i = 1; i < 5; ++i) { state.set("k" + std::to_string(i), 1.0); }
    EXPECT_EQ(2u, history.num_steps());
    EXPECT_EQ(one * 2, history.num_bytes());
    while (history.undo()) {}
    EXPECT_EQ(1.0, state.get<double>("k2"));
    EXPECT_EQ(0.0, state.get<double>("k3"));
    EXPECT_EQ(0.0, state.get<double>("k4"));
}

TEST(StateHistory, StringBytesCount) {
    State state;
    History history;
    state.create("name", std::string("a"));
    StateHistory recorder(state, history);

    state.set("name", std::string("b"));
    const std::size_t small = history.num_bytes();
    history.clear();
    state.set("name", std::string(1000, 'c'));
    EXPECT_GE(history.num_bytes(), small + 999);
}

TEST(StateHistory, CleanPoint) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);
    recorder.set_merge_window(0ms);

    EXPECT_TRUE(history.is_clean());
    state.set("x", 1.0);
    EXPECT_FALSE(history.is_clean());
    history.mark_clean();
    EXPECT_TRUE(history.is_clean());
    state.set("x", 2.0);
    EXPECT_FALSE(history.is_clean());
    ASSERT_TRUE(history.undo());
    EXPECT_TRUE(history.is_clean());
    EXPECT_EQ(1.0, state.get<double>("x"));
    ASSERT_TRUE(history.undo());
    EXPECT_FALSE(history.is_clean());
    EXPECT_EQ(0.0, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_TRUE(history.is_clean());
    EXPECT_EQ(1.0, state.get<double>("x"));
}

TEST(StateHistory, MarkCleanEndsAnOpenGesture) {
    State state;
    History history;
    state.create("vol", float_def("Volume", 0.5f));
    StateHistory recorder(state, history);

    state.set_gesture("vol", true);
    state.set("vol", 0.7f);
    history.mark_clean();  // flushes: the gesture is a step below the mark
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_TRUE(history.is_clean());
    state.set_gesture("vol", false);
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.5f, state.get<float>("vol"));
    EXPECT_FALSE(history.is_clean());
}

// ── Parameters that come, go or change ───────────────────────────────────────

TEST(StateHistory, ParameterCreatedLaterIsRecorded) {
    State state;
    History history;
    StateHistory recorder(state, history);

    state.create("late", float_def("Late", 0.25f));
    EXPECT_EQ(0u, history.num_steps());
    state.set("late", 0.75f);
    EXPECT_EQ(1u, history.num_steps());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.25f, state.get<float>("late"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.75f, state.get<float>("late"));
}

TEST(StateHistory, MissingKeyIsSkipped) {
    State state;
    History history;
    state.create("gone.a", 0.0);
    state.create("b", 0.0);
    StateHistory recorder(state, history);

    {
        History::Scope scope(history, "Both");
        state.set("gone.a", 1.0);
        state.set("b", 1.0);
    }
    state.get_group("gone")->clear();
    ASSERT_EQ(nullptr, state.find_record("gone.a"));

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(0.0, state.get<double>("b"));
    EXPECT_EQ(nullptr, state.find_record("gone.a"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(1.0, state.get<double>("b"));
}

TEST(StateHistory, ChangedTypeIsSkipped) {
    State state;
    History history;
    state.create("x", 0.0);
    state.create("y", 0.0);
    StateHistory recorder(state, history);

    {
        History::Scope scope(history, "Both");
        state.set("x", 1.0);
        state.set("y", 1.0);
    }
    // Recreated without reset(): x with another type (its creation is no step), y with the
    // same type inside Suspend, as a session restore does.
    state.clear();
    state.create("x", std::string("text"));
    {
        History::Suspend suspend(history);
        state.create("y", 5.0);
    }
    EXPECT_EQ(1u, history.num_steps());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ("text", state.get<std::string>("x", true));
    EXPECT_EQ(0.0, state.get<double>("y"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ("text", state.get<std::string>("x", true));
    EXPECT_EQ(1.0, state.get<double>("y"));
}

TEST(StateHistory, ResetAfterClear) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);

    state.set("x", 1.0);
    state.clear();
    state.create("x", 5.0);
    history.clear();
    recorder.reset();
    EXPECT_EQ(0u, history.num_steps());

    state.set("x", 6.0);
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(5.0, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(6.0, state.get<double>("x"));
}

// ── Values ───────────────────────────────────────────────────────────────────

TEST(StateHistory, StringValueIsRestored) {
    State state;
    History history;
    state.create("name", std::string("first"));
    StateHistory recorder(state, history);

    state.set("name", std::string("second"));
    ASSERT_TRUE(history.undo());
    EXPECT_EQ("first", state.get<std::string>("name", true));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ("second", state.get<std::string>("name", true));
}

TEST(StateHistory, StringAboveTheCapIsNotRecorded) {
    State state;
    History history;
    state.create("text", std::string("short"));
    StateHistory recorder(state, history);
    recorder.set_merge_window(0ms);
    const std::string big(64 * 1024 + 1, 'x');
    const std::string at_cap(64 * 1024, 'y');

    state.set("text", big);  // to a big string
    EXPECT_EQ(0u, history.num_steps());
    state.set("text", std::string("one"));  // from a big string
    EXPECT_EQ(0u, history.num_steps());
    state.set("text", at_cap);  // exactly 64 KiB is recorded
    EXPECT_EQ(1u, history.num_steps());
    state.set("text", std::string("two"));
    EXPECT_EQ(2u, history.num_steps());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(at_cap, state.get<std::string>("text", true));
    ASSERT_TRUE(history.undo());
    EXPECT_EQ("one", state.get<std::string>("text", true));
    ASSERT_TRUE(history.redo());
    ASSERT_TRUE(history.redo());
    EXPECT_EQ("two", state.get<std::string>("text", true));
}

TEST(StateHistory, NaNIsComparedBitwise) {
    State state;
    History history;
    state.create("x", 1.0);
    StateHistory recorder(state, history);
    recorder.set_merge_window(0ms);
    const double nan = std::numeric_limits<double>::quiet_NaN();

    state.set("x", nan);
    EXPECT_EQ(1u, history.num_steps());
    state.set("x", nan);  // NaN to the same NaN: no change
    EXPECT_EQ(1u, history.num_steps());

    ASSERT_TRUE(history.undo());
    EXPECT_EQ(1.0, state.get<double>("x"));
    ASSERT_TRUE(history.redo());
    EXPECT_TRUE(std::isnan(state.get<double>("x")));
}

TEST(StateHistory, ValueOutsideTheRangeIsRestoredExactly) {
    State state;
    History history;
    state.create("f", float_def("F", 0.5f));
    state.create("i", int_def("I", 3));
    state.create("b", ParameterDefinition::make_bool("B", false));
    StateHistory recorder(state, history);

    state.set("f", 5.123f);  // State does not clamp
    state.set("i", 42);
    {
        History::Scope scope(history, "Inside");
        state.set("f", 0.25f);
        state.set("i", 4);
        state.set("b", true);
    }
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(5.123f, state.get<float>("f"));
    EXPECT_EQ(42, state.get<int>("i"));
    EXPECT_FALSE(state.get<bool>("b"));
    ASSERT_TRUE(history.redo());
    EXPECT_EQ(0.25f, state.get<float>("f"));
    EXPECT_EQ(4, state.get<int>("i"));
    EXPECT_TRUE(state.get<bool>("b"));
    ASSERT_TRUE(history.undo());
    ASSERT_TRUE(history.undo());
    EXPECT_EQ(5.123f, state.get<float>("f"));
    EXPECT_EQ(3, state.get<int>("i"));
}

TEST(StateHistory, UndoIsAHostChangeForTheChangeStamp) {
    State state;
    History history;
    state.create("x", 0.0);
    StateHistory recorder(state, history);

    state.set("x", 1.0);
    const auto stamp = state.find_record("x")->m_change_stamp.load();
    ASSERT_TRUE(history.undo());
    EXPECT_GT(state.find_record("x")->m_change_stamp.load(), stamp);
}

TEST(StateHistory, DestructionRemovesItsEntries) {
    State state;
    History history;
    state.create("x", 0.0);
    {
        StateHistory recorder(state, history);
        state.set("x", 1.0);
        history.push("Function", [] {}, [] {});
        EXPECT_EQ(2u, history.num_steps());
    }
    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Function", history.undo_name());
    state.set("x", 2.0);  // nobody records it
    EXPECT_EQ(1u, history.num_steps());
}

// ── Preset loads ─────────────────────────────────────────────────────────────

TEST(StateHistory, PresetLoadOfFiftyParametersIsOneStep) {
    constexpr int k_per_type = 10;
    State state;
    History history;

    std::vector<std::string> doubles;
    std::vector<std::string> floats;
    std::vector<std::string> ints;
    std::vector<std::string> bools;
    std::vector<std::string> strings;
    for (int i = 0; i < k_per_type; ++i) {
        const std::string n = std::to_string(i);
        doubles.push_back("osc.a.d" + n);
        floats.push_back("osc.b.f" + n);
        ints.push_back("env.i" + n);
        bools.push_back("fx.rev.b" + n);
        strings.push_back("meta.s" + n);
        state.create(doubles.back(), 0.1 * i);
        state.create(floats.back(), 0.05f * static_cast<float>(i));
        state.create(ints.back(), i);
        state.create(bools.back(), i % 2 == 0);
        state.create(strings.back(), std::string("A") + n);
    }
    state.create("session.zoom", float_def("Zoom", 0.5f, Persistence::Session));
    state.create("session.view", float_def("View", 0.25f, Persistence::Session));
    state.create("session.tab", float_def("Tab", 0.75f, Persistence::Session));

    const nlohmann::json preset_a = state.values_to_json("", {Persistence::Preset});
    for (int i = 0; i < k_per_type; ++i) {
        state.set(doubles[i], 10.0 + 0.3 * i);
        state.set(floats[i], 2.0f + 0.25f * static_cast<float>(i));
        state.set(ints[i], 100 + i);
        state.set(bools[i], i % 2 != 0);
        state.set(strings[i], std::string("B") + std::to_string(i));
    }
    const nlohmann::json preset_b = state.values_to_json("", {Persistence::Preset});
    ASSERT_NE(preset_a, preset_b);

    // The values before the load, per type.
    std::vector<double> b_doubles;
    std::vector<float> b_floats;
    std::vector<int> b_ints;
    std::vector<bool> b_bools;
    std::vector<std::string> b_strings;
    for (int i = 0; i < k_per_type; ++i) {
        b_doubles.push_back(state.get<double>(doubles[i]));
        b_floats.push_back(state.get<float>(floats[i]));
        b_ints.push_back(state.get<int>(ints[i]));
        b_bools.push_back(state.get<bool>(bools[i]));
        b_strings.push_back(state.get<std::string>(strings[i], true));
    }

    StateHistory recorder(state, history);
    history.clear();
    history.mark_clean();

    state.set("session.zoom", 0.9f);  // a Session write: no step
    EXPECT_EQ(0u, history.num_steps());

    {
        History::Scope scope(history, "Load A");
        state.from_json(preset_a, nullptr, State::JsonMode::Strict, {Persistence::Preset});
    }
    history.mark_clean();

    EXPECT_EQ(1u, history.num_steps());
    EXPECT_EQ("Load A", history.undo_name());
    EXPECT_TRUE(history.is_clean());
    EXPECT_EQ(preset_a, state.values_to_json("", {Persistence::Preset}));

    // Every notification of an apply sees all fifty values written.
    KeyCounter root_counter;
    KeyCounter osc_counter;
    const nlohmann::json* expected = nullptr;
    int mismatches = 0;
    CallbackListener order_check([&](const Parameter& /*param*/) {
        if (expected != nullptr && state.values_to_json("", {Persistence::Preset}) != *expected) {
            ++mismatches;
        }
    });
    state.add_listener(&root_counter);
    state.add_listener(&order_check);
    state.get_group("osc")->add_listener(&osc_counter);

    expected = &preset_b;
    ASSERT_TRUE(history.undo());
    expected = nullptr;
    EXPECT_EQ(0, mismatches);
    for (int i = 0; i < k_per_type; ++i) {
        EXPECT_EQ(b_doubles[i], state.get<double>(doubles[i]));
        EXPECT_EQ(b_floats[i], state.get<float>(floats[i]));
        EXPECT_EQ(b_ints[i], state.get<int>(ints[i]));
        EXPECT_EQ(b_bools[i], state.get<bool>(bools[i]));
        EXPECT_EQ(b_strings[i], state.get<std::string>(strings[i], true));
    }
    EXPECT_EQ(0.9f, state.get<float>("session.zoom"));
    EXPECT_EQ(0.25f, state.get<float>("session.view"));
    EXPECT_EQ(0.75f, state.get<float>("session.tab"));
    EXPECT_FALSE(history.is_clean());
    EXPECT_FALSE(history.can_undo());
    EXPECT_EQ(50, root_counter.m_total);
    EXPECT_EQ(50u, root_counter.m_counts.size());
    for (const auto& [key, count] : root_counter.m_counts) { EXPECT_EQ(1, count) << key; }
    EXPECT_EQ(20, osc_counter.m_total);
    EXPECT_EQ(20u, osc_counter.m_counts.size());
    for (const auto& [key, count] : osc_counter.m_counts) { EXPECT_EQ(1, count) << key; }

    root_counter.reset();
    osc_counter.reset();
    expected = &preset_a;
    ASSERT_TRUE(history.redo());
    expected = nullptr;
    EXPECT_EQ(0, mismatches);
    EXPECT_EQ(preset_a, state.values_to_json("", {Persistence::Preset}));
    EXPECT_TRUE(history.is_clean());
    EXPECT_EQ(0.9f, state.get<float>("session.zoom"));
    EXPECT_EQ(50, root_counter.m_total);
    EXPECT_EQ(50u, root_counter.m_counts.size());
    for (const auto& [key, count] : root_counter.m_counts) { EXPECT_EQ(1, count) << key; }
    EXPECT_EQ(20, osc_counter.m_total);
    for (const auto& [key, count] : osc_counter.m_counts) { EXPECT_EQ(1, count) << key; }

    state.remove_listener(&root_counter);
    state.remove_listener(&order_check);
    state.get_group("osc")->remove_listener(&osc_counter);
}

// The application rule: an unwrapped from_json() is one step per changed key.
TEST(StateHistory, UnwrappedPresetLoadIsOneStepPerChangedKey) {
    State state;
    History history;
    state.create("p.a", 0.0);
    state.create("p.b", 0.0f);
    state.create("p.c", 0);
    state.create("p.d", false);
    state.create("p.e", std::string("e"));
    StateHistory recorder(state, history);

    const nlohmann::json preset = {
        {"p", {{"a", 1.0}, {"b", 0.0}, {"c", 3}, {"d", true}, {"e", "E"}}}};
    state.from_json(preset, nullptr, State::JsonMode::Strict, {Persistence::Preset});
    EXPECT_EQ(4u, history.num_steps());  // p.b did not change

    ASSERT_TRUE(history.undo());
    EXPECT_EQ("e", state.get<std::string>("p.e", true));
    EXPECT_TRUE(state.get<bool>("p.d"));
    while (history.undo()) {}
    EXPECT_EQ(0.0, state.get<double>("p.a"));
    EXPECT_EQ(0, state.get<int>("p.c"));
    EXPECT_FALSE(state.get<bool>("p.d"));
    EXPECT_EQ("e", state.get<std::string>("p.e", true));
    while (history.redo()) {}
    EXPECT_EQ(preset, state.values_to_json("", {Persistence::Preset}));
}
