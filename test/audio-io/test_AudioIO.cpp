#include <gtest/gtest.h>
#include <tanh/core/Numbers.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <stdlib.h>
#include <sys/resource.h>
#endif

#if defined(THL_PLATFORM_IOS)
#include <TargetConditionals.h>  // TARGET_OS_SIMULATOR
#endif

#if defined(THL_PLATFORM_LINUX)
#include <unistd.h>  // getpid(): the playback stream of this process in /proc/asound
#endif

#include "tanh/audio-io/AudioBackend.h"
#include "tanh/audio-io/AudioDeviceInfo.h"
#include "tanh/audio-io/AudioDeviceManager.h"
#include "tanh/audio-io/AudioFileLoader.h"
#include "tanh/audio-io/AudioFileSink.h"
#include "tanh/audio-io/AudioFileWriter.h"
#include "tanh/audio-io/AudioIODeviceCallback.h"
#include "tanh/audio-io/AudioPlayerSource.h"
#include "tanh/audio-io/DataSource.h"

using namespace thl;

// =============================================================================
// AudioDeviceInfo Tests
// =============================================================================

TEST(AudioDeviceInfo, DefaultConstruction) {
    AudioDeviceInfo info;
    EXPECT_TRUE(info.m_name.empty());
    EXPECT_TRUE(info.m_sample_rates.empty());
}

TEST(AudioDeviceInfo, DeviceIDPointer) {
    AudioDeviceInfo info;
    const void* ptr = info.device_id_ptr();
    EXPECT_NE(ptr, nullptr);
}

// =============================================================================
// AudioDeviceManager Tests
// =============================================================================

TEST(AudioDeviceManager, ConstructionAndDestruction) {
    // Should not crash or leak
    AudioDeviceManager manager;
    // Context should be initialised on most systems
    // (may fail on headless CI, so we just check it doesn't crash)
}

TEST(AudioDeviceManager, ContextInitialisation) {
    AudioDeviceManager manager;
    // On systems with audio, this should be true
    // On headless CI, it might be false - either way, shouldn't crash
    bool initialised = manager.is_context_initialised();
    (void)initialised;  // Suppress unused warning
}

TEST(AudioDeviceManager, DefaultValues) {
    AudioDeviceManager manager;
    EXPECT_EQ(manager.get_sample_rate(), 44100);
    EXPECT_EQ(manager.get_buffer_size(), 0);
    EXPECT_EQ(manager.get_num_output_channels(), 1);
    EXPECT_EQ(manager.get_num_input_channels(), 1);
    EXPECT_FALSE(manager.is_playback_running());
}

TEST(AudioDeviceManager, EnumerateDevicesDoesNotCrash) {
    AudioDeviceManager manager;

    // These should not crash even if no devices are available
    auto input_devices = manager.enumerate_input_devices();
    auto output_devices = manager.enumerate_output_devices();

    // We can't assert specific device counts as this depends on the system
    // Just verify the calls complete without crashing
}

TEST(AudioDeviceManager, ShutdownWithoutInitialise) {
    AudioDeviceManager manager;
    // Calling shutdown without initialise should be safe
    manager.shutdown();
    manager.shutdown();  // Multiple calls should be safe
}

TEST(AudioDeviceManager, StopWithoutStart) {
    AudioDeviceManager manager;
    // Calling stop without start should be safe
    manager.stop_playback();
}

// =============================================================================
// AudioBackend Tests
// =============================================================================

namespace {
// A backend miniaudio does not build on this platform.
#if defined(THL_PLATFORM_WINDOWS)
constexpr AudioBackend k_unbuilt_backend = AudioBackend::CoreAudio;
#else
constexpr AudioBackend k_unbuilt_backend = AudioBackend::Wasapi;
#endif
}  // namespace

TEST(AudioBackend, NamesAreTheLowerCaseBackendNames) {
    const std::array<std::pair<AudioBackend, std::string_view>, 14> expected{{
        {AudioBackend::Wasapi, "wasapi"},
        {AudioBackend::DirectSound, "directsound"},
        {AudioBackend::WinMM, "winmm"},
        {AudioBackend::CoreAudio, "coreaudio"},
        {AudioBackend::Sndio, "sndio"},
        {AudioBackend::Audio4, "audio4"},
        {AudioBackend::Oss, "oss"},
        {AudioBackend::PulseAudio, "pulseaudio"},
        {AudioBackend::Alsa, "alsa"},
        {AudioBackend::Jack, "jack"},
        {AudioBackend::AAudio, "aaudio"},
        {AudioBackend::OpenSL, "opensl"},
        {AudioBackend::WebAudio, "webaudio"},
        {AudioBackend::Null, "null"},
    }};
    for (const auto& [backend, name] : expected) {
        EXPECT_EQ(audio_backend_to_string(backend), name);
    }
}

TEST(AudioBackend, EveryNameParsesBack) {
    for (int i = 0; i <= static_cast<int>(AudioBackend::Null); ++i) {
        const auto backend = static_cast<AudioBackend>(i);
        EXPECT_EQ(audio_backend_from_string(audio_backend_to_string(backend)), backend)
            << audio_backend_to_string(backend);
    }
}

TEST(AudioBackend, ParsingIgnoresCase) {
    EXPECT_EQ(audio_backend_from_string("ALSA"), AudioBackend::Alsa);
    EXPECT_EQ(audio_backend_from_string("PulseAudio"), AudioBackend::PulseAudio);
    EXPECT_EQ(audio_backend_from_string("CoreAudio"), AudioBackend::CoreAudio);
}

TEST(AudioBackend, UnknownNamesGiveNullopt) {
    EXPECT_EQ(audio_backend_from_string(""), std::nullopt);
    EXPECT_EQ(audio_backend_from_string("pipewire"), std::nullopt);
    EXPECT_EQ(audio_backend_from_string("custom"), std::nullopt);
    EXPECT_EQ(audio_backend_from_string("als"), std::nullopt);
    EXPECT_EQ(audio_backend_from_string("alsa "), std::nullopt);
}

TEST(AudioDeviceManager, NullBackendInitialisesAndReportsDevices) {
#if defined(THL_PLATFORM_EMSCRIPTEN)
    GTEST_SKIP() << "miniaudio has no null backend on Emscripten";
#endif
    const std::array backends{AudioBackend::Null};
    const AudioDeviceManager manager(backends);
    ASSERT_TRUE(manager.is_context_initialised());
    EXPECT_EQ(manager.backend(), AudioBackend::Null);
    EXPECT_FALSE(manager.enumerate_output_devices().empty());
    EXPECT_FALSE(manager.enumerate_input_devices().empty());
}

TEST(AudioDeviceManager, BackendNotBuiltLeavesContextUninitialised) {
    const std::array backends{k_unbuilt_backend};
    const AudioDeviceManager manager(backends);
    EXPECT_FALSE(manager.is_context_initialised());
    EXPECT_EQ(manager.backend(), std::nullopt);
    EXPECT_TRUE(manager.enumerate_output_devices().empty());
}

TEST(AudioDeviceManager, BackendNotBuiltFallsThroughToNext) {
#if defined(THL_PLATFORM_EMSCRIPTEN)
    GTEST_SKIP() << "miniaudio has no null backend on Emscripten";
#endif
    const std::array backends{k_unbuilt_backend, AudioBackend::Null};
    const AudioDeviceManager manager(backends);
    ASSERT_TRUE(manager.is_context_initialised());
    EXPECT_EQ(manager.backend(), AudioBackend::Null);
}

TEST(AudioDeviceManager, EmptyBackendListBehavesLikeDefault) {
    const AudioDeviceManager default_order;
    const AudioDeviceManager empty_list(std::span<const AudioBackend>{});
    EXPECT_EQ(empty_list.is_context_initialised(), default_order.is_context_initialised());
    EXPECT_EQ(empty_list.backend(), default_order.backend());
}

TEST(AudioDeviceManager, DefaultConstructorReportsItsBackend) {
    const AudioDeviceManager manager;
    EXPECT_EQ(manager.backend().has_value(), manager.is_context_initialised());
}

// Whichever backends initialise here, each one asked for alone is the one reported, so the
// mapping to and from miniaudio's backends cannot swap two of them.
TEST(AudioDeviceManager, BackendAskedForAloneIsTheOneReported) {
    for (int i = 0; i <= static_cast<int>(AudioBackend::Null); ++i) {
        const auto asked = static_cast<AudioBackend>(i);
        const std::array backends{asked};
        const AudioDeviceManager manager(backends);
        if (manager.is_context_initialised()) {
            EXPECT_EQ(manager.backend(), asked) << audio_backend_to_string(asked);
        } else {
            EXPECT_EQ(manager.backend(), std::nullopt) << audio_backend_to_string(asked);
        }
    }
}

TEST(AudioDeviceManager, FirstListedBackendThatInitialisesWins) {
#if defined(THL_PLATFORM_EMSCRIPTEN)
    GTEST_SKIP() << "miniaudio has no null backend on Emscripten";
#endif
    const std::optional<AudioBackend> found = AudioDeviceManager{}.backend();
    if (!found.has_value() || *found == AudioBackend::Null) {
        GTEST_SKIP() << "needs a backend other than null that initialises here";
    }
    const AudioBackend real = *found;

    const std::array null_first{AudioBackend::Null, real};
    EXPECT_EQ(AudioDeviceManager(null_first).backend(), AudioBackend::Null);

    const std::array real_first{real, AudioBackend::Null};
    EXPECT_EQ(AudioDeviceManager(real_first).backend(), real);
}

// =============================================================================
// AudioIODeviceCallback Tests
// =============================================================================

class MockCallback : public AudioIODeviceCallback {
public:
    int m_prepare_call_count = 0;
    int m_release_call_count = 0;
    int m_process_call_count = 0;

    void process(float* output_buffer,
                 const float* input_buffer,
                 uint32_t frame_count,
                 uint32_t /*numInputChannels*/,
                 uint32_t num_output_channels) override {
        ++m_process_call_count;
        // Fill output with silence
        if (!output_buffer || num_output_channels == 0) { return; }
        for (uint32_t i = 0; i < frame_count * num_output_channels; ++i) {
            output_buffer[i] = 0.0f;
        }
        (void)input_buffer;
    }

    void prepare_to_play(uint32_t sample_rate, uint32_t buffer_size) override {
        ++m_prepare_call_count;
        (void)sample_rate;
        (void)buffer_size;
    }

    void release_resources() override { ++m_release_call_count; }
};

TEST(AudioIODeviceCallback, MockCallbackConstruction) {
    MockCallback callback;
    EXPECT_EQ(callback.m_prepare_call_count, 0);
    EXPECT_EQ(callback.m_release_call_count, 0);
    EXPECT_EQ(callback.m_process_call_count, 0);
}

