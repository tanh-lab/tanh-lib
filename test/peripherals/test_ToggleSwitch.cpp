#include <gtest/gtest.h>
#include <tanh/peripherals/ToggleSwitch.h>

#include <atomic>
#include <thread>
#include <vector>

using thl::peripherals::ToggleSwitch;

TEST(ToggleSwitch, VirtualStartsOffWithoutACallback) {
    int calls = 0;
    const ToggleSwitch toggle([&calls](bool) { ++calls; });
    EXPECT_FALSE(toggle.is_on());
    EXPECT_FALSE(toggle.is_hardware());
    EXPECT_EQ(calls, 0);
}

TEST(ToggleSwitch, SetCallsTheCallbackOncePerChange) {
    std::vector<bool> changes;
    ToggleSwitch toggle([&changes](bool on) { changes.push_back(on); });
    toggle.set(true);
    EXPECT_TRUE(toggle.is_on());
    toggle.set(true);  // no change: the same OSC value sent twice
    toggle.set(false);
    EXPECT_FALSE(toggle.is_on());
    toggle.set(false);
    toggle.set(true);
    EXPECT_EQ(changes, (std::vector<bool>{true, false, true}));
}

TEST(ToggleSwitch, WorksWithoutACallback) {
    ToggleSwitch toggle;
    toggle.set(true);
    EXPECT_TRUE(toggle.is_on());
}

TEST(ToggleSwitch, SetFromManyThreadsReportsEveryChangeOnce) {
    std::atomic<int> calls{0};
    ToggleSwitch toggle([&calls](bool) { calls.fetch_add(1); });
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&toggle, i] {
            for (int k = 0; k < 2000; ++k) { toggle.set(((k + i) % 2) == 0); }
        });
    }
    for (std::thread& thread : threads) { thread.join(); }
    // Every change flips the position, starting from off: an odd number of changes ends on.
    EXPECT_GT(calls.load(), 0);
    EXPECT_EQ(toggle.is_on(), (calls.load() % 2) == 1);
}