TEST(AudioIODeviceCallback, ProcessFillsSilence) {
    MockCallback callback;

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 2;
    std::array<float, k_frame_count * k_num_channels> output{};
    std::array<float, k_frame_count * k_num_channels> input{};

    // Fill output with non-zero values
    for (auto& sample : output) { sample = 1.0f; }

    callback.process(output.data(), input.data(), k_frame_count, k_num_channels, k_num_channels);

    EXPECT_EQ(callback.m_process_call_count, 1);

    // Verify output is now silence
    for (const auto& sample : output) { EXPECT_FLOAT_EQ(sample, 0.0f); }
}

TEST(AudioDeviceManager, AddRemoveCallback) {
    AudioDeviceManager manager;
    MockCallback callback;

    // Adding and removing callbacks should not crash
    manager.add_playback_callback(&callback);
    manager.remove_playback_callback(&callback);

    // Removing non-existent callback should be safe
    manager.remove_playback_callback(&callback);
}

TEST(AudioDeviceManager, MultipleCallbacks) {
    AudioDeviceManager manager;
    MockCallback callback1;
    MockCallback callback2;
    MockCallback callback3;

    manager.add_playback_callback(&callback1);
    manager.add_playback_callback(&callback2);
    manager.add_playback_callback(&callback3);

    manager.remove_playback_callback(&callback2);
    manager.remove_playback_callback(&callback1);
    manager.remove_playback_callback(&callback3);
}

TEST(AudioDeviceManager, ConcurrentCallbackModification) {
    AudioDeviceManager manager;

    constexpr int k_num_callbacks = 8;
    std::array<MockCallback, k_num_callbacks> callbacks{};

    std::atomic<bool> running{true};
    std::atomic<int> add_count{0};
    std::atomic<int> remove_count{0};

    // Multiple threads adding/removing callbacks concurrently
    std::vector<std::thread> threads;
    threads.reserve(4);
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t]() {
            while (running.load(std::memory_order_relaxed)) {
                int idx = (t * 2) % k_num_callbacks;
                manager.add_playback_callback(&callbacks[static_cast<size_t>(idx)]);
                add_count.fetch_add(1, std::memory_order_relaxed);

                std::this_thread::sleep_for(std::chrono::microseconds(50));

                manager.remove_playback_callback(&callbacks[static_cast<size_t>(idx)]);
                remove_count.fetch_add(1, std::memory_order_relaxed);

                std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
        });
    }

    // Let threads run for a bit
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    running.store(false, std::memory_order_relaxed);

    for (auto& thread : threads) { thread.join(); }

    // Verify operations completed without crashing
    EXPECT_GT(add_count.load(), 0);
    EXPECT_GT(remove_count.load(), 0);
}

// =============================================================================
// Device Role Tests (miniaudio's null backend, no hardware)
// =============================================================================

namespace {

using DeviceRoles = AudioDeviceManager::DeviceRoles;

static_assert((DeviceRoles::Playback | DeviceRoles::Capture | DeviceRoles::Duplex) ==
              DeviceRoles::All);
static_assert((DeviceRoles::All & DeviceRoles::Duplex) == DeviceRoles::Duplex);
static_assert((DeviceRoles::Playback & DeviceRoles::Capture) == DeviceRoles::None);

/// Counts its calls; process() runs on the device's own thread, so the counts are atomic.
class CountingCallback : public AudioIODeviceCallback {
public:
    std::atomic<int> m_prepare_calls{0};
    std::atomic<int> m_process_calls{0};

    void prepare_to_play(uint32_t /*sample_rate*/, uint32_t /*buffer_size*/) override {
        m_prepare_calls.fetch_add(1, std::memory_order_relaxed);
    }

    void process(float* output_buffer,
                 const float* /*input_buffer*/,
                 uint32_t frame_count,
                 uint32_t /*num_input_channels*/,
                 uint32_t num_output_channels) override {
        if (output_buffer != nullptr) {
            std::fill_n(output_buffer, frame_count * num_output_channels, 0.0f);
        }
        m_process_calls.fetch_add(1, std::memory_order_relaxed);
    }

    void release_resources() override {}
};

/// Holds the audio thread once, in its first block, for longer than a device's buffer: the
/// device overruns (capture) or runs dry (playback) meanwhile. Counts its calls as above.
class StallingCallback : public AudioIODeviceCallback {
public:
    explicit StallingCallback(std::chrono::milliseconds stall) : m_stall(stall) {}

    std::atomic<int> m_process_calls{0};

    void prepare_to_play(uint32_t /*sample_rate*/, uint32_t /*buffer_size*/) override {}

    void process(float* output_buffer,
                 const float* /*input_buffer*/,
                 uint32_t frame_count,
                 uint32_t /*num_input_channels*/,
                 uint32_t num_output_channels) override {
        if (output_buffer != nullptr) {
            std::fill_n(output_buffer, frame_count * num_output_channels, 0.0f);
        }
        if (m_process_calls.fetch_add(1, std::memory_order_relaxed) == 0) {
            std::this_thread::sleep_for(m_stall);
        }
    }

    void release_resources() override {}

private:
    std::chrono::milliseconds m_stall;
};

/// Waits until @p callback has processed a block, for at most five seconds.
bool wait_for_process(const CountingCallback& callback) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (callback.m_process_calls.load(std::memory_order_relaxed) == 0) {
        if (std::chrono::steady_clock::now() >= deadline) { return false; }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

}  // namespace

/// A manager on the null backend with its input and output device.
class AudioDeviceManagerRoles : public ::testing::Test {
protected:
    void SetUp() override {
#if defined(THL_PLATFORM_EMSCRIPTEN)
        GTEST_SKIP() << "miniaudio has no null backend on Emscripten";
#endif
        ASSERT_TRUE(m_manager.is_context_initialised());
        const auto inputs = m_manager.enumerate_input_devices();
        const auto outputs = m_manager.enumerate_output_devices();
        ASSERT_FALSE(inputs.empty());
        ASSERT_FALSE(outputs.empty());
        m_input = inputs.front();
        m_output = outputs.front();
    }

    static constexpr std::array k_backends{AudioBackend::Null};
    static constexpr uint32_t k_sample_rate = 48000;
    static constexpr uint32_t k_buffer_size = 256;
    static constexpr uint32_t k_channels = 2;

    AudioDeviceManager m_manager{k_backends};
    AudioDeviceInfo m_input;
    AudioDeviceInfo m_output;
};

TEST_F(AudioDeviceManagerRoles, DuplexAloneOpensOnlyTheDuplexDevice) {
    CountingCallback playback;
    CountingCallback capture;
    CountingCallback duplex;
    m_manager.add_playback_callback(&playback);
    m_manager.add_capture_callback(&capture);
    m_manager.add_duplex_callback(&duplex);

    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::None);
    ASSERT_TRUE(m_manager.initialise(&m_input,
                                     &m_output,
                                     k_sample_rate,
                                     k_buffer_size,
                                     k_channels,
                                     k_channels,
                                     DeviceRoles::Duplex));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::Duplex);
    EXPECT_EQ(m_manager.get_num_input_channels(), k_channels);
    EXPECT_EQ(m_manager.get_num_output_channels(), k_channels);
    EXPECT_EQ(duplex.m_prepare_calls.load(), 1);
    EXPECT_EQ(playback.m_prepare_calls.load(), 0);
    EXPECT_EQ(capture.m_prepare_calls.load(), 0);

    EXPECT_FALSE(m_manager.start_playback());
    EXPECT_FALSE(m_manager.start_capture());
    ASSERT_TRUE(m_manager.start_duplex());
    EXPECT_TRUE(wait_for_process(duplex));
    m_manager.stop_duplex();

    EXPECT_EQ(playback.m_process_calls.load(), 0);
    EXPECT_EQ(capture.m_process_calls.load(), 0);

    m_manager.remove_playback_callback(&playback);
    m_manager.remove_capture_callback(&capture);
    m_manager.remove_duplex_callback(&duplex);
}

TEST_F(AudioDeviceManagerRoles, DefaultOpensEveryRoleTheDevicesAllow) {
    ASSERT_TRUE(
        m_manager
            .initialise(&m_input, &m_output, k_sample_rate, k_buffer_size, k_channels, k_channels));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::All);

    ASSERT_TRUE(
        m_manager.initialise(nullptr, &m_output, k_sample_rate, k_buffer_size, 0, k_channels));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::Playback);

    ASSERT_TRUE(
        m_manager.initialise(&m_input, nullptr, k_sample_rate, k_buffer_size, k_channels, 0));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::Capture);
}

TEST_F(AudioDeviceManagerRoles, RolesNotRequestedStayClosed) {
    ASSERT_TRUE(m_manager.initialise(&m_input,
                                     &m_output,
                                     k_sample_rate,
                                     k_buffer_size,
                                     k_channels,
                                     k_channels,
                                     DeviceRoles::Playback | DeviceRoles::Capture));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::Playback | DeviceRoles::Capture);
    EXPECT_FALSE(m_manager.start_duplex());
}

TEST_F(AudioDeviceManagerRoles, RolesThatCannotOpenFailCleanly) {
    CountingCallback duplex;
    m_manager.add_duplex_callback(&duplex);

    // Open everything first: a failed initialise() must not leave any of it open.
    ASSERT_TRUE(
        m_manager
            .initialise(&m_input, &m_output, k_sample_rate, k_buffer_size, k_channels, k_channels));
    ASSERT_EQ(m_manager.open_device_roles(), DeviceRoles::All);
    const int prepared_before = duplex.m_prepare_calls.load();

    // Duplex needs an input device.
    EXPECT_FALSE(m_manager.initialise(nullptr,
                                      &m_output,
                                      k_sample_rate,
                                      k_buffer_size,
                                      0,
                                      k_channels,
                                      DeviceRoles::Duplex));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::None);
    EXPECT_FALSE(m_manager.start_duplex());
    EXPECT_FALSE(m_manager.start_playback());

    // No role at all.
    EXPECT_FALSE(m_manager.initialise(&m_input,
                                      &m_output,
                                      k_sample_rate,
                                      k_buffer_size,
                                      k_channels,
                                      k_channels,
                                      DeviceRoles::None));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::None);

    EXPECT_EQ(duplex.m_prepare_calls.load(), prepared_before);
    EXPECT_EQ(duplex.m_process_calls.load(), 0);
    m_manager.remove_duplex_callback(&duplex);
}

TEST_F(AudioDeviceManagerRoles, OpenRolesFollowShutdownAndInitialise) {
    ASSERT_TRUE(
        m_manager
            .initialise(&m_input, &m_output, k_sample_rate, k_buffer_size, k_channels, k_channels));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::All);

    m_manager.shutdown();
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::None);

    ASSERT_TRUE(m_manager.initialise(&m_input,
                                     &m_output,
                                     k_sample_rate,
                                     k_buffer_size,
                                     k_channels,
                                     k_channels,
                                     DeviceRoles::Duplex));
    EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::Duplex);
}

// =============================================================================
// Share Mode Tests
// =============================================================================

using ShareMode = AudioDeviceManager::ShareMode;

/// The null backend's devices again: it ignores the share mode, so both modes open.
class AudioDeviceManagerShareMode : public AudioDeviceManagerRoles {};

TEST_F(AudioDeviceManagerShareMode, BothModesOpenTheDuplexDeviceOnTheNullBackend) {
    for (const ShareMode mode : {ShareMode::Shared, ShareMode::Exclusive}) {
        CountingCallback duplex;
        m_manager.add_duplex_callback(&duplex);

        ASSERT_TRUE(m_manager.initialise(&m_input,
                                         &m_output,
                                         k_sample_rate,
                                         k_buffer_size,
                                         k_channels,
                                         k_channels,
                                         DeviceRoles::Duplex,
                                         mode));
        EXPECT_EQ(m_manager.open_device_roles(), DeviceRoles::Duplex);
        ASSERT_TRUE(m_manager.start_duplex());
        EXPECT_TRUE(wait_for_process(duplex));
        m_manager.stop_duplex();

        m_manager.remove_duplex_callback(&duplex);
        m_manager.shutdown();
    }
}

// The backends whose miniaudio device has no exclusive mode refuse it with
// MA_SHARE_MODE_NOT_SUPPORTED (miniaudio 0.11.24), so the setting is seen to reach the device
// there: in the iOS simulator and macOS (Core Audio) and on a desktop with a sound server
// (PulseAudio, JACK). Nothing opens, so nothing plays.
TEST(AudioDeviceManager, ExclusiveFailsWhereTheBackendHasNoExclusiveMode) {
#if defined(THL_PLATFORM_IOS) && TARGET_OS_SIMULATOR
    // On the simulator, listing the devices after the tests above have started and stopped
    // some ends, in some runs, in an abort inside AudioToolbox: AURemoteIO's RPC to the
    // simulator's audio server times out after 10 s (_ReportRPCTimeout). macOS runs this test
    // on the same backend.
    GTEST_SKIP() << "the iOS simulator's audio server can time out while the devices are listed";
#endif
    AudioDeviceManager manager;
    const std::optional<AudioBackend> backend = manager.backend();
    const std::array without_exclusive_mode{AudioBackend::PulseAudio,
                                            AudioBackend::Jack,
                                            AudioBackend::CoreAudio,
                                            AudioBackend::WinMM,
                                            AudioBackend::Audio4,
                                            AudioBackend::OpenSL,
                                            AudioBackend::WebAudio};
    if (!backend.has_value() ||
        std::find(without_exclusive_mode.begin(), without_exclusive_mode.end(), *backend) ==
            without_exclusive_mode.end()) {
        GTEST_SKIP() << "needs a default backend without exclusive mode, have "
                     << (backend.has_value() ? audio_backend_to_string(*backend) : "none");
    }
    const auto outputs = manager.enumerate_output_devices();
    if (outputs.empty()) { GTEST_SKIP() << "no output device"; }

    EXPECT_FALSE(manager.initialise(nullptr,
                                    &outputs.front(),
                                    48000,
                                    256,
                                    0,
                                    2,
                                    AudioDeviceManager::DeviceRoles::Playback,
                                    ShareMode::Exclusive));
    EXPECT_EQ(manager.open_device_roles(), AudioDeviceManager::DeviceRoles::None);
}

// =============================================================================
// Xrun Tests
// =============================================================================

// Only ALSA's xruns are counted (XrunMonitor.* drives the counting itself): on the null backend
// every role reads 0, open or not, running or stopped.
TEST_F(AudioDeviceManagerRoles, NoXrunsAreReportedOnTheNullBackend) {
    using XrunCounts = AudioDeviceManager::XrunCounts;
    using Role = AudioDeviceManager::DeviceRole;
    constexpr std::array k_roles{Role::Playback, Role::Capture, Role::Duplex};
    for (const Role role : k_roles) { EXPECT_EQ(m_manager.xrun_counts(role), XrunCounts{}); }

    CountingCallback duplex;
    m_manager.add_duplex_callback(&duplex);
    ASSERT_TRUE(m_manager.initialise(&m_input,
                                     &m_output,
                                     k_sample_rate,
                                     k_buffer_size,
                                     k_channels,
                                     k_channels,
                                     DeviceRoles::Duplex));
    ASSERT_TRUE(m_manager.start_duplex());
    EXPECT_TRUE(wait_for_process(duplex));
    for (const Role role : k_roles) { EXPECT_EQ(m_manager.xrun_counts(role), XrunCounts{}); }
    m_manager.stop_duplex();
    m_manager.remove_duplex_callback(&duplex);
    for (const Role role : k_roles) { EXPECT_EQ(m_manager.xrun_counts(role), XrunCounts{}); }
}

// The null backend keeps time (it waits out each period), so a block held for 200 ms, far past
// its buffer of 256-frame periods at 48 kHz, makes the next callback late. Only the lower bound
// is checked: a loaded runner may make more callbacks late.
TEST_F(AudioDeviceManagerRoles, ACallbackHeldPastTheBufferMakesTheNextOneLate) {
    using Role = AudioDeviceManager::DeviceRole;
    StallingCallback duplex(std::chrono::milliseconds(200));
    m_manager.add_duplex_callback(&duplex);
    ASSERT_TRUE(m_manager.initialise(&m_input,
                                     &m_output,
                                     k_sample_rate,
                                     k_buffer_size,
                                     k_channels,
                                     k_channels,
                                     DeviceRoles::Duplex));
    EXPECT_EQ(m_manager.late_callback_count(Role::Duplex), 0u);
    ASSERT_TRUE(m_manager.start_duplex());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (duplex.m_process_calls.load(std::memory_order_relaxed) < 3 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    m_manager.stop_duplex();
    m_manager.remove_duplex_callback(&duplex);

    ASSERT_GE(duplex.m_process_calls.load(), 3) << "the callbacks did not resume after the hold";
    EXPECT_GE(m_manager.late_callback_count(Role::Duplex), 1u);
    EXPECT_EQ(m_manager.late_callback_count(Role::Playback), 0u);  // not open
    EXPECT_EQ(m_manager.late_callback_count(Role::Capture), 0u);
    EXPECT_EQ(m_manager.xrun_counts(Role::Duplex), AudioDeviceManager::XrunCounts{});

    // Kept after a stop; the next initialise() starts from 0.
    ASSERT_TRUE(m_manager.initialise(&m_input,
                                     &m_output,
                                     k_sample_rate,
                                     k_buffer_size,
                                     k_channels,
                                     k_channels,
                                     DeviceRoles::Duplex));
    EXPECT_EQ(m_manager.late_callback_count(Role::Duplex), 0u);
}

// =============================================================================
// Bluetooth Buffer Size Clamping Tests
// =============================================================================

TEST(AudioDeviceManager, BluetoothClampNoOpWhenBelowLimit) {
    // 512 frames @ 16 kHz = 32 ms, well below the 64 ms cap.
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(512, 16000), 512u);
}

TEST(AudioDeviceManager, BluetoothClampAtExactLimit) {
    // 1024 frames @ 16 kHz = exactly 64 ms — should NOT be clamped.
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(1024, 16000), 1024u);
}

TEST(AudioDeviceManager, BluetoothClampAboveLimit) {
    // 2048 frames @ 16 kHz = 128 ms — must be clamped to 1024.
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(2048, 16000), 1024u);
}

TEST(AudioDeviceManager, BluetoothClampAt48kHz) {
    // At 48 kHz the 64 ms cap is 3072 frames.
    auto max_frames = static_cast<uint32_t>(48000 * 0.064f);
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(4096, 48000), max_frames);
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(3072, 48000), 3072u);
}

TEST(AudioDeviceManager, BluetoothClampAt44100Hz) {
    auto max_frames = static_cast<uint32_t>(44100 * 0.064f);
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(4096, 44100), max_frames);
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(256, 44100), 256u);
}

TEST(AudioDeviceManager, BluetoothClampZeroSampleRate) {
    // Zero sample rate should return the original size (no division by zero).
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(2048, 0), 2048u);
}

TEST(AudioDeviceManager, BluetoothClampSmallBuffer) {
    // Very small buffer should pass through unchanged.
    EXPECT_EQ(AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(64, 16000), 64u);
}

// =============================================================================
// Hardware Tests (DISABLED by default - run with
// --gtest_also_run_disabled_tests)
// =============================================================================

class SineCallback : public AudioIODeviceCallback {
public:
    std::atomic<int> m_process_call_count{0};
    double m_frequency = 440.0;
    double m_phase = 0.0;
    double m_sample_rate = 48000.0;

    explicit SineCallback(double freq = 440.0) : m_frequency(freq) {}

    void process(float* output_buffer,
                 const float* /*inputBuffer*/,
                 uint32_t frame_count,
                 uint32_t /*numInputChannels*/,
                 uint32_t num_output_channels) override {
        ++m_process_call_count;
        if (!output_buffer || num_output_channels == 0) { return; }

        double phase_increment = (2.0 * std::numbers::pi * m_frequency) / m_sample_rate;

        for (uint32_t frame = 0; frame < frame_count; ++frame) {
            auto sample = static_cast<float>(std::sin(m_phase) * 0.3);
            m_phase += phase_increment;
            if (m_phase >= 2.0 * std::numbers::pi) { m_phase -= 2.0 * std::numbers::pi; }

            for (uint32_t ch = 0; ch < num_output_channels; ++ch) {
                output_buffer[frame * num_output_channels + ch] = sample;
            }
        }
    }

    void prepare_to_play(uint32_t rate, uint32_t /*bufferSize*/) override {
        m_sample_rate = static_cast<double>(rate);
        m_phase = 0.0;
    }
};

TEST(HardwareTests, DISABLED_DeviceEnumeration) {
    AudioDeviceManager manager;

    if (!manager.is_context_initialised()) { GTEST_SKIP() << "Audio context not available"; }

    auto inputs = manager.enumerate_input_devices();
    auto outputs = manager.enumerate_output_devices();

    std::cout << "\n=== Input Devices (" << inputs.size() << ") ===\n";
    for (const auto& device : inputs) {
        std::cout << "  - " << device.m_name << " (rates: ";
        for (size_t i = 0; i < device.m_sample_rates.size(); ++i) {
            if (i > 0) { std::cout << ", "; }
            std::cout << device.m_sample_rates[i];
        }
        std::cout << ")\n";
    }

    std::cout << "\n=== Output Devices (" << outputs.size() << ") ===\n";
    for (const auto& device : outputs) {
        std::cout << "  - " << device.m_name << " (rates: ";
        for (size_t i = 0; i < device.m_sample_rates.size(); ++i) {
            if (i > 0) { std::cout << ", "; }
            std::cout << device.m_sample_rates[i];
        }
        std::cout << ")\n";
    }

    EXPECT_FALSE(outputs.empty()) << "No output devices found";
}

TEST(HardwareTests, DISABLED_PlaySineWave) {
    AudioDeviceManager manager;

    if (!manager.is_context_initialised()) { GTEST_SKIP() << "Audio context not available"; }

    auto outputs = manager.enumerate_output_devices();
    if (outputs.empty()) { GTEST_SKIP() << "No output devices available"; }

    std::cout << "\nUsing output device: " << outputs[0].m_name << "\n";

    SineCallback sine_callback(440.0);

    bool initialised = manager.initialise(nullptr, &outputs[0], 48000, 256, 0, 2);
    ASSERT_TRUE(initialised) << "Failed to initialise audio device";

    manager.add_playback_callback(&sine_callback);

    ASSERT_TRUE(manager.start_playback()) << "Failed to start audio";
    EXPECT_TRUE(manager.is_playback_running());

    std::cout << "Playing 440Hz sine wave for 500ms...\n";
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    manager.stop_playback();
    EXPECT_FALSE(manager.is_playback_running());

    std::cout << "Process callback was called " << sine_callback.m_process_call_count << " times\n";

    EXPECT_GT(sine_callback.m_process_call_count.load(), 0) << "Process callback was never called";
}

TEST(HardwareTests, DISABLED_StartStopCycles) {
    AudioDeviceManager manager;

    if (!manager.is_context_initialised()) { GTEST_SKIP() << "Audio context not available"; }

    auto outputs = manager.enumerate_output_devices();
    if (outputs.empty()) { GTEST_SKIP() << "No output devices available"; }

    SineCallback callback;

    ASSERT_TRUE(manager.initialise(nullptr, &outputs[0], 48000, 512, 0, 2));
    manager.add_playback_callback(&callback);

    for (int i = 0; i < 3; ++i) {
        std::cout << "Start/stop cycle " << (i + 1) << "/3\n";

        ASSERT_TRUE(manager.start_playback());
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        manager.stop_playback();

        EXPECT_GT(callback.m_process_call_count.load(), 0);
    }

    std::cout << "Total process calls: " << callback.m_process_call_count << "\n";
}

TEST(HardwareTests, DISABLED_FullDuplex) {
    AudioDeviceManager manager;

    if (!manager.is_context_initialised()) { GTEST_SKIP() << "Audio context not available"; }

    auto inputs = manager.enumerate_input_devices();
    auto outputs = manager.enumerate_output_devices();

    if (inputs.empty() || outputs.empty()) {
        GTEST_SKIP() << "Need both input and output devices for duplex test";
    }

    std::cout << "\nInput: " << inputs[0].m_name << "\n";
    std::cout << "Output: " << outputs[0].m_name << "\n";

    MockCallback callback;

    bool initialised = manager.initialise(&inputs[0], &outputs[0], 48000, 512, 2, 2);
    ASSERT_TRUE(initialised) << "Failed to initialise duplex device";

    manager.add_playback_callback(&callback);

    ASSERT_TRUE(manager.start_playback());
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    manager.stop_playback();

    std::cout << "Duplex process calls: " << callback.m_process_call_count << "\n";
    EXPECT_GT(callback.m_process_call_count, 0);
}

// The whole path of an ALSA xrun, which no backend in CI can give: the first ALSA capture
// device, its thread held for 500 ms in the first block (far past a 256-frame buffer), must
// overrun, and miniaudio's recovery must reach xrun_counts(). Captures only; nothing plays.
// On a Raspberry Pi without a sound server, or wherever an ALSA capture device opens:
//   test_audio_io --gtest_also_run_disabled_tests
//       --gtest_filter='HardwareTests.DISABLED_AlsaCaptureOverrunIsCounted'
TEST(HardwareTests, DISABLED_AlsaCaptureOverrunIsCounted) {
    using Role = AudioDeviceManager::DeviceRole;
    const std::array backends{AudioBackend::Alsa};
    AudioDeviceManager manager(backends);
    if (!manager.backend()) { GTEST_SKIP() << "ALSA did not initialise"; }
    const auto inputs = manager.enumerate_input_devices();
    if (inputs.empty()) { GTEST_SKIP() << "no ALSA capture device"; }
    std::cout << "\nUsing input device: " << inputs[0].m_name << "\n";

    StallingCallback capture(std::chrono::milliseconds(500));
    manager.add_capture_callback(&capture);
    ASSERT_TRUE(manager.initialise(&inputs[0],
                                   nullptr,
                                   48000,
                                   256,
                                   1,
                                   0,
                                   AudioDeviceManager::DeviceRoles::Capture));
    ASSERT_TRUE(manager.start_capture());
    std::this_thread::sleep_for(std::chrono::seconds(1));  // the stall and some blocks after it
    manager.stop_capture();
    manager.remove_capture_callback(&capture);

    const AudioDeviceManager::XrunCounts counts = manager.xrun_counts(Role::Capture);
    std::cout << "Capture: " << capture.m_process_calls.load() << " blocks, " << counts.m_overruns
              << " overruns\n";
    EXPECT_GE(counts.m_overruns, 1u);
    EXPECT_EQ(counts.m_underruns, 0u);
}

#if defined(THL_PLATFORM_LINUX)
namespace {

/// A field of a /proc/asound status or hw_params file ("hw_ptr      : 10566594",
/// "buffer_size: 192"), if the file has it.
std::optional<int64_t> proc_asound_field(const std::filesystem::path& file, std::string_view name) {
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind(name, 0) != 0) { continue; }
        const size_t colon = line.find(':');
        if (colon == std::string::npos) { continue; }
        try {
            return std::stoll(line.substr(colon + 1));
        } catch (const std::exception&) { return std::nullopt; }
    }
    return std::nullopt;
}

/// The status file of the playback stream this process runs on an ALSA card, and its ring.
struct ProcPlaybackStream {
    std::filesystem::path m_status;
    int64_t m_ring = 0;
};

std::optional<ProcPlaybackStream> running_playback_stream() {
    const auto pid = static_cast<int64_t>(getpid());
    std::error_code error;
    for (const auto& card : std::filesystem::directory_iterator("/proc/asound", error)) {
        if (card.path().filename().string().rfind("card", 0) != 0) { continue; }
        for (const auto& pcm : std::filesystem::directory_iterator(card.path(), error)) {
            const std::string name = pcm.path().filename().string();
            if (name.rfind("pcm", 0) != 0 || name.back() != 'p') { continue; }
            for (const auto& sub : std::filesystem::directory_iterator(pcm.path(), error)) {
                const std::filesystem::path status = sub.path() / "status";
                std::ifstream in(status);
                const std::string text((std::istreambuf_iterator<char>(in)),
                                       std::istreambuf_iterator<char>());
                if (text.find("state: RUNNING") == std::string::npos ||
                    proc_asound_field(status, "owner_pid") != pid) {
                    continue;
                }
                const auto ring = proc_asound_field(sub.path() / "hw_params", "buffer_size");
                if (ring) { return ProcPlaybackStream{.m_status = status, .m_ring = *ring}; }
            }
        }
    }
    return std::nullopt;
}

}  // namespace
#endif

// The playback lead (#156) on a real ALSA card. miniaudio starts the playback PCM on an empty
// ring and never stops it, so without the lead the writes stay behind the hardware for the whole
// run (appl_ptr below hw_ptr in /proc/asound) and it plays stale frames; with it they are ahead,
// and the start's correction is no underrun. A playback and a duplex device in turn, raw hw:
// (exclusive) at 64-frame periods, playing silence. Wherever an ALSA card opens exclusive (the
// phonograph's Pi with its service stopped); TANH_TEST_ALSA_DEVICE picks the card by a part of
// its name, else the first:
//   TANH_TEST_ALSA_DEVICE=Scarlett test_audio_io --gtest_also_run_disabled_tests
//       --gtest_filter='HardwareTests.DISABLED_AlsaPlaybackWritesStayAheadOfTheHardware'
TEST(HardwareTests, DISABLED_AlsaPlaybackWritesStayAheadOfTheHardware) {
#if !defined(THL_PLATFORM_LINUX)
    GTEST_SKIP() << "ALSA and /proc/asound are Linux's";
#else
    using Role = AudioDeviceManager::DeviceRole;
    using Roles = AudioDeviceManager::DeviceRoles;
    const std::array backends{AudioBackend::Alsa};
    AudioDeviceManager manager(backends);
    if (!manager.backend()) { GTEST_SKIP() << "ALSA did not initialise"; }
    const char* const wanted = std::getenv("TANH_TEST_ALSA_DEVICE");
    const auto pick = [wanted](const std::vector<AudioDeviceInfo>& devices) {
        const auto it = std::find_if(devices.begin(), devices.end(), [wanted](const auto& d) {
            return wanted == nullptr || d.m_name.find(wanted) != std::string::npos;
        });
        return it == devices.end() ? std::optional<AudioDeviceInfo>{} : std::optional(*it);
    };
    const auto output = pick(manager.enumerate_output_devices());
    if (!output) {
        GTEST_SKIP() << "no ALSA playback device" << (wanted ? " like " : "")
                     << (wanted ? wanted : "");
    }
    const auto input = pick(manager.enumerate_input_devices());
    std::cout << "\nUsing output device: " << output->m_name << "\n";

    for (const Role role : {Role::Playback, Role::Duplex}) {
        const bool duplex = role == Role::Duplex;
        if (duplex && !input) {
            std::cout << "No matching capture device: no duplex\n";
            continue;
        }
        SCOPED_TRACE(duplex ? "duplex" : "playback");
        CountingCallback callback;
        if (duplex) {
            manager.add_duplex_callback(&callback);
        } else {
            manager.add_playback_callback(&callback);
        }
        ASSERT_TRUE(manager.initialise(duplex ? &*input : nullptr,
                                       &*output,
                                       48000,
                                       64,
                                       duplex ? 2 : 0,
                                       2,
                                       duplex ? Roles::Duplex : Roles::Playback,
                                       AudioDeviceManager::ShareMode::Exclusive));
        ASSERT_TRUE(duplex ? manager.start_duplex() : manager.start_playback());
        std::this_thread::sleep_for(std::chrono::milliseconds(300));  // past the start

        const std::optional<ProcPlaybackStream> stream = running_playback_stream();
        int64_t lowest = std::numeric_limits<int64_t>::max();
        int64_t highest = std::numeric_limits<int64_t>::min();
        int samples = 0;
        for (int i = 0; stream && i < 2000; ++i) {
            const auto hw = proc_asound_field(stream->m_status, "hw_ptr");
            const auto appl = proc_asound_field(stream->m_status, "appl_ptr");
            if (!hw || !appl) { continue; }
            lowest = std::min(lowest, *appl - *hw);
            highest = std::max(highest, *appl - *hw);
            ++samples;
        }
        const AudioDeviceManager::XrunCounts counts = manager.xrun_counts(role);
        if (duplex) {
            manager.stop_duplex();
            manager.remove_duplex_callback(&callback);
        } else {
            manager.stop_playback();
            manager.remove_playback_callback(&callback);
        }
        ASSERT_TRUE(stream) << "no running playback stream of this process in /proc/asound";
        ASSERT_GT(samples, 0);
        std::cout << (duplex ? "Duplex" : "Playback") << ": ring " << stream->m_ring
                  << ", appl_ptr - hw_ptr " << lowest << " ... " << highest << " over " << samples
                  << " samples, " << counts.m_underruns << " underruns\n";
        EXPECT_GT(lowest, 0) << "the writes fell behind the hardware";
        EXPECT_EQ(counts.m_underruns, 0u) << "the start's correction counted as an underrun";
    }
#endif
}

// =============================================================================
// AudioFileSink Tests
// =============================================================================

TEST(AudioFileSink, DefaultConstruction) {
    AudioFileSink sink;
    EXPECT_FALSE(sink.is_open());
    EXPECT_FALSE(sink.is_recording());
    EXPECT_EQ(sink.get_frames_written(), 0);
}

TEST(AudioFileSink, CloseWithoutOpen) {
    AudioFileSink sink;
    sink.close_file();
    EXPECT_FALSE(sink.is_open());
}

TEST(AudioFileSink, StartRecordingWithoutOpen) {
    AudioFileSink sink;
    sink.start_recording();
    EXPECT_FALSE(sink.is_recording());
}

TEST(AudioFileSink, StopRecordingWithoutStart) {
    AudioFileSink sink;
    sink.stop_recording();
    EXPECT_FALSE(sink.is_recording());
}

TEST(AudioFileSink, ProcessWithoutOpen) {
    AudioFileSink sink;

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 2;
    std::array<float, k_frame_count * k_num_channels> output{};
    std::array<float, k_frame_count * k_num_channels> input{};

    sink.process(output.data(), input.data(), k_frame_count, k_num_channels, 0);
    EXPECT_EQ(sink.get_frames_written(), 0);
}

TEST(AudioFileSink, OpenAndCloseFile) {
    AudioFileSink sink;

    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_audio_sink.wav";

    bool opened = sink.open_file(test_file.string(), 2, 48000);
    EXPECT_TRUE(opened);
    EXPECT_TRUE(sink.is_open());
    EXPECT_FALSE(sink.is_recording());

    sink.close_file();
    EXPECT_FALSE(sink.is_open());

    std::filesystem::remove(test_file);
}

TEST(AudioFileSink, RecordingStateToggle) {
    AudioFileSink sink;

    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_audio_sink_toggle.wav";

    ASSERT_TRUE(sink.open_file(test_file.string(), 2, 48000));

    EXPECT_FALSE(sink.is_recording());
    sink.start_recording();
    EXPECT_TRUE(sink.is_recording());
    sink.stop_recording();
    EXPECT_FALSE(sink.is_recording());

    sink.close_file();
    std::filesystem::remove(test_file);
}

TEST(AudioFileSink, WriteFrames) {
    AudioFileSink sink;

    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_audio_sink_write.wav";

    ASSERT_TRUE(sink.open_file(test_file.string(), 2, 48000));
    sink.start_recording();

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 2;
    std::array<float, k_frame_count * k_num_channels> output{};
    std::array<float, k_frame_count * k_num_channels> input{};

    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        input[i] = static_cast<float>(i) / static_cast<float>(k_frame_count * k_num_channels);
    }

    sink.process(output.data(), input.data(), k_frame_count, k_num_channels, 0);
    EXPECT_EQ(sink.get_frames_written(), k_frame_count);

    sink.process(output.data(), input.data(), k_frame_count, k_num_channels, 0);
    EXPECT_EQ(sink.get_frames_written(), k_frame_count * 2);

    sink.close_file();
    EXPECT_TRUE(std::filesystem::exists(test_file));
    std::filesystem::remove(test_file);
}

TEST(AudioFileSink, RejectMismatchedInputChannels) {
    AudioFileSink sink;

    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_audio_sink_channel_mismatch.wav";

    ASSERT_TRUE(sink.open_file(test_file.string(), 2, 48000));
    sink.start_recording();

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_input_channels = 1;
    std::array<float, k_frame_count * 2> output{};
    std::array<float, k_frame_count * k_input_channels> input{};

    sink.process(output.data(), input.data(), k_frame_count, k_input_channels, 0);
    EXPECT_EQ(sink.get_frames_written(), 0);

    sink.close_file();
    std::filesystem::remove(test_file);
}

TEST(AudioFileSink, ReleaseResources) {
    AudioFileSink sink;

    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_audio_sink_release.wav";

    ASSERT_TRUE(sink.open_file(test_file.string(), 2, 48000));
    sink.start_recording();

    sink.release_resources();
    EXPECT_FALSE(sink.is_open());
    EXPECT_FALSE(sink.is_recording());

    std::filesystem::remove(test_file);
}

// =============================================================================
// AudioPlayerSource Tests
// =============================================================================

// =============================================================================
// AudioFileLoader Tests
// =============================================================================

// Disabled: intermittently aborts during teardown in the underlying backend
// after the assertion passes on this platform.
TEST(AudioFileLoader, LoadFromFileNonExistent) {
    thl::audio_io::AudioFileLoader loader;
    auto buffer = loader.load_from_file("/nonexistent/path/audio.wav", 48000, 2);
    EXPECT_TRUE(buffer.empty());
}

TEST(AudioFileLoader, LoadFromFileEmptyPath) {
    thl::audio_io::AudioFileLoader loader;
    auto buffer = loader.load_from_file("", 48000, 2);
    EXPECT_TRUE(buffer.empty());
}

TEST(AudioFileLoader, LoadFromMemoryNullData) {
    thl::audio_io::AudioFileLoader loader;
    auto buffer = loader.load_from_memory(nullptr, 0, 48000, 2);
    EXPECT_TRUE(buffer.empty());
}

TEST(AudioFileLoader, LoadFromMemoryZeroSize) {
    thl::audio_io::AudioFileLoader loader;
    std::array<uint8_t, 1> data{0};
    auto buffer = loader.load_from_memory(data.data(), 0, 48000, 2);
    EXPECT_TRUE(buffer.empty());
}

TEST(AudioFileLoader, LoadDataSourceFromFileNonExistent) {
    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_file("/nonexistent/path/audio.wav", 48000, 2);
    EXPECT_FALSE(ds.is_valid());
}

TEST(AudioFileLoader, LoadDataSourceFromFileEmptyPath) {
    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_file("", 48000, 2);
    EXPECT_FALSE(ds.is_valid());
}

TEST(AudioFileLoader, RoundTripRecordAndLoad) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_loader_roundtrip.wav";

    constexpr size_t k_frame_count = 512;
    constexpr size_t k_num_channels = 2;
    constexpr size_t k_sample_rate = 48000;

    std::array<float, k_frame_count * k_num_channels> source_data{};
    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        source_data[i] = std::sin(static_cast<float>(i) * 0.05f) * 0.5f;
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count * k_num_channels> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    thl::audio_io::AudioFileLoader loader;
    auto buffer = loader.load_from_file(test_file.string(), k_sample_rate, k_num_channels);
    EXPECT_FALSE(buffer.empty());
    EXPECT_EQ(buffer.get_num_channels(), k_num_channels);
    EXPECT_EQ(buffer.get_num_samples(), k_frame_count);
    EXPECT_DOUBLE_EQ(buffer.get_sample_rate(), static_cast<double>(k_sample_rate));

    for (size_t ch = 0; ch < k_num_channels; ++ch) {
        const float* ptr = buffer.get_read_pointer(ch);
        for (size_t f = 0; f < k_frame_count; ++f) {
            EXPECT_FLOAT_EQ(ptr[f], source_data[f * k_num_channels + ch])
                << "Mismatch at ch=" << ch << " frame=" << f;
        }
    }

    std::filesystem::remove(test_file);
}

TEST(AudioFileWriter, RoundTripTwoChannelWav) {
    const std::filesystem::path test_file =
        std::filesystem::temp_directory_path() / "test_writer_roundtrip.wav";

    constexpr size_t k_frame_count = 5000;
    constexpr size_t k_num_channels = 2;
    constexpr double k_sample_rate = 48000.0;

    core::BufferF source(k_num_channels, k_frame_count);
    for (size_t ch = 0; ch < k_num_channels; ++ch) {
        for (size_t f = 0; f < k_frame_count; ++f) {
            source.set_sample(ch, f, std::sin(static_cast<float>(f * (ch + 1)) * 0.01f) * 0.5f);
        }
    }

    thl::audio_io::AudioFileWriter writer;
    ASSERT_TRUE(writer.write_to_file(test_file.string(), source, k_sample_rate));

    thl::audio_io::AudioFileLoader loader;
    auto loaded = loader.load_from_file(test_file.string());
    std::filesystem::remove(test_file);

    ASSERT_EQ(loaded.get_num_channels(), k_num_channels);
    ASSERT_EQ(loaded.get_num_samples(), k_frame_count);
    EXPECT_DOUBLE_EQ(loaded.get_sample_rate(), k_sample_rate);
    for (size_t ch = 0; ch < k_num_channels; ++ch) {
        for (size_t f = 0; f < k_frame_count; ++f) {
            ASSERT_NEAR(loaded.get_sample(ch, f), source.get_sample(ch, f), 1e-6f)
                << "ch=" << ch << " frame=" << f;
        }
    }
}

TEST(AudioFileWriter, FailedExportKeepsExistingFile) {
    const std::filesystem::path test_file =
        std::filesystem::temp_directory_path() / "test_writer_keeps_existing.flac";
    const std::string original_bytes = "original";
    { std::ofstream(test_file, std::ios::binary) << original_bytes; }

    core::BufferF source(2, 16);
    thl::audio_io::AudioFileWriter writer;
    EXPECT_FALSE(
        writer.write_to_file(test_file.string(), source, 48000.0, AudioEncodingFormat::FLAC));

    std::ifstream reader(test_file, std::ios::binary);
    const std::string remaining_bytes{std::istreambuf_iterator<char>(reader), {}};
    reader.close();
    std::filesystem::remove(test_file);
    EXPECT_EQ(remaining_bytes, original_bytes);
}

TEST(AudioFileWriter, RejectsUnrepresentableInputsWithoutCreatingFile) {
    const std::filesystem::path test_file =
        std::filesystem::temp_directory_path() / "test_writer_rejects.wav";
    std::filesystem::remove(test_file);

    core::BufferF source(2, 16);
    thl::audio_io::AudioFileWriter writer;
    for (const double sample_rate : {0.0,
                                     std::numeric_limits<double>::quiet_NaN(),
                                     std::numeric_limits<double>::infinity(),
                                     384000.5}) {
        EXPECT_FALSE(writer.write_to_file(test_file.string(), source, sample_rate))
            << "sample_rate=" << sample_rate;
    }

    constexpr size_t k_num_channels = 16;
    constexpr size_t k_frames_over_riff_limit = 48000 * 60 * 24;
    std::array<const float*, k_num_channels> channels{};
    channels.fill(source.get_read_pointer(0));
    const core::ConstBufferView too_long(channels.data(), k_num_channels, k_frames_over_riff_limit);
    EXPECT_FALSE(writer.write_to_file(test_file.string(), too_long, 48000.0));

    EXPECT_FALSE(std::filesystem::exists(test_file));
}

TEST(AudioFileWriter, HighestSupportedSampleRateReadsBack) {
    const std::filesystem::path test_file =
        std::filesystem::temp_directory_path() / "test_writer_max_rate.wav";
    constexpr double k_max_sample_rate = 384000.0;

    core::BufferF source(1, 64);
    thl::audio_io::AudioFileWriter writer;
    ASSERT_TRUE(writer.write_to_file(test_file.string(), source, k_max_sample_rate));

    thl::audio_io::AudioFileLoader loader;
    const auto loaded = loader.load_from_file(test_file.string());
    std::filesystem::remove(test_file);
    EXPECT_EQ(loaded.get_num_samples(), 64u);
    EXPECT_DOUBLE_EQ(loaded.get_sample_rate(), k_max_sample_rate);
}

#ifndef _WIN32
std::filesystem::path make_unique_temp_directory() {
    std::string pattern = (std::filesystem::temp_directory_path() / "tanh_writer_XXXXXX").string();
    if (mkdtemp(pattern.data()) == nullptr) { return {}; }
    return pattern;
}

TEST(AudioFileWriter, AcceptsDestinationNameNearFilesystemLimit) {
    const std::filesystem::path directory = make_unique_temp_directory();
    ASSERT_FALSE(directory.empty());
    const std::filesystem::path destination = directory / (std::string(240, 'a') + ".wav");

    core::BufferF source(1, 16);
    thl::audio_io::AudioFileWriter writer;
    const bool written = writer.write_to_file(destination.string(), source, 48000.0);
    const bool exists = std::filesystem::exists(destination);
    std::filesystem::remove_all(directory);

    EXPECT_TRUE(written);
    EXPECT_TRUE(exists);
}

TEST(AudioFileWriter, DoesNotFollowSymlinkAtStagingPath) {
    const std::filesystem::path directory = make_unique_temp_directory();
    ASSERT_FALSE(directory.empty());
    const std::filesystem::path unrelated = directory / "unrelated.txt";
    const std::filesystem::path destination = directory / "export.wav";
    const std::string unrelated_bytes = "unrelated";
    { std::ofstream(unrelated, std::ios::binary) << unrelated_bytes; }
    std::filesystem::create_symlink(unrelated, directory / "export.wav.partial");

    core::BufferF source(1, 16);
    thl::audio_io::AudioFileWriter writer;
    EXPECT_TRUE(writer.write_to_file(destination.string(), source, 48000.0));

    std::ifstream reader(unrelated, std::ios::binary);
    const std::string remaining_bytes{std::istreambuf_iterator<char>(reader), {}};
    reader.close();
    const bool destination_is_regular_file =
        std::filesystem::is_regular_file(std::filesystem::symlink_status(destination));
    const auto entry_count = std::distance(std::filesystem::directory_iterator(directory),
                                           std::filesystem::directory_iterator{});
    std::filesystem::remove_all(directory);

    EXPECT_EQ(remaining_bytes, unrelated_bytes);
    EXPECT_TRUE(destination_is_regular_file);
    EXPECT_EQ(entry_count, 3) << "a staging file was left behind";
}

TEST(AudioFileWriter, ReportsFailureWhenHeaderCannotBeWritten) {
    const std::filesystem::path test_file =
        std::filesystem::temp_directory_path() / "test_writer_size_limit.wav";
    std::filesystem::remove(test_file);

    core::BufferF source(1, 1);
    thl::audio_io::AudioFileWriter writer;

    rlimit original_limit{};
    ASSERT_EQ(getrlimit(RLIMIT_FSIZE, &original_limit), 0);
    rlimit tiny_limit = original_limit;
    tiny_limit.rlim_cur = 32;
    const auto previous_handler = std::signal(SIGXFSZ, SIG_IGN);
    ASSERT_EQ(setrlimit(RLIMIT_FSIZE, &tiny_limit), 0);

    const bool written = writer.write_to_file(test_file.string(), source, 48000.0);

    setrlimit(RLIMIT_FSIZE, &original_limit);
    std::signal(SIGXFSZ, previous_handler);

    EXPECT_FALSE(written);
    EXPECT_FALSE(std::filesystem::exists(test_file));
}
#endif

TEST(AudioFileLoader, RoundTripDataSource) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_loader_ds_roundtrip.wav";

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 2;
    constexpr size_t k_sample_rate = 48000;

    std::array<float, k_frame_count * k_num_channels> source_data{};
    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        source_data[i] = static_cast<float>(i) / static_cast<float>(k_frame_count * k_num_channels);
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count * k_num_channels> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    {
        thl::audio_io::AudioFileLoader loader;
        auto ds =
            loader.load_data_source_from_file(test_file.string(), k_sample_rate, k_num_channels);
        ASSERT_TRUE(ds.is_valid());
        EXPECT_EQ(ds.get_channel_count(), k_num_channels);
        EXPECT_EQ(ds.get_sample_rate(), k_sample_rate);
        EXPECT_EQ(ds.get_total_frames(), k_frame_count);
        EXPECT_EQ(ds.get_cursor(), 0u);

        std::array<float, k_frame_count * k_num_channels> read_buf{};
        uint64_t frames_read = ds.read_pcm_frames(read_buf.data(), k_frame_count);
        EXPECT_EQ(frames_read, k_frame_count);
        EXPECT_EQ(ds.get_cursor(), k_frame_count);

        for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
            EXPECT_FLOAT_EQ(read_buf[i], source_data[i]) << "Mismatch at interleaved index " << i;
        }
    }

    std::filesystem::remove(test_file);
}

// =============================================================================
// DataSource Tests
// =============================================================================

TEST(DataSource, InvalidDataSourceDefaults) {
    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_file("", 48000, 2);
    EXPECT_FALSE(ds.is_valid());
    EXPECT_EQ(ds.get_channel_count(), 0u);
    EXPECT_EQ(ds.get_sample_rate(), 0u);
    EXPECT_EQ(ds.get_total_frames(), 0u);
    EXPECT_EQ(ds.get_cursor(), 0u);
    EXPECT_EQ(ds.read_pcm_frames(nullptr, 0), 0u);
    EXPECT_FALSE(ds.seek(0));
}

TEST(DataSource, MoveConstruction) {
    thl::audio_io::AudioFileLoader loader;
    auto ds1 = loader.load_data_source_from_file("", 48000, 2);
    auto ds2 = std::move(ds1);
    EXPECT_FALSE(ds2.is_valid());
}

TEST(DataSource, SequentialRead) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_seq.wav";

    constexpr size_t k_frame_count = 512;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};
    for (size_t i = 0; i < k_frame_count; ++i) {
        source_data[i] = static_cast<float>(i) / static_cast<float>(k_frame_count);
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    {
        thl::audio_io::AudioFileLoader loader;
        auto ds =
            loader.load_data_source_from_file(test_file.string(), k_sample_rate, k_num_channels);
        ASSERT_TRUE(ds.is_valid());
        EXPECT_EQ(ds.get_cursor(), 0u);

        constexpr uint64_t k_chunk_size = 128;
        std::array<float, k_chunk_size> read_buf{};
        uint64_t total_read = 0;

        for (int chunk = 0; chunk < 4; ++chunk) {
            uint64_t frames_read = ds.read_pcm_frames(read_buf.data(), k_chunk_size);
            EXPECT_EQ(frames_read, k_chunk_size);

            for (uint64_t i = 0; i < frames_read; ++i) {
                EXPECT_FLOAT_EQ(read_buf[i], source_data[total_read + i])
                    << "Mismatch at frame " << (total_read + i);
            }
            total_read += frames_read;
        }

        EXPECT_EQ(total_read, k_frame_count);
        EXPECT_EQ(ds.get_cursor(), k_frame_count);
    }

    std::filesystem::remove(test_file);
}

TEST(DataSource, SeekUpdatesPosition) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_seek.wav";

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    {
        thl::audio_io::AudioFileLoader loader;
        auto ds =
            loader.load_data_source_from_file(test_file.string(), k_sample_rate, k_num_channels);
        ASSERT_TRUE(ds.is_valid());

        EXPECT_TRUE(ds.seek(64));
        EXPECT_EQ(ds.get_cursor(), 64u);

        EXPECT_TRUE(ds.seek(0));
        EXPECT_EQ(ds.get_cursor(), 0u);
    }

    std::filesystem::remove(test_file);
}

TEST(DataSource, ReadBeyondEnd) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_eof.wav";

    constexpr size_t k_frame_count = 64;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};
    source_data[0] = 0.5f;

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    {
        thl::audio_io::AudioFileLoader loader;
        auto ds =
            loader.load_data_source_from_file(test_file.string(), k_sample_rate, k_num_channels);
        ASSERT_TRUE(ds.is_valid());

        std::array<float, k_frame_count * 2> read_buf{};
        uint64_t frames_read = ds.read_pcm_frames(read_buf.data(), k_frame_count * 2);
        EXPECT_EQ(frames_read, k_frame_count);
    }

    std::filesystem::remove(test_file);
}

// =============================================================================
// AudioPlayerSource Tests
// =============================================================================

TEST(AudioPlayerSource, DefaultConstruction) {
    AudioPlayerSource player;
    EXPECT_FALSE(player.is_loaded());
    EXPECT_FALSE(player.is_playing());
    EXPECT_EQ(player.get_current_frame(), 0);
    EXPECT_EQ(player.get_total_frames(), 0);
}

TEST(AudioPlayerSource, UnloadWithoutLoad) {
    AudioPlayerSource player;
    player.unload_file();
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, PlayWithoutLoad) {
    AudioPlayerSource player;
    player.play();
    EXPECT_FALSE(player.is_playing());
}

TEST(AudioPlayerSource, PauseWithoutLoad) {
    AudioPlayerSource player;
    player.pause();
    EXPECT_FALSE(player.is_playing());
}

TEST(AudioPlayerSource, StopWithoutLoad) {
    AudioPlayerSource player;
    player.stop();
    EXPECT_FALSE(player.is_playing());
}

TEST(AudioPlayerSource, SeekWithoutLoad) {
    AudioPlayerSource player;
    player.seek_to_frame(100);
    EXPECT_EQ(player.get_current_frame(), 0);
}

TEST(AudioPlayerSource, ProcessWithoutLoad) {
    AudioPlayerSource player;

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 2;
    std::array<float, k_frame_count * k_num_channels> output{};
    std::array<float, k_frame_count * k_num_channels> input{};

    for (auto& sample : output) { sample = 1.0f; }

    player.process(output.data(), input.data(), k_frame_count, 0, k_num_channels);

    for (const auto& sample : output) { EXPECT_FLOAT_EQ(sample, 1.0f); }
}

TEST(AudioPlayerSource, LoadNonExistentFile) {
    AudioPlayerSource player;
    bool loaded = player.load_file("/nonexistent/path/audio.wav", 2, 48000);
    EXPECT_FALSE(loaded);
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, SetFinishedCallback) {
    AudioPlayerSource player;
    bool callback_called = false;

    player.set_finished_callback([&callback_called]() { callback_called = true; });

    EXPECT_FALSE(callback_called);
}

TEST(AudioPlayerSource, ReleaseResources) {
    AudioPlayerSource player;
    player.release_resources();
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, ProcessRejectsOutputChannelMismatch) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_channel_mismatch.wav";

    constexpr size_t k_frame_count = 128;
    constexpr size_t k_write_channels = 2;
    constexpr size_t k_sample_rate = 48000;
    std::array<float, k_frame_count * k_write_channels> source_data{};
    source_data[0] = 0.25f;

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_write_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count * k_write_channels> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_write_channels, 0);
        sink.close_file();
    }

    AudioPlayerSource player;
    ASSERT_TRUE(player.load_file(test_file.string(), k_write_channels, k_sample_rate));
    player.play();

    std::array<float, k_frame_count> output{};
    for (auto& sample : output) { sample = 1.0f; }
    std::array<float, k_frame_count> input{};

    player.process(output.data(), input.data(), k_frame_count, 0, 1);

    for (const auto& sample : output) { EXPECT_FLOAT_EQ(sample, 1.0f); }

    player.unload_file();
    std::filesystem::remove(test_file);
}

TEST(AudioPlayerSource, StopFrameEndsPlaybackWithFadeAndFinishedCallback) {
    // A DC file of 1024 frames; a stop frame at 600 must play 600 frames,
    // fade the last 64 of them, silence the rest, and fire the callback.
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_stop_frame.wav";

    constexpr size_t k_frame_count = 1024;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 48000;
    constexpr uint64_t k_stop = 600;
    constexpr uint32_t k_fade = 64;

    std::array<float, k_frame_count> original_data{};
    original_data.fill(0.5f);
    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> output{};
        sink.process(output.data(), original_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    AudioPlayerSource player;
    ASSERT_TRUE(player.load_file(test_file.string(), k_num_channels, k_sample_rate));
    player.set_fade_enabled(false);
    int finished = 0;
    player.set_finished_callback([&finished]() { ++finished; });
    player.set_stop_frame(k_stop);
    player.play();

    std::array<float, k_frame_count> played{};
    std::array<float, k_frame_count> input{};
    player.process(played.data(), input.data(), k_frame_count, 0, k_num_channels);

    for (size_t i = 0; i < k_stop - k_fade; ++i) { ASSERT_FLOAT_EQ(played[i], 0.5f) << i; }
    // Fade: ramps by distance to the stop frame, silent from it on.
    for (size_t i = k_stop - k_fade; i < k_stop; ++i) {
        float const expected = 0.5f * static_cast<float>(k_stop - i) / static_cast<float>(k_fade);
        ASSERT_NEAR(played[i], expected, 1e-4f) << i;
    }
    for (size_t i = k_stop; i < k_frame_count; ++i) { ASSERT_FLOAT_EQ(played[i], 0.0f) << i; }
    EXPECT_FALSE(player.is_playing());
    EXPECT_EQ(finished, 1);

    // Reaching the frame cleared it.
    EXPECT_EQ(player.get_stop_frame(), 0u);

    // A reload clears the stop frame.
    ASSERT_TRUE(player.load_file(test_file.string(), k_num_channels, k_sample_rate));
    EXPECT_EQ(player.get_stop_frame(), 0u);
    player.unload_file();
    std::filesystem::remove(test_file);
}

TEST(AudioPlayerSource, SeekIntoAStreamedFilePlaysOnInsteadOfFinishing) {
    // Files stream: right after a seek, reads return nothing while the new
    // position decodes. That silence is not the end of the file — the player
    // keeps going and plays [seek, stop) in full, then finishes once.
    std::filesystem::path test_file =
        std::filesystem::temp_directory_path() / "test_player_seek_stream.wav";

    constexpr size_t k_frame_count = 48000;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 48000;
    constexpr uint64_t k_seek = 12000;
    constexpr uint64_t k_stop = 24000;
    constexpr uint32_t k_block = 512;

    std::vector<float> original_data(k_frame_count, 0.5f);
    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::vector<float> output(k_frame_count);
        sink.process(output.data(), original_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    AudioPlayerSource player;
    ASSERT_TRUE(player.load_file(test_file.string(), k_num_channels, k_sample_rate));
    player.set_fade_enabled(false);
    int finished = 0;
    player.set_finished_callback([&finished]() { ++finished; });
    player.seek_to_frame(k_seek);
    player.set_stop_frame(k_stop);
    player.play();

    std::array<float, k_block> played{};
    std::array<float, k_block> input{};
    size_t audible = 0;
    for (int i = 0; i < 20000 && finished == 0; ++i) {
        played.fill(0.0f);
        player.process(played.data(), input.data(), k_block, 0, k_num_channels);
        for (float v : played) {
            if (v > 0.25f) { ++audible; }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    EXPECT_EQ(finished, 1);
    EXPECT_FALSE(player.is_playing());
    // The stop fade (64 frames) dips half of its frames under the threshold.
    EXPECT_NEAR(static_cast<double>(audible),
                static_cast<double>(k_stop - k_seek),
                AudioPlayerSource::k_fade_samples);

    player.unload_file();
    std::filesystem::remove(test_file);
}

TEST(AudioPlayerSource, StopFrameFadeIsWholeAcrossSmallBlocks) {
    // 32-frame blocks: the 64-frame fade before the stop frame spans two
    // blocks and must still ramp by distance, not be cut to the last block.
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_stop_frame_blocks.wav";
    constexpr size_t k_frame_count = 1024;
    constexpr size_t k_sample_rate = 48000;
    constexpr uint64_t k_stop = 600;
    constexpr uint32_t k_fade = 64;
    constexpr uint32_t k_block = 32;

    std::array<float, k_frame_count> original_data{};
    original_data.fill(0.5f);
    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), 1, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> output{};
        sink.process(output.data(), original_data.data(), k_frame_count, 1, 0);
        sink.close_file();
    }

    AudioPlayerSource player;
    ASSERT_TRUE(player.load_file(test_file.string(), 1, k_sample_rate));
    player.set_fade_enabled(false);
    int finished = 0;
    player.set_finished_callback([&finished]() { ++finished; });
    player.set_stop_frame(k_stop);
    player.play();

    std::vector<float> played;
    std::array<float, k_block> block{};
    std::array<float, k_block> input{};
    while (player.is_playing() && played.size() < k_frame_count) {
        block.fill(0.0f);
        player.process(block.data(), input.data(), k_block, 0, 1);
        played.insert(played.end(), block.begin(), block.end());
    }
    ASSERT_GE(played.size(), k_stop);
    for (size_t i = 0; i < k_stop - k_fade; ++i) { ASSERT_FLOAT_EQ(played[i], 0.5f) << i; }
    for (size_t i = k_stop - k_fade; i < k_stop; ++i) {
        float const expected = 0.5f * static_cast<float>(k_stop - i) / static_cast<float>(k_fade);
        ASSERT_NEAR(played[i], expected, 1e-4f) << i;
    }
    for (size_t i = k_stop; i < played.size(); ++i) { ASSERT_FLOAT_EQ(played[i], 0.0f) << i; }
    EXPECT_EQ(finished, 1);

    // Reaching the frame cleared it: play() again continues from where the
    // hit left the cursor, with audio, and does not finish again on the spot.
    EXPECT_EQ(player.get_stop_frame(), 0u);
    player.play();
    block.fill(0.0f);
    player.process(block.data(), input.data(), k_block, 0, 1);
    EXPECT_EQ(finished, 1);
    EXPECT_FLOAT_EQ(block[k_block - 1], 0.5f);
    player.unload_file();
    std::filesystem::remove(test_file);
}

// Integration test: record and play back
TEST(AudioFileIntegration, RecordAndPlayback) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_record_playback.wav";

    constexpr size_t k_frame_count = 1024;
    constexpr size_t k_num_channels = 2;
    constexpr size_t k_sample_rate = 48000;

    std::array<float, k_frame_count * k_num_channels> original_data{};
    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        original_data[i] = std::sin(static_cast<float>(i) * 0.1f) * 0.5f;
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();

        std::array<float, k_frame_count * k_num_channels> output{};
        sink.process(output.data(), original_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    ASSERT_TRUE(std::filesystem::exists(test_file));

    {
        AudioPlayerSource player;
        ASSERT_TRUE(player.load_file(test_file.string(), k_num_channels, k_sample_rate));
        EXPECT_TRUE(player.is_loaded());
        EXPECT_EQ(player.get_total_frames(), k_frame_count);
        EXPECT_EQ(player.get_current_frame(), 0);

        player.set_fade_enabled(false);
        player.play();
        EXPECT_TRUE(player.is_playing());

        std::array<float, k_frame_count * k_num_channels> played_data{};
        std::array<float, k_frame_count * k_num_channels> input{};

        player.process(played_data.data(), input.data(), k_frame_count, 0, k_num_channels);

        for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
            EXPECT_FLOAT_EQ(played_data[i], original_data[i]) << "Mismatch at sample " << i;
        }

        player.unload_file();
        EXPECT_FALSE(player.is_loaded());
    }

    std::filesystem::remove(test_file);
}

// =============================================================================
// load_data_source_from_memory Tests
// =============================================================================

namespace {

std::vector<uint8_t> read_file_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) { return {}; }
    auto size = file.tellg();
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    return bytes;
}

}  // namespace

TEST(AudioFileLoader, LoadDataSourceFromMemoryNullData) {
    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_memory(nullptr, 0, 48000, 2);
    EXPECT_FALSE(ds.is_valid());
}

TEST(AudioFileLoader, LoadDataSourceFromMemoryZeroSize) {
    thl::audio_io::AudioFileLoader loader;
    std::array<uint8_t, 1> data{0};
    auto ds = loader.load_data_source_from_memory(data.data(), 0, 48000, 2);
    EXPECT_FALSE(ds.is_valid());
}

// Disabled: currently passes assertions but intermittently aborts during
// teardown in the underlying audio/memory backend on this platform.
TEST(AudioFileLoader, LoadDataSourceFromMemoryInvalidData) {
    thl::audio_io::AudioFileLoader loader;
    std::array<uint8_t, 4> garbage{0xDE, 0xAD, 0xBE, 0xEF};
    auto ds = loader.load_data_source_from_memory(garbage.data(), garbage.size(), 48000, 2);
    EXPECT_FALSE(ds.is_valid());
}

TEST(AudioFileLoader, LoadDataSourceFromMemoryRoundTrip) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_from_memory_roundtrip.wav";

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 2;
    constexpr size_t k_sample_rate = 48000;

    std::array<float, k_frame_count * k_num_channels> source_data{};
    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        source_data[i] = static_cast<float>(i) / static_cast<float>(k_frame_count * k_num_channels);
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count * k_num_channels> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_memory(wav_bytes.data(),
                                                  wav_bytes.size(),
                                                  k_sample_rate,
                                                  k_num_channels);
    ASSERT_TRUE(ds.is_valid());
    EXPECT_EQ(ds.get_channel_count(), k_num_channels);
    EXPECT_EQ(ds.get_sample_rate(), k_sample_rate);
    EXPECT_EQ(ds.get_total_frames(), k_frame_count);
    EXPECT_EQ(ds.get_cursor(), 0u);

    std::array<float, k_frame_count * k_num_channels> read_buf{};
    uint64_t frames_read = ds.read_pcm_frames(read_buf.data(), k_frame_count);
    EXPECT_EQ(frames_read, k_frame_count);
    EXPECT_EQ(ds.get_cursor(), k_frame_count);

    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        EXPECT_FLOAT_EQ(read_buf[i], source_data[i]) << "Mismatch at interleaved index " << i;
    }
}

TEST(AudioFileLoader, LoadDataSourceFromMemorySeek) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_mem_seek.wav";

    constexpr size_t k_frame_count = 256;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};
    for (size_t i = 0; i < k_frame_count; ++i) {
        source_data[i] = static_cast<float>(i) / static_cast<float>(k_frame_count);
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_memory(wav_bytes.data(),
                                                  wav_bytes.size(),
                                                  k_sample_rate,
                                                  k_num_channels);
    ASSERT_TRUE(ds.is_valid());

    EXPECT_TRUE(ds.seek(128));
    EXPECT_EQ(ds.get_cursor(), 128u);

    std::array<float, 128> read_buf{};
    uint64_t frames_read = ds.read_pcm_frames(read_buf.data(), 128);
    EXPECT_EQ(frames_read, 128u);

    for (uint32_t i = 0; i < 128; ++i) {
        EXPECT_FLOAT_EQ(read_buf[i], source_data[128 + i]) << "Mismatch at frame " << (128 + i);
    }

    EXPECT_TRUE(ds.seek(0));
    EXPECT_EQ(ds.get_cursor(), 0u);
}

TEST(AudioFileLoader, LoadDataSourceFromMemorySequentialRead) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_mem_seq.wav";

    constexpr size_t k_frame_count = 512;
    constexpr size_t k_num_channels = 1;
    constexpr size_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};
    for (size_t i = 0; i < k_frame_count; ++i) {
        source_data[i] = std::sin(static_cast<float>(i) * 0.1f) * 0.5f;
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_memory(wav_bytes.data(),
                                                  wav_bytes.size(),
                                                  k_sample_rate,
                                                  k_num_channels);
    ASSERT_TRUE(ds.is_valid());

    constexpr uint64_t k_chunk_size = 128;
    std::array<float, k_chunk_size> read_buf{};
    uint64_t total_read = 0;

    for (int chunk = 0; chunk < 4; ++chunk) {
        uint64_t frames_read = ds.read_pcm_frames(read_buf.data(), k_chunk_size);
        EXPECT_EQ(frames_read, k_chunk_size);

        for (uint64_t i = 0; i < frames_read; ++i) {
            EXPECT_FLOAT_EQ(read_buf[i], source_data[total_read + i])
                << "Mismatch at frame " << (total_read + i);
        }
        total_read += frames_read;
    }

    EXPECT_EQ(total_read, k_frame_count);
}

TEST(AudioFileLoader, LoadDataSourceFromMemoryNativeFormat) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_ds_mem_native.wav";

    constexpr size_t k_frame_count = 128;
    constexpr size_t k_num_channels = 2;
    constexpr size_t k_sample_rate = 44100;

    std::array<float, k_frame_count * k_num_channels> source_data{};
    for (auto& val : source_data) { val = 0.25f; }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count * k_num_channels> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    thl::audio_io::AudioFileLoader loader;
    auto ds = loader.load_data_source_from_memory(wav_bytes.data(), wav_bytes.size());
    ASSERT_TRUE(ds.is_valid());
    EXPECT_EQ(ds.get_channel_count(), k_num_channels);
    EXPECT_EQ(ds.get_sample_rate(), k_sample_rate);
    EXPECT_EQ(ds.get_total_frames(), k_frame_count);
}

// =============================================================================
// AudioPlayerSource::loadFromMemory Tests
// =============================================================================

TEST(AudioPlayerSource, LoadFromMemoryNullData) {
    AudioPlayerSource player;
    bool loaded = player.load_from_memory(nullptr, 0, 2, 48000);
    EXPECT_FALSE(loaded);
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, LoadFromMemoryZeroSize) {
    AudioPlayerSource player;
    std::array<uint8_t, 1> data{0};
    bool loaded = player.load_from_memory(data.data(), 0, 2, 48000);
    EXPECT_FALSE(loaded);
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, LoadFromMemoryZeroChannels) {
    AudioPlayerSource player;
    std::array<uint8_t, 1> data{0};
    bool loaded = player.load_from_memory(data.data(), 1, 0, 48000);
    EXPECT_FALSE(loaded);
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, LoadFromMemoryZeroSampleRate) {
    AudioPlayerSource player;
    std::array<uint8_t, 1> data{0};
    bool loaded = player.load_from_memory(data.data(), 1, 2, 0);
    EXPECT_FALSE(loaded);
    EXPECT_FALSE(player.is_loaded());
}

// Disabled: currently passes assertions but intermittently aborts during
// teardown in the underlying audio/memory backend on this platform.
TEST(AudioPlayerSource, LoadFromMemoryInvalidData) {
    AudioPlayerSource player;
    std::array<uint8_t, 4> garbage{0xDE, 0xAD, 0xBE, 0xEF};
    bool loaded = player.load_from_memory(garbage.data(), garbage.size(), 2, 48000);
    EXPECT_FALSE(loaded);
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, LoadFromMemoryAndPlayback) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_from_memory.wav";

    constexpr size_t k_frame_count = 512;
    constexpr size_t k_num_channels = 2;
    constexpr size_t k_sample_rate = 48000;

    std::array<float, k_frame_count * k_num_channels> original_data{};
    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        original_data[i] = std::sin(static_cast<float>(i) * 0.1f) * 0.5f;
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count * k_num_channels> sink_output{};
        sink.process(sink_output.data(), original_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    AudioPlayerSource player;
    ASSERT_TRUE(
        player.load_from_memory(wav_bytes.data(), wav_bytes.size(), k_num_channels, k_sample_rate));
    EXPECT_TRUE(player.is_loaded());
    EXPECT_EQ(player.get_total_frames(), k_frame_count);
    EXPECT_EQ(player.get_current_frame(), 0u);

    player.set_fade_enabled(false);
    player.play();
    EXPECT_TRUE(player.is_playing());

    std::array<float, k_frame_count * k_num_channels> played_data{};
    std::array<float, k_frame_count * k_num_channels> input{};
    player.process(played_data.data(), input.data(), k_frame_count, 0, k_num_channels);

    for (size_t i = 0; i < k_frame_count * k_num_channels; ++i) {
        EXPECT_FLOAT_EQ(played_data[i], original_data[i]) << "Mismatch at sample " << i;
    }

    player.unload_file();
    EXPECT_FALSE(player.is_loaded());
}

TEST(AudioPlayerSource, LoadFromMemorySeek) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_from_memory_seek.wav";

    constexpr uint32_t k_frame_count = 256;
    constexpr uint32_t k_num_channels = 1;
    constexpr uint32_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};
    for (uint32_t i = 0; i < k_frame_count; ++i) {
        source_data[i] = static_cast<float>(i) / static_cast<float>(k_frame_count);
    }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    AudioPlayerSource player;
    ASSERT_TRUE(
        player.load_from_memory(wav_bytes.data(), wav_bytes.size(), k_num_channels, k_sample_rate));

    player.seek_to_frame(128);
    EXPECT_EQ(player.get_current_frame(), 128u);

    player.set_fade_enabled(false);
    player.play();

    std::array<float, 128> read_buf{};
    std::array<float, 128> input{};
    player.process(read_buf.data(), input.data(), 128, 0, k_num_channels);

    for (uint32_t i = 0; i < 128u; ++i) {
        EXPECT_FLOAT_EQ(read_buf[i], source_data[128 + i]) << "Mismatch at sample " << i;
    }

    player.unload_file();
}

TEST(AudioPlayerSource, LoadFromMemoryStopResetsPosition) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_from_memory_stop.wav";

    constexpr uint32_t k_frame_count = 128;
    constexpr uint32_t k_num_channels = 1;
    constexpr uint32_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());
    std::filesystem::remove(test_file);

    AudioPlayerSource player;
    ASSERT_TRUE(
        player.load_from_memory(wav_bytes.data(), wav_bytes.size(), k_num_channels, k_sample_rate));
    player.play();

    std::array<float, 64> read_buf{};
    std::array<float, 64> input{};
    player.process(read_buf.data(), input.data(), 64, 0, k_num_channels);
    EXPECT_EQ(player.get_current_frame(), 64u);

    player.stop();
    EXPECT_FALSE(player.is_playing());
    EXPECT_EQ(player.get_current_frame(), 0u);

    player.unload_file();
}

TEST(AudioPlayerSource, LoadFromMemoryReplacesFile) {
    std::filesystem::path temp_dir = std::filesystem::temp_directory_path();
    std::filesystem::path test_file = temp_dir / "test_player_mem_replaces_file.wav";

    constexpr uint32_t k_frame_count = 128;
    constexpr uint32_t k_num_channels = 1;
    constexpr uint32_t k_sample_rate = 44100;

    std::array<float, k_frame_count> source_data{};
    for (float& s : source_data) { s = 0.5f; }

    {
        AudioFileSink sink;
        ASSERT_TRUE(sink.open_file(test_file.string(), k_num_channels, k_sample_rate));
        sink.start_recording();
        std::array<float, k_frame_count> sink_output{};
        sink.process(sink_output.data(), source_data.data(), k_frame_count, k_num_channels, 0);
        sink.close_file();
    }

    auto wav_bytes = read_file_bytes(test_file);
    ASSERT_FALSE(wav_bytes.empty());

    AudioPlayerSource player;
    ASSERT_TRUE(player.load_file(test_file.string(), k_num_channels, k_sample_rate));
    EXPECT_TRUE(player.is_loaded());

    ASSERT_TRUE(
        player.load_from_memory(wav_bytes.data(), wav_bytes.size(), k_num_channels, k_sample_rate));
    EXPECT_TRUE(player.is_loaded());
    EXPECT_EQ(player.get_total_frames(), k_frame_count);

    player.unload_file();
    std::filesystem::remove(test_file);
}
