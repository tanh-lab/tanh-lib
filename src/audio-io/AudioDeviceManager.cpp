#include <tanh/audio-io/AudioDeviceManager.h>
#include <tanh/core/AbiNamespace.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "AlsaPlaybackLead.h"
#include "AlsaXrunLog.h"
#include "AudioBackendTable.h"
#include "FirstCallbackPeriod.h"
#include "XrunMonitor.h"
#include "miniaudio.h"
#include "tanh/audio-io/AudioBackend.h"
#include "tanh/audio-io/AudioDeviceInfo.h"
#include "tanh/audio-io/AudioIODeviceCallback.h"
#include "tanh/core/AtomicSharedPtr.h"
#include "tanh/core/Clock.h"
#include "tanh/core/Logger.h"
#include "tanh/core/threading/RCU.h"
#include "tanh/utils/RealtimeSanitizer.h"

#if defined(MA_SUPPORT_ALSA)
#include <dlfcn.h>  // snd_pcm_get_params() from the libasound miniaudio opened
#endif

#if defined(THL_PLATFORM_ANDROID)
#include <tanh/audio-io/AndroidAudioDevices.h>
#endif

#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudioTypes/CoreAudioTypes.h>
#include <MacTypes.h>
#include <TargetConditionals.h>
#include <mach/mach_time.h>
#endif

#if defined(THL_PLATFORM_IOS)
#include <tanh/audio-io/iOSAudioDevices.h>
#endif

namespace thl::inline THL_ABI_NAMESPACE {

struct AudioDeviceManager::DeviceUserData {
    AudioDeviceManager* m_manager = nullptr;
    AudioDeviceManager::DeviceRole m_role = AudioDeviceManager::DeviceRole::Playback;
};

#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
namespace {
/// The output AudioUnit's renders, for the data callbacks' host times.
struct RenderClock {
    // Render notification (audio thread) -> process_callbacks() (same thread).
    std::atomic<uint64_t> m_ticks{0};   ///< the render's `mHostTime` (mach ticks); 0: taken
    std::atomic<uint32_t> m_frames{0};  ///< the render's frame count
    // process_callbacks() only: the render the data callbacks are in.
    uint64_t m_base_ticks = 0;
    uint32_t m_base_frames = 0;
    uint64_t m_delivered = 0;  ///< frames delivered to the data callbacks since that render
    bool m_valid = false;
    // Message / notification thread: the unit the notification is registered on.
    void* m_attached_unit = nullptr;
};
}  // namespace
#endif

struct AudioDeviceManager::Impl {
    ma_context m_context;
    ma_device m_playback_device;
    ma_device m_capture_device;
    ma_device m_duplex_device;

    bool m_context_initialised = false;
    bool m_playback_device_initialised = false;
    bool m_capture_device_initialised = false;
    bool m_duplex_device_initialised = false;

    // Maximum per-callback period size that callbacks were prepared with.
    uint32_t m_playback_prepared_period_size = 512;
    uint32_t m_capture_prepared_period_size = 512;
    uint32_t m_duplex_prepared_period_size = 512;

    // Number of periods (Android: bufferSize / burst, iOS: 1).
    uint32_t m_playback_periods = 1;
    uint32_t m_capture_periods = 1;
    uint32_t m_duplex_periods = 1;

    // Hardware burst size (Android: AAudio framesPerBurst, Apple: same as periodSize).
    uint32_t m_playback_burst_size = 0;
    uint32_t m_capture_burst_size = 0;
    uint32_t m_duplex_burst_size = 0;

    // On iOS, the actual Audio Unit render callback frame count can differ
    // from what AVAudioSession / MaximumFramesPerSlice report.
    // These atomics are written once from the first callback and read by
    // getPeriodSize() / getBurstSize().
    std::atomic<uint32_t> m_playback_actual_period_size{0};
    std::atomic<uint32_t> m_capture_actual_period_size{0};
    std::atomic<uint32_t> m_duplex_actual_period_size{0};

    // Capture rate measurement — used on Android to detect the actual SCO
    // sample rate by timing callbacks.  Written from the audio thread,
    // read from the main thread via getCaptureSampleRate().
    std::atomic<uint64_t> m_capture_first_callback_us{0};  // microseconds since epoch
    std::atomic<uint64_t> m_capture_total_frames{0};
    std::atomic<uint32_t> m_capture_measured_rate{0};  // 0 = not yet measured
    // Set by start_capture() (control thread) when the input is a Bluetooth SCO
    // device, so the audio thread never asks the system (JNI, strings) itself.
    std::atomic<bool> m_capture_measure_rate{false};
    static constexpr uint64_t k_rate_calibration_frames = 16000;  // ~1 s at 16 kHz

    DeviceUserData m_playback_user_data;
    DeviceUserData m_capture_user_data;
    DeviceUserData m_duplex_user_data;

#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
    RenderClock m_playback_render_clock;
    RenderClock m_duplex_render_clock;
    double m_ticks_to_us = 0.0;  // mach_timebase_info, as Ableton Link converts it
#endif

    LogCallback m_log_callback;

    // The xruns the backend reported, per role: counted on the devices' threads, read anywhere.
    audio_io::XrunMonitor m_xruns;

    // ALSA: the playback writes kept ahead of the hardware pointer (#156), per role like the
    // xruns; prepared only for an ALSA device with a playback side, inactive otherwise (a
    // capture device's always), so the callers need no guard.
    std::array<audio_io::AlsaPlaybackLead, audio_io::XrunMonitor::k_roles> m_playback_leads;

    audio_io::AlsaPlaybackLead& playback_lead(AudioDeviceManager::DeviceRole role) {
        return m_playback_leads[static_cast<size_t>(role)];
    }

    // Device names passed to initialise()
    std::string m_output_device_name;
    std::string m_input_device_name;
};

namespace {

#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
// Audio thread, before each render of the output unit: its timestamp for the block.
OSStatus store_render_host_time(void* ref,
                                AudioUnitRenderActionFlags* flags,
                                const AudioTimeStamp* time_stamp,
                                UInt32 /*bus*/,
                                UInt32 frames,
                                AudioBufferList* /*data*/) {
    if (flags != nullptr && (*flags & kAudioUnitRenderAction_PreRender) != 0 &&
        time_stamp != nullptr && (time_stamp->mFlags & kAudioTimeStampHostTimeValid) != 0) {
        auto* clock = static_cast<RenderClock*>(ref);
        clock->m_frames.store(frames, std::memory_order_relaxed);
        clock->m_ticks.store(time_stamp->mHostTime, std::memory_order_relaxed);
    }
    return noErr;
}

/// Registers the render notification on the device's current output unit, once per
/// unit (a reroute on macOS re-creates the unit without it). Removing a notification
/// to re-add it stops the unit's renders, so a unit is only ever added to.
void attach_render_clock(ma_device& device, RenderClock& clock) {
    auto* unit = static_cast<AudioUnit>(device.coreaudio.audioUnitPlayback);
    if (unit == nullptr || unit == clock.m_attached_unit) { return; }
    if (AudioUnitAddRenderNotify(unit, &store_render_host_time, &clock) == noErr) {
        clock.m_attached_unit = unit;
    }
}
#endif

DeviceNotificationType to_notification_type(ma_device_notification_type type) {
    switch (type) {
        case ma_device_notification_type_started: return DeviceNotificationType::Started;
        case ma_device_notification_type_stopped: return DeviceNotificationType::Stopped;
        case ma_device_notification_type_rerouted: return DeviceNotificationType::Rerouted;
        case ma_device_notification_type_interruption_began:
            return DeviceNotificationType::InterruptionBegan;
        case ma_device_notification_type_interruption_ended:
            return DeviceNotificationType::InterruptionEnded;
        case ma_device_notification_type_unlocked: return DeviceNotificationType::Unlocked;
    }
    return DeviceNotificationType::Stopped;
}

/// One side of an open device (`ma_device::playback` or `capture`, two unnamed struct types)
/// as the late-callback timing reads it.
template <typename DeviceSide>
audio_io::BufferSide buffer_side(const DeviceSide& side) {
    return audio_io::BufferSide{
        .m_period_frames = side.internalPeriodSizeInFrames,
        .m_periods = side.internalPeriods,
        .m_sample_rate = side.internalSampleRate,
    };
}

/// The late-callback timing of @p role's device: its buffer and the callbacks' rate, or none
/// when the role did not open.
audio_io::RoleTiming role_timing(bool opened,
                                 const ma_device& device,
                                 AudioDeviceManager::DeviceRole role) {
    if (!opened) { return {}; }
    return audio_io::RoleTiming{
        .m_late_after_ns = audio_io::late_after_ns(role,
                                                   buffer_side(device.playback),
                                                   buffer_side(device.capture)),
        .m_sample_rate = device.sampleRate,
    };
}

/// The frames of @p device's playback side that @p frames frames of its callback become:
/// miniaudio resamples them before it writes them when its rate is not the card's. Rounded up.
uint32_t playback_device_frames(const ma_device& device,
                                uint32_t frames) noexcept TANH_NONBLOCKING_FUNCTION {
    uint32_t const client_rate = device.sampleRate;
    uint32_t const device_rate = device.playback.internalSampleRate;
    if (client_rate == 0 || device_rate == 0 || client_rate == device_rate) { return frames; }
    return static_cast<uint32_t>((uint64_t{frames} * device_rate + client_rate - 1) / client_rate);
}

#if defined(MA_SUPPORT_ALSA)
// The playback lead works around miniaudio 0.11.24's ALSA playback start: an empty ring
// (ma_device_start__alsa()) with the stop threshold at the boundary (its software parameters).
// Check both again, and the members read below, before moving to another version.
// NOLINTNEXTLINE(misc-redundant-expression): the MA_VERSION_* macros expand to literals.
static_assert(MA_VERSION_MAJOR == 0 && MA_VERSION_MINOR == 11 && MA_VERSION_REVISION == 24,
              "AlsaPlaybackLead works around miniaudio 0.11.24's ALSA playback start: check it");

/// Prepares @p lead for @p device's playback PCM, an ALSA one of @p context: its ring as the
/// card granted it (snd_pcm_get_params(), which miniaudio does not load: looked up in the
/// libasound it opened, as the ring must be exact), the two calls miniaudio loaded. Without the
/// ring it stays inactive, with a warning.
void prepare_playback_lead(ma_context& context,
                           ma_device& device,
                           audio_io::AlsaPlaybackLead& lead,
                           const char* label) {
    using GetParams = int (*)(void* pcm, unsigned long* buffer_size, unsigned long* period_size);
    void* const pcm = device.alsa.pPCMPlayback;
    auto const get_params = reinterpret_cast<GetParams>(
        context.alsa.asoundSO != nullptr ? dlsym(context.alsa.asoundSO, "snd_pcm_get_params")
                                         : nullptr);
    unsigned long ring_frames = 0;
    unsigned long period_frames = 0;
    if (pcm == nullptr || get_params == nullptr ||
        get_params(pcm, &ring_frames, &period_frames) < 0 || ring_frames == 0) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "thl.audio_io.audio_device_manager",
                          "%s: the ALSA playback ring's size is unknown: its writes are not kept "
                          "ahead of the hardware",
                          label);
        return;
    }
    audio_io::AlsaPcmCalls calls;
    calls.m_avail = reinterpret_cast<decltype(calls.m_avail)>(context.alsa.snd_pcm_avail);
    calls.m_writei = reinterpret_cast<decltype(calls.m_writei)>(context.alsa.snd_pcm_writei);
    ma_format const format = device.playback.internalFormat;
    lead.prepare(pcm,
                 calls,
                 ring_frames,
                 ma_get_bytes_per_frame(format, device.playback.internalChannels),
                 format == ma_format_u8 ? uint8_t{0x80} : uint8_t{0});
    thl::Logger::logf(thl::Logger::LogLevel::Debug,
                      "thl.audio_io.audio_device_manager",
                      "%s: ALSA playback ring %lu frames (period %lu), kept ahead of the hardware",
                      label,
                      ring_frames,
                      period_frames);
}
#endif

DeviceType to_device_type(ma_device_type type) {
    switch (type) {
        case ma_device_type_playback: return DeviceType::Playback;
        case ma_device_type_capture: return DeviceType::Capture;
        case ma_device_type_duplex: return DeviceType::Duplex;
        default: return DeviceType::Playback;
    }
}

ma_device_type to_ma_device_type(DeviceType type) {
    switch (type) {
        case DeviceType::Playback: return ma_device_type_playback;
        case DeviceType::Capture: return ma_device_type_capture;
        case DeviceType::Duplex: return ma_device_type_duplex;
    }
    return ma_device_type_playback;
}

struct EnumUserData {
    std::vector<AudioDeviceInfo>* m_devices;
    ma_device_type m_target_type;
};

ma_bool32 enum_callback(ma_context* /*pContext*/,
                        ma_device_type device_type,
                        const ma_device_info* p_info,
                        void* p_user_data) {
    auto* user_data = static_cast<EnumUserData*>(p_user_data);
    if (device_type != user_data->m_target_type) { return MA_TRUE; }

    static_assert(sizeof(ma_device_id) <= AudioDeviceInfo::k_device_id_storage_size,
                  "ma_device_id too large for storage");

    AudioDeviceInfo info;
    info.m_name = p_info->name;
    info.m_device_type = to_device_type(device_type);
    std::memcpy(info.device_id_storage_ptr(), &p_info->id, sizeof(ma_device_id));
    user_data->m_devices->push_back(std::move(info));
    return MA_TRUE;
}

using CallbackList = RCU<std::vector<AudioIODeviceCallback*>>;

bool is_registered(const CallbackList& list, const AudioIODeviceCallback* callback) {
    return list.read([callback](const auto& callbacks) {
        return std::find(callbacks.begin(), callbacks.end(), callback) != callbacks.end();
    });
}

void publish(CallbackList& list, AudioIODeviceCallback* callback) {
    list.update([callback](auto& callbacks) {
        if (std::find(callbacks.begin(), callbacks.end(), callback) == callbacks.end()) {
            callbacks.push_back(callback);
        }
    });
}

using DeviceRoles = AudioDeviceManager::DeviceRoles;

bool includes(DeviceRoles roles, DeviceRoles role) {
    return (roles & role) != DeviceRoles::None;
}

/// The roles for a log line: "playback+capture+duplex", "duplex", "none".
std::string roles_to_string(DeviceRoles roles) {
    std::string text;
    const auto append = [&text](const char* name) {
        if (!text.empty()) { text += '+'; }
        text += name;
    };
    if (includes(roles, DeviceRoles::Playback)) { append("playback"); }
    if (includes(roles, DeviceRoles::Capture)) { append("capture"); }
    if (includes(roles, DeviceRoles::Duplex)) { append("duplex"); }
    return text.empty() ? std::string("none") : text;
}

using ShareMode = AudioDeviceManager::ShareMode;

ma_share_mode to_ma_share_mode(ShareMode mode) {
    switch (mode) {
        case ShareMode::Shared: return ma_share_mode_shared;
        case ShareMode::Exclusive: return ma_share_mode_exclusive;
    }
    return ma_share_mode_shared;
}

/// The share mode for a log line: "shared" or "exclusive".
const char* share_mode_to_string(ShareMode mode) {
    switch (mode) {
        case ShareMode::Shared: return "shared";
        case ShareMode::Exclusive: return "exclusive";
    }
    return "shared";
}

}  // namespace

uint32_t AudioDeviceManager::clamp_buffer_size_for_bluetooth_route(uint32_t buffer_size_in_frames,
                                                                   uint32_t sample_rate) {
    if (sample_rate == 0) { return buffer_size_in_frames; }
    auto max_frames = static_cast<uint32_t>(static_cast<float>(sample_rate) *
                                            k_max_bluetooth_io_buffer_duration_seconds);
    if (max_frames == 0) { max_frames = 1; }
    return (buffer_size_in_frames > max_frames) ? max_frames : buffer_size_in_frames;
}

AudioDeviceManager::AudioDeviceManager() : AudioDeviceManager(std::span<const AudioBackend>{}) {}

AudioDeviceManager::AudioDeviceManager(std::span<const AudioBackend> backends)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->m_playback_user_data.m_manager = this;
    m_impl->m_playback_user_data.m_role = DeviceRole::Playback;
    m_impl->m_capture_user_data.m_manager = this;
    m_impl->m_capture_user_data.m_role = DeviceRole::Capture;
    m_impl->m_duplex_user_data.m_manager = this;
    m_impl->m_duplex_user_data.m_role = DeviceRole::Duplex;

    // NOLINTNEXTLINE(misc-const-correctness) mutated on iOS
    ma_context_config ctx_config = ma_context_config_init();

#if defined(THL_PLATFORM_IOS)
    configure_ios_audio_session();
    ctx_config.coreaudio.sessionCategory = ma_ios_session_category_none;
#endif

#if defined(THL_PLATFORM_ANDROID)
    configure_android_bluetooth_session();
#endif

    std::vector<ma_backend> order;
    order.reserve(backends.size());
    for (const AudioBackend backend : backends) { order.push_back(to_ma_backend(backend)); }

    // No backends: nullptr, miniaudio's default order.
    ma_result const result = ma_context_init(order.empty() ? nullptr : order.data(),
                                             static_cast<ma_uint32>(order.size()),
                                             &ctx_config,
                                             &m_impl->m_context);
    m_impl->m_context_initialised = (result == MA_SUCCESS);

    // Registered for the context's lifetime, so xruns are counted whether or not a log
    // callback is set (set_log_callback() registers and unregisters only its own).
    if (m_impl->m_context_initialised && m_impl->m_context.backend == ma_backend_alsa) {
        audio_io::register_alsa_xrun_counter(*ma_context_get_log(&m_impl->m_context),
                                             m_impl->m_xruns);
    }
}

AudioDeviceManager::~AudioDeviceManager() {
    shutdown();
    if (m_impl->m_context_initialised) {
        ma_context_uninit(&m_impl->m_context);
        m_impl->m_context_initialised = false;
    }
}

bool AudioDeviceManager::is_context_initialised() const {
    return m_impl->m_context_initialised;
}

std::optional<AudioBackend> AudioDeviceManager::backend() const {
    if (!m_impl->m_context_initialised) { return std::nullopt; }
    return from_ma_backend(m_impl->m_context.backend);
}

void AudioDeviceManager::populate_sample_rates(std::vector<AudioDeviceInfo>& devices) const {
    for (auto& info : devices) {
        ma_device_info device_info;
        ma_device_id device_id{};
        std::memcpy(&device_id, info.device_id_ptr(), sizeof(device_id));
        ma_result const result =
            ma_context_get_device_info(const_cast<ma_context*>(&m_impl->m_context),
                                       to_ma_device_type(info.m_device_type),
                                       &device_id,
                                       &device_info);

        std::vector<uint32_t> rates;
        if (result == MA_SUCCESS) {
            for (ma_uint32 i = 0; i < device_info.nativeDataFormatCount; i++) {
                uint32_t const rate = device_info.nativeDataFormats[i].sampleRate;
                if (rate > 0) {
                    if (std::ranges::find(rates, rate) == rates.end()) { rates.push_back(rate); }
                }
            }
        }

        if (rates.empty()) {
            ma_log* log = ma_context_get_log(const_cast<ma_context*>(&m_impl->m_context));
            if (log) {
                ma_log_postf(log,
                             MA_LOG_LEVEL_WARNING,
                             "AudioDeviceManager: No sample rates reported for "
                             "device '%s', using defaults",
                             info.m_name.c_str());
            }
            rates = k_default_sample_rates;
        }

        std::ranges::sort(rates);
        info.m_sample_rates = std::move(rates);
    }
}

#if defined(THL_PLATFORM_ANDROID)
void AudioDeviceManager::set_java_vm(void* java_vm) {
    set_android_java_vm(java_vm);
}
#endif

std::vector<AudioDeviceInfo> AudioDeviceManager::enumerate_devices(DeviceType type) const {
    if (!m_impl->m_context_initialised) { return {}; }

#if defined(THL_PLATFORM_ANDROID)
    // Miniaudio's AAudio backend only reports default devices.
    // Use the Android AudioManager JNI bridge for real enumeration.
    {
        auto jniDevices = enumerate_android_audio_devices(type);
        if (!jniDevices.empty()) { return jniDevices; }
    }
    // Fall through to miniaudio as last-resort fallback.
#endif

    std::vector<AudioDeviceInfo> devices;
    EnumUserData user_data{.m_devices = &devices, .m_target_type = to_ma_device_type(type)};
    ma_context_enumerate_devices(const_cast<ma_context*>(&m_impl->m_context),
                                 enum_callback,
                                 &user_data);
    populate_sample_rates(devices);
    return devices;
}

std::vector<AudioDeviceInfo> AudioDeviceManager::enumerate_input_devices() const {
    return enumerate_devices(DeviceType::Capture);
}

std::vector<AudioDeviceInfo> AudioDeviceManager::enumerate_output_devices() const {
    return enumerate_devices(DeviceType::Playback);
}

#if defined(THL_PLATFORM_ANDROID)
static uint32_t probeAAudioBurstSize(ma_context& context, const ma_device_config& devConfig) {
    ma_device_config probeConfig = devConfig;
    probeConfig.periodSizeInFrames = 0;
    probeConfig.noFixedSizedCallback = MA_TRUE;
    probeConfig.aaudio.allowSetBufferCapacity = MA_FALSE;
    probeConfig.dataCallback = nullptr;
    probeConfig.notificationCallback = nullptr;
    probeConfig.pUserData = nullptr;

    uint32_t burstSize = 0;
    ma_device probeDevice;
    if (ma_device_init(&context, &probeConfig, &probeDevice) == MA_SUCCESS) {
        auto* pStream = (devConfig.deviceType == ma_device_type_capture)
                            ? probeDevice.aaudio.pStreamCapture
                            : probeDevice.aaudio.pStreamPlayback;

        if (pStream && context.aaudio.AAudioStream_getFramesPerBurst) {
            int32_t burst = reinterpret_cast<int32_t (*)(void*)>(
                context.aaudio.AAudioStream_getFramesPerBurst)(pStream);
            if (burst > 0) { burstSize = static_cast<uint32_t>(burst); }
        }

        ma_device_uninit(&probeDevice);
    }

    return burstSize;
}

struct AndroidBufferConfig {
    uint32_t periodSize = 0;
    uint32_t periods = 1;
    uint32_t burstSize = 0;
};

static AndroidBufferConfig configure_android_buffering(ma_context& context,
                                                       ma_device_config& devConfig,
                                                       uint32_t bufferSizeInFrames) {
    AndroidBufferConfig result;
    result.burstSize = probeAAudioBurstSize(context, devConfig);

    if (result.burstSize > 0) {
        // Auto default: favour stability over latency — 16 bursts total
        // (2 periods of 8 bursts, ~32 ms at 48 kHz with a 96-frame burst).
        if (bufferSizeInFrames == 0) { bufferSizeInFrames = result.burstSize * 16; }

        // Round up to nearest power-of-two multiple of burst.
        uint32_t m = bufferSizeInFrames / result.burstSize;
        if (m == 0) { m = 1; }
        uint32_t pot = 1;
        while (pot < m) { pot <<= 1; }
        m = pot;

        if (m <= 2) {
            result.periodSize = result.burstSize;
            result.periods = m;
        } else {
            result.periodSize = result.burstSize * (m / 2);
            result.periods = 2;
        }
    } else {
        result.periodSize = bufferSizeInFrames > 0 ? bufferSizeInFrames : 256;
    }

    return result;
}

static uint32_t resolveAAudioPeriodSize(ma_context& context,
                                        ma_device& device,
                                        ma_device_type deviceType) {
    auto* pStream = (deviceType == ma_device_type_capture) ? device.aaudio.pStreamCapture
                                                           : device.aaudio.pStreamPlayback;

    if (pStream && context.aaudio.AAudioStream_getFramesPerDataCallback) {
        int32_t fpdc = reinterpret_cast<int32_t (*)(void*)>(
            context.aaudio.AAudioStream_getFramesPerDataCallback)(pStream);
        if (fpdc > 0) { return static_cast<uint32_t>(fpdc); }
    }

    return 0;
}

#elif defined(THL_PLATFORM_IOS) || defined(THL_PLATFORM_MACOS)

struct CoreAudioProbeResult {
    uint32_t m_period_size = 0;
    uint32_t m_periods = 0;
};

static CoreAudioProbeResult probe_core_audio_period(ma_context& context,
                                                    const ma_device_config& dev_config,
                                                    uint32_t requested_size) {
    ma_device_config probe_config = dev_config;
    probe_config.periodSizeInFrames = requested_size;
    probe_config.periods = 1;
    probe_config.noFixedSizedCallback = MA_TRUE;
    probe_config.dataCallback = nullptr;
    probe_config.notificationCallback = nullptr;
    probe_config.pUserData = nullptr;

    CoreAudioProbeResult result;
    ma_device probe_device;
    if (ma_device_init(&context, &probe_config, &probe_device) == MA_SUCCESS) {
        if (dev_config.deviceType == ma_device_type_capture) {
            result.m_period_size = probe_device.capture.internalPeriodSizeInFrames;
            result.m_periods = probe_device.capture.internalPeriods;
        } else {
            result.m_period_size = probe_device.playback.internalPeriodSizeInFrames;
            result.m_periods = probe_device.playback.internalPeriods;
        }
        ma_device_uninit(&probe_device);
    }
    return result;
}

#endif

bool AudioDeviceManager::try_initialise_device(DeviceRole role,
                                               const AudioDeviceInfo* input_device,
                                               const AudioDeviceInfo* output_device,
                                               uint32_t sample_rate,
                                               uint32_t buffer_size_in_frames,
                                               uint32_t num_input_channels,
                                               uint32_t num_output_channels,
                                               ShareMode share_mode) {
    ma_device* device = nullptr;
    DeviceUserData const* user_data = nullptr;
    ma_device_type device_type = ma_device_type_playback;
    const char* label = nullptr;

    switch (role) {
        case DeviceRole::Playback:
            if (!output_device) { return false; }
            device = &m_impl->m_playback_device;
            user_data = &m_impl->m_playback_user_data;
            device_type = ma_device_type_playback;
            label = "playback";
            break;
        case DeviceRole::Capture:
            if (!input_device) { return false; }
            device = &m_impl->m_capture_device;
            user_data = &m_impl->m_capture_user_data;
            device_type = ma_device_type_capture;
            label = "capture";
            break;
        case DeviceRole::Duplex:
            if (!input_device || !output_device) { return false; }
            device = &m_impl->m_duplex_device;
            user_data = &m_impl->m_duplex_user_data;
            device_type = ma_device_type_duplex;
            label = "duplex";
            break;
    }

    // --- Build device config ---
    ma_device_config dev_config = ma_device_config_init(device_type);
    dev_config.sampleRate = sample_rate;
    dev_config.noFixedSizedCallback = MA_TRUE;
    // miniaudio calls these through its own function types. The callbacks are declared with
    // void pointers (the header does not include miniaudio), and calling a function through
    // a pointer of another type is undefined behaviour, which UBSan reports: so each is
    // given a function of miniaudio's exact type that forwards to it.
    dev_config.dataCallback =
        [](ma_device* p_device, void* p_output, const void* p_input, ma_uint32 frame_count) {
            data_callback(p_device, p_output, p_input, frame_count);
        };
    dev_config.notificationCallback = [](const ma_device_notification* p_notification) {
        notification_callback(p_notification);
    };
    dev_config.pUserData = const_cast<DeviceUserData*>(user_data);
#if defined(THL_PLATFORM_ANDROID)
    dev_config.aaudio.allowSetBufferCapacity = MA_TRUE;
    dev_config.aaudio.usage = ma_aaudio_usage_media;
    dev_config.aaudio.contentType = ma_aaudio_content_type_music;
#endif

    ma_device_id output_device_id{};
    ma_device_id input_device_id{};
    if (role == DeviceRole::Playback || role == DeviceRole::Duplex) {
        std::memcpy(&output_device_id, output_device->device_id_ptr(), sizeof(output_device_id));
        dev_config.playback.pDeviceID = &output_device_id;
        dev_config.playback.format = ma_format_f32;
        dev_config.playback.channels = num_output_channels;
        dev_config.playback.shareMode = to_ma_share_mode(share_mode);
    }
    if (role == DeviceRole::Capture || role == DeviceRole::Duplex) {
        std::memcpy(&input_device_id, input_device->device_id_ptr(), sizeof(input_device_id));
        dev_config.capture.pDeviceID = &input_device_id;
        dev_config.capture.format = ma_format_f32;
        dev_config.capture.channels = num_input_channels;
        dev_config.capture.shareMode = to_ma_share_mode(share_mode);
    }

    // --- Platform-specific buffer configuration ---
#if defined(THL_PLATFORM_IOS)
    // Bluetooth HFP/SCO delivers silent capture buffers when the
    // AVAudioSession IO buffer duration exceeds ~64 ms.  Clamp the
    // requested size so miniaudio never sets a duration beyond this
    // limit when a Bluetooth route is active.
    if (is_ios_bluetooth_route_active()) {
        uint32_t clamped =
            clamp_buffer_size_for_bluetooth_route(buffer_size_in_frames, sample_rate);
        if (clamped != buffer_size_in_frames) {
            thl::Logger::logf(thl::Logger::LogLevel::Warning,
                              "thl.audio_io.audio_device_manager",
                              "%s: Bluetooth route active — clamping buffer from %u to %u frames "
                              "(max %.0f ms)",
                              label,
                              buffer_size_in_frames,
                              clamped,
                              k_max_bluetooth_io_buffer_duration_seconds * 1000.0f);
            buffer_size_in_frames = clamped;
        }
    }
#endif

    auto const [configured_periods, burst_size] = [&]() -> std::pair<uint32_t, uint32_t> {
#if defined(THL_PLATFORM_ANDROID)
        auto probe =
            configure_android_buffering(m_impl->m_context, dev_config, buffer_size_in_frames);

        dev_config.periodSizeInFrames = probe.periodSize;
        dev_config.periods = probe.periods;

        thl::Logger::logf(thl::Logger::LogLevel::Debug,
                          "thl.audio_io.audio_device_manager",
                          "%s: probed burstSize=%u, configured periodSize=%u, periods=%u",
                          label,
                          probe.burstSize,
                          probe.periodSize,
                          probe.periods);

        return {probe.periods, probe.burstSize};
#elif defined(THL_PLATFORM_IOS) || defined(THL_PLATFORM_MACOS)
        auto probe = probe_core_audio_period(m_impl->m_context, dev_config, buffer_size_in_frames);

        if (probe.m_period_size > 0 && probe.m_period_size != buffer_size_in_frames) {
            thl::Logger::logf(thl::Logger::LogLevel::Warning,
                              "thl.audio_io.audio_device_manager",
                              "%s: probed periodSize=%u differs from requested %u, adjusting",
                              label,
                              probe.m_period_size,
                              buffer_size_in_frames);
        }

        dev_config.periodSizeInFrames = probe.m_period_size;
        uint32_t const periods = (probe.m_periods > 0) ? probe.m_periods : 1;
        dev_config.periods = periods;

        thl::Logger::logf(thl::Logger::LogLevel::Debug,
                          "thl.audio_io.audio_device_manager",
                          "%s: probed periodSize=%u, periods=%u",
                          label,
                          probe.m_period_size,
                          periods);

        return {periods, probe.m_period_size};
#else
        dev_config.periodSizeInFrames = buffer_size_in_frames;
        return {1, 0};
#endif
    }();

    // --- Open device ---
    const ma_result init_result = ma_device_init(&m_impl->m_context, &dev_config, device);
    if (init_result != MA_SUCCESS) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "thl.audio_io.audio_device_manager",
                          "%s: could not open device '%s': %s",
                          label,
                          (role == DeviceRole::Playback || role == DeviceRole::Duplex)
                              ? output_device->m_name.c_str()
                              : input_device->m_name.c_str(),
                          ma_result_description(init_result));
        return false;
    }

#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
    // The render timestamp of the output unit, for set_block_host_time_us().
    if (role != DeviceRole::Capture && m_impl->m_context.backend == ma_backend_coreaudio) {
        if (m_impl->m_ticks_to_us == 0.0) {
            mach_timebase_info_data_t info{};
            mach_timebase_info(&info);
            m_impl->m_ticks_to_us =
                static_cast<double>(info.numer) / (static_cast<double>(info.denom) * 1000.0);
        }
        auto& clock = role == DeviceRole::Playback ? m_impl->m_playback_render_clock
                                                   : m_impl->m_duplex_render_clock;
        clock.m_ticks.store(0, std::memory_order_relaxed);
        clock.m_valid = false;            // the device is not running yet
        clock.m_attached_unit = nullptr;  // a new device: its unit may reuse an old address
        attach_render_clock(*device, clock);
    }
#endif

#if defined(MA_SUPPORT_ALSA)
    // miniaudio starts an ALSA playback PCM on an empty ring and never stops it: the callbacks
    // put its writes ahead of the hardware again (AlsaPlaybackLead.h).
    if (role != DeviceRole::Capture && m_impl->m_context.backend == ma_backend_alsa) {
        prepare_playback_lead(m_impl->m_context, *device, m_impl->playback_lead(role), label);
    }
#endif

    // --- Resolve actual period size ---
    uint32_t resolved_period_size = 0;
#if defined(THL_PLATFORM_ANDROID)
    resolved_period_size = resolveAAudioPeriodSize(m_impl->m_context, *device, device_type);
    if (resolved_period_size == 0) { resolved_period_size = dev_config.periodSizeInFrames; }
#else
    if (role == DeviceRole::Capture) {
        resolved_period_size = device->capture.internalPeriodSizeInFrames;
    } else {
        resolved_period_size = device->playback.internalPeriodSizeInFrames;
    }
    if (resolved_period_size == 0) { resolved_period_size = buffer_size_in_frames; }
#endif

    thl::Logger::logf(thl::Logger::LogLevel::Debug,
                      "thl.audio_io.audio_device_manager",
                      "%s: initialised device '%s', sampleRate=%u, periodSize=%u, periods=%u, "
                      "channels(out=%u, in=%u)",
                      label,
                      (role == DeviceRole::Playback || role == DeviceRole::Duplex)
                          ? output_device->m_name.c_str()
                          : input_device->m_name.c_str(),
                      sample_rate,
                      resolved_period_size,
                      configured_periods,
                      num_output_channels,
                      num_input_channels);

    // --- Store results ---
    switch (role) {
        case DeviceRole::Playback:
            m_impl->m_playback_device_initialised = true;
            m_num_output_channels = device->playback.channels;
            m_sample_rate = device->sampleRate;
            m_impl->m_playback_prepared_period_size = resolved_period_size;
            m_impl->m_playback_periods = configured_periods;
            m_impl->m_playback_burst_size = burst_size;
            break;
        case DeviceRole::Capture:
            m_impl->m_capture_device_initialised = true;
            m_num_input_channels = device->capture.channels;
            if (!m_impl->m_playback_device_initialised) { m_sample_rate = device->sampleRate; }
            m_impl->m_capture_prepared_period_size = resolved_period_size;
            m_impl->m_capture_periods = configured_periods;
            m_impl->m_capture_burst_size = burst_size;
            break;
        case DeviceRole::Duplex:
            m_impl->m_duplex_device_initialised = true;
            if (!m_impl->m_playback_device_initialised && !m_impl->m_capture_device_initialised) {
                m_sample_rate = device->sampleRate;
            }
            m_impl->m_duplex_prepared_period_size = resolved_period_size;
            m_impl->m_duplex_periods = configured_periods;
            m_impl->m_duplex_burst_size = burst_size;
            break;
    }

    return true;
}

bool AudioDeviceManager::initialise(const AudioDeviceInfo* input_device,
                                    const AudioDeviceInfo* output_device,
                                    uint32_t sample_rate,
                                    uint32_t buffer_size_in_frames,
                                    uint32_t num_input_channels,
                                    uint32_t num_output_channels,
                                    DeviceRoles roles,
                                    ShareMode share_mode) {
    if (!m_impl->m_context_initialised) { return false; }

    const std::string requested_roles = roles_to_string(roles);
    thl::Logger::logf(thl::Logger::LogLevel::Info,
                      "thl.audio_io.audio_device_manager",
                      "Initialising AudioDeviceManager with sampleRate=%u, bufferSizeInFrames=%u, "
                      "numInputChannels=%u, numOutputChannels=%u, roles=%s, shareMode=%s",
                      sample_rate,
                      buffer_size_in_frames,
                      num_input_channels,
                      num_output_channels,
                      requested_roles.c_str(),
                      share_mode_to_string(share_mode));

    shutdown();

    m_sample_rate = sample_rate;
    m_num_input_channels = input_device ? num_input_channels : 0;
    m_num_output_channels = output_device ? num_output_channels : 0;
    m_impl->m_output_device_name = output_device ? output_device->m_name : "";
    m_impl->m_input_device_name = input_device ? input_device->m_name : "";
    m_impl->m_playback_prepared_period_size = buffer_size_in_frames;
    m_impl->m_capture_prepared_period_size = buffer_size_in_frames;
    m_impl->m_duplex_prepared_period_size = buffer_size_in_frames;
    m_impl->m_playback_periods = 1;
    m_impl->m_capture_periods = 1;
    m_impl->m_duplex_periods = 1;
    m_impl->m_playback_burst_size = 0;
    m_impl->m_capture_burst_size = 0;
    m_impl->m_duplex_burst_size = 0;

    // Each requested role whose devices were given; try_initialise_device() skips the others.
    if (includes(roles, DeviceRoles::Playback)) {
        try_initialise_device(DeviceRole::Playback,
                              input_device,
                              output_device,
                              sample_rate,
                              buffer_size_in_frames,
                              num_input_channels,
                              num_output_channels,
                              share_mode);
    }
    if (includes(roles, DeviceRoles::Capture)) {
        try_initialise_device(DeviceRole::Capture,
                              input_device,
                              output_device,
                              sample_rate,
                              buffer_size_in_frames,
                              num_input_channels,
                              num_output_channels,
                              share_mode);
    }
    if (includes(roles, DeviceRoles::Duplex)) {
        try_initialise_device(DeviceRole::Duplex,
                              input_device,
                              output_device,
                              sample_rate,
                              buffer_size_in_frames,
                              num_input_channels,
                              num_output_channels,
                              share_mode);
    }

    // The counts from 0 and each opened role's timing, before any of the devices starts.
    m_impl->m_xruns.reset({
        role_timing(m_impl->m_playback_device_initialised,
                    m_impl->m_playback_device,
                    DeviceRole::Playback),
        role_timing(m_impl->m_capture_device_initialised,
                    m_impl->m_capture_device,
                    DeviceRole::Capture),
        role_timing(m_impl->m_duplex_device_initialised,
                    m_impl->m_duplex_device,
                    DeviceRole::Duplex),
    });

    const DeviceRoles opened_roles = open_device_roles();
    thl::Logger::logf(opened_roles == DeviceRoles::None ? thl::Logger::LogLevel::Warning
                                                        : thl::Logger::LogLevel::Info,
                      "thl.audio_io.audio_device_manager",
                      "Device roles requested: %s, opened: %s, shareMode=%s",
                      requested_roles.c_str(),
                      roles_to_string(opened_roles).c_str(),
                      share_mode_to_string(share_mode));

    if (opened_roles == DeviceRoles::None) { return false; }

    auto prepare_callbacks = [](RCU<std::vector<AudioIODeviceCallback*>>& list,
                                ma_device& device,
                                uint32_t buffer_size) {
        list.read([&](const auto& callbacks) {
            for (auto* callback : callbacks) {
                callback->prepare_to_play(device.sampleRate, buffer_size);
            }
        });
    };

    if (m_impl->m_playback_device_initialised) {
        prepare_callbacks(m_playback_callbacks,
                          m_impl->m_playback_device,
                          m_impl->m_playback_prepared_period_size);
    }
    if (m_impl->m_capture_device_initialised) {
        prepare_callbacks(m_capture_callbacks,
                          m_impl->m_capture_device,
                          m_impl->m_capture_prepared_period_size);
    }
    if (m_impl->m_duplex_device_initialised) {
        prepare_callbacks(m_duplex_callbacks,
                          m_impl->m_duplex_device,
                          m_impl->m_duplex_prepared_period_size);
    }

    return true;
}

void AudioDeviceManager::shutdown() {
    stop_playback();
    stop_capture();
    stop_duplex();

#if defined(THL_PLATFORM_ANDROID)
    // On API <= 28, AAudio wraps AudioTrack internally and
    // ma_device_uninit() can deadlock in ~AudioTrack::requestExitAndWait().
    // Use timed async uninit on the legacy path; sync uninit on API 29+.
    const int androidApi = get_android_api_level();

    if (androidApi <= 28) {
        thl::Logger::logf(thl::Logger::LogLevel::Info,
                          "thl.audio_io.audio_device_manager",
                          "shutdown: API %d — using async timed uninit (legacy AudioTrack path)",
                          androidApi);
        // Give AudioTrack callback threads time to notice the stop and exit. This is where the
        // deadlock can occur if we uninit too early, as android is in the process of tearing down
        // the AudioTrack but hasn't completed yet. 100 ms is somewhat arbitrary but should be
        // sufficient for even slow devices to exit their callbacks. To make sure we do not block
        // the shutdown thread at any cost we also do async uninit with a timeout below, but in the
        // common case where callbacks exit promptly this sleep should allow the uninit to complete
        // without needing to spawn a worker thread at all.
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        auto timedUninit = [](ma_device& device, const char* label) {
            auto* heap = static_cast<ma_device*>(std::malloc(sizeof(ma_device)));
            if (!heap) {
                thl::Logger::logf(thl::Logger::LogLevel::Warning,
                                  "thl.audio_io.audio_device_manager",
                                  "%s: malloc failed, falling back to sync uninit",
                                  label);
                ma_device_uninit(&device);
                return;
            }
            std::memcpy(heap, &device, sizeof(ma_device));
            std::memset(&device, 0, sizeof(ma_device));

            auto done = std::make_shared<std::atomic<bool>>(false);

            std::thread worker([heap, label, done]() {
                ma_device_uninit(heap);
                std::free(heap);
                done->store(true, std::memory_order_release);
                thl::Logger::logf(thl::Logger::LogLevel::Info,
                                  "thl.audio_io.audio_device_manager",
                                  "%s: device cleanup completed",
                                  label);
            });

            constexpr auto kTimeout = std::chrono::milliseconds(300);
            auto deadline = std::chrono::steady_clock::now() + kTimeout;
            while (!done->load(std::memory_order_acquire)) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    worker.detach();
                    thl::Logger::logf(thl::Logger::LogLevel::Warning,
                                      "thl.audio_io.audio_device_manager",
                                      "%s: uninit timed out, detached worker",
                                      label);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }

            worker.join();
        };

        if (m_impl->m_playback_device_initialised) {
            timedUninit(m_impl->m_playback_device, "playback");
            m_impl->m_playback_device_initialised = false;
            m_impl->m_playback_actual_period_size.store(0, std::memory_order_relaxed);
        }
        if (m_impl->m_capture_device_initialised) {
            timedUninit(m_impl->m_capture_device, "capture");
            m_impl->m_capture_device_initialised = false;
            m_impl->m_capture_actual_period_size.store(0, std::memory_order_relaxed);
        }
        if (m_impl->m_duplex_device_initialised) {
            timedUninit(m_impl->m_duplex_device, "duplex");
            m_impl->m_duplex_device_initialised = false;
            m_impl->m_duplex_actual_period_size.store(0, std::memory_order_relaxed);
        }
    } else {
        // API 29+: native AAudio, no AudioTrack deadlock risk.
        thl::Logger::logf(thl::Logger::LogLevel::Info,
                          "thl.audio_io.audio_device_manager",
                          "shutdown: API %d — using sync uninit (native AAudio path)",
                          androidApi);
        if (m_impl->m_playback_device_initialised) {
            ma_device_uninit(&m_impl->m_playback_device);
            m_impl->m_playback_device_initialised = false;
            m_impl->m_playback_actual_period_size.store(0, std::memory_order_relaxed);
        }
        if (m_impl->m_capture_device_initialised) {
            ma_device_uninit(&m_impl->m_capture_device);
            m_impl->m_capture_device_initialised = false;
            m_impl->m_capture_actual_period_size.store(0, std::memory_order_relaxed);
        }
        if (m_impl->m_duplex_device_initialised) {
            ma_device_uninit(&m_impl->m_duplex_device);
            m_impl->m_duplex_device_initialised = false;
            m_impl->m_duplex_actual_period_size.store(0, std::memory_order_relaxed);
        }
    }
#else
    if (m_impl->m_playback_device_initialised) {
        ma_device_uninit(&m_impl->m_playback_device);
        m_impl->m_playback_device_initialised = false;
        m_impl->m_playback_actual_period_size.store(0, std::memory_order_relaxed);
    }
    if (m_impl->m_capture_device_initialised) {
        ma_device_uninit(&m_impl->m_capture_device);
        m_impl->m_capture_device_initialised = false;
        m_impl->m_capture_actual_period_size.store(0, std::memory_order_relaxed);
    }
    if (m_impl->m_duplex_device_initialised) {
        ma_device_uninit(&m_impl->m_duplex_device);
        m_impl->m_duplex_device_initialised = false;
        m_impl->m_duplex_actual_period_size.store(0, std::memory_order_relaxed);
    }
#endif
    // The PCMs are gone: no callback of a device opened later may write to them.
    for (audio_io::AlsaPlaybackLead& lead : m_impl->m_playback_leads) { lead.release(); }

    m_impl->m_output_device_name.clear();
    m_impl->m_input_device_name.clear();
}

AudioDeviceManager::XrunCounts AudioDeviceManager::xrun_counts(DeviceRole role) const {
    return m_impl->m_xruns.xruns(role);
}

uint64_t AudioDeviceManager::late_callback_count(DeviceRole role) const {
    return m_impl->m_xruns.late_callbacks(role);
}

AudioDeviceManager::DeviceRoles AudioDeviceManager::open_device_roles() const {
    DeviceRoles roles = DeviceRoles::None;
    if (m_impl->m_playback_device_initialised) { roles = roles | DeviceRoles::Playback; }
    if (m_impl->m_capture_device_initialised) { roles = roles | DeviceRoles::Capture; }
    if (m_impl->m_duplex_device_initialised) { roles = roles | DeviceRoles::Duplex; }
    return roles;
}

bool AudioDeviceManager::start_playback() {
    if (!m_impl->m_playback_device_initialised ||
        m_playback_running.load(std::memory_order_relaxed)) {
        return false;
    }

    m_impl->m_xruns.restart(DeviceRole::Playback);  // its first callback is never late
    ma_result const result = ma_device_start(&m_impl->m_playback_device);
    if (result != MA_SUCCESS) { return false; }

    m_playback_running.store(true, std::memory_order_relaxed);
    return true;
}

void AudioDeviceManager::stop_playback() {
    if (!m_playback_running.load(std::memory_order_relaxed)) { return; }

    m_playback_running.store(false, std::memory_order_relaxed);
    ma_device_stop(&m_impl->m_playback_device);
    m_playback_audio_thread_registered.store(false, std::memory_order_relaxed);

    m_playback_callbacks.read([](const auto& callbacks) {
        for (auto* callback : callbacks) { callback->release_resources(); }
    });
}

bool AudioDeviceManager::start_capture() {
    if (!m_impl->m_capture_device_initialised ||
        m_capture_running.load(std::memory_order_relaxed)) {
        return false;
    }

    // Reset rate measurement so a fresh calibration runs for this session.
    m_impl->m_capture_first_callback_us.store(0, std::memory_order_relaxed);
    m_impl->m_capture_total_frames.store(0, std::memory_order_relaxed);
    m_impl->m_capture_measured_rate.store(0, std::memory_order_relaxed);
#if defined(THL_PLATFORM_ANDROID)
    m_impl->m_capture_measure_rate.store(
        is_android_bluetooth_sco_enabled() &&
            get_current_input_device_name().find("Bluetooth SCO") != std::string::npos,
        std::memory_order_relaxed);
#endif

    m_impl->m_xruns.restart(DeviceRole::Capture);  // its first callback is never late
    ma_result const result = ma_device_start(&m_impl->m_capture_device);
    if (result != MA_SUCCESS) { return false; }

    m_capture_running.store(true, std::memory_order_relaxed);
    return true;
}

void AudioDeviceManager::stop_capture() {
    if (!m_capture_running.load(std::memory_order_relaxed)) { return; }

    m_capture_running.store(false, std::memory_order_relaxed);
    ma_device_stop(&m_impl->m_capture_device);
    m_capture_audio_thread_registered.store(false, std::memory_order_relaxed);

    m_capture_callbacks.read([](const auto& callbacks) {
        for (auto* callback : callbacks) { callback->release_resources(); }
    });
}

bool AudioDeviceManager::start_duplex() {
    if (!m_impl->m_duplex_device_initialised || m_duplex_running.load(std::memory_order_relaxed)) {
        return false;
    }

    m_impl->m_xruns.restart(DeviceRole::Duplex);  // its first callback is never late
    ma_result const result = ma_device_start(&m_impl->m_duplex_device);
    if (result != MA_SUCCESS) { return false; }

    m_duplex_running.store(true, std::memory_order_relaxed);
    return true;
}

void AudioDeviceManager::stop_duplex() {
    if (!m_duplex_running.load(std::memory_order_relaxed)) { return; }

    m_duplex_running.store(false, std::memory_order_relaxed);
    ma_device_stop(&m_impl->m_duplex_device);
    m_duplex_audio_thread_registered.store(false, std::memory_order_relaxed);

    m_duplex_callbacks.read([](const auto& callbacks) {
        for (auto* callback : callbacks) { callback->release_resources(); }
    });
}

void AudioDeviceManager::add_playback_callback(AudioIODeviceCallback* callback) {
    if (!callback || is_registered(m_playback_callbacks, callback)) { return; }

    // Prepared before it joins the list: from then on the audio thread calls process().
    if (m_impl->m_playback_device_initialised) {
        callback->prepare_to_play(m_impl->m_playback_device.sampleRate,
                                  m_impl->m_playback_prepared_period_size);
    }
    publish(m_playback_callbacks, callback);
}

void AudioDeviceManager::add_capture_callback(AudioIODeviceCallback* callback) {
    if (!callback || is_registered(m_capture_callbacks, callback)) { return; }

    // Prepared before it joins the list: from then on the audio thread calls process().
    if (m_impl->m_capture_device_initialised) {
        callback->prepare_to_play(m_impl->m_capture_device.sampleRate,
                                  m_impl->m_capture_prepared_period_size);
    }
    publish(m_capture_callbacks, callback);
}

void AudioDeviceManager::add_duplex_callback(AudioIODeviceCallback* callback) {
    if (!callback || is_registered(m_duplex_callbacks, callback)) { return; }

    // Prepared before it joins the list: from then on the audio thread calls process().
    if (m_impl->m_duplex_device_initialised) {
        callback->prepare_to_play(m_impl->m_duplex_device.sampleRate,
                                  m_impl->m_duplex_prepared_period_size);
    }
    publish(m_duplex_callbacks, callback);
}

void AudioDeviceManager::remove_playback_callback(AudioIODeviceCallback* callback) {
    AudioIODeviceCallback* removed = nullptr;
    m_playback_callbacks.update([&](auto& callbacks) {
        auto it = std::find(callbacks.begin(), callbacks.end(), callback);
        if (it != callbacks.end()) {
            removed = *it;
            callbacks.erase(it);
        }
    });

    if (removed) { removed->release_resources(); }
}

void AudioDeviceManager::remove_capture_callback(AudioIODeviceCallback* callback) {
    AudioIODeviceCallback* removed = nullptr;
    m_capture_callbacks.update([&](auto& callbacks) {
        auto it = std::find(callbacks.begin(), callbacks.end(), callback);
        if (it != callbacks.end()) {
            removed = *it;
            callbacks.erase(it);
        }
    });

    if (removed) { removed->release_resources(); }
}

void AudioDeviceManager::remove_duplex_callback(AudioIODeviceCallback* callback) {
    AudioIODeviceCallback* removed = nullptr;
    m_duplex_callbacks.update([&](auto& callbacks) {
        auto it = std::find(callbacks.begin(), callbacks.end(), callback);
        if (it != callbacks.end()) {
            removed = *it;
            callbacks.erase(it);
        }
    });

    if (removed) { removed->release_resources(); }
}

void AudioDeviceManager::set_device_notification_callback(DeviceNotificationCallback callback) {
    auto ptr =
        callback ? std::make_shared<DeviceNotificationCallback>(std::move(callback)) : nullptr;
    atomic_store(m_notification_callback, std::move(ptr));
}

void AudioDeviceManager::set_log_callback(LogCallback callback) {
    m_impl->m_log_callback = std::move(callback);

    if (!m_impl->m_context_initialised) { return; }

    ma_log* log = ma_context_get_log(&m_impl->m_context);
    if (!log) { return; }

    if (m_impl->m_log_callback) {
        ma_log_register_callback(log, ma_log_callback_init(static_log_callback, m_impl.get()));
    } else {
        ma_log_unregister_callback(log, ma_log_callback_init(static_log_callback, m_impl.get()));
    }
}

const char* bluetooth_profile_to_string(BluetoothProfile p) {
    switch (p) {
        case BluetoothProfile::HFP: return "HFP";
        case BluetoothProfile::A2DP: return "A2DP";
    }
    return "A2DP";
}

BluetoothProfile bluetooth_profile_from_string(const std::string& str) {
    if (str == "HFP") { return BluetoothProfile::HFP; }
    return BluetoothProfile::A2DP;
}

std::vector<BluetoothProfile> get_supported_bluetooth_profiles() {
    std::vector<BluetoothProfile> profiles;
    profiles.push_back(BluetoothProfile::A2DP);
#if defined(THL_PLATFORM_ANDROID)
    if (get_android_api_level() > 30) { profiles.push_back(BluetoothProfile::HFP); }
#else
    profiles.push_back(BluetoothProfile::HFP);
#endif
    return profiles;
}

bool is_classic_bluetooth_connected() {
#if defined(THL_PLATFORM_IOS)
    return is_ios_classic_bluetooth_connected();
#elif defined(THL_PLATFORM_ANDROID)
    return is_android_classic_bluetooth_connected();
#else
    return false;
#endif
}

bool AudioDeviceManager::set_bluetooth_profile(BluetoothProfile profile) {
#if defined(THL_PLATFORM_IOS)
    if (!set_ios_bluetooth_profile(profile, nullptr)) { return false; }
#elif defined(THL_PLATFORM_ANDROID)
    // On Android, SCO requires setCommunicationDevice() which is only
    // available on API 31+.  On older versions only A2DP is supported.
    if (get_android_api_level() <= 30) {
        if (profile != BluetoothProfile::A2DP) {
            thl::Logger::logf(thl::Logger::LogLevel::Warning,
                              "thl.audio_io.audio_device_manager",
                              "Bluetooth profile '%s' not supported on API %d (requires API 31+), "
                              "profile remains %s",
                              bluetooth_profile_to_string(profile),
                              get_android_api_level(),
                              bluetooth_profile_to_string(m_bluetooth_profile));
            return false;
        }

        // A2DP is the default media route on API <= 30.
        // Ensure SCO is disabled and treat this as success.
        if (is_android_bluetooth_sco_enabled()) { set_android_bluetooth_sco(false); }
        m_bluetooth_profile = BluetoothProfile::A2DP;
        return true;
    }
    {
        bool wantSco = (profile == BluetoothProfile::HFP);
        bool scoNow = is_android_bluetooth_sco_enabled();

        if (wantSco) {
            // Always cycle the SCO link when requesting HFP. After a
            // Bluetooth reconnection the old SCO session is dead but
            // g_scoEnabled may still be true — skipping the restart
            // leaves the audio route on the internal mic / A2DP.
            if (scoNow) { set_android_bluetooth_sco(false); }
            set_android_bluetooth_sco(true);
        } else if (scoNow) {
            set_android_bluetooth_sco(false);
        }

        thl::Logger::logf(thl::Logger::LogLevel::Info,
                          "thl.audio_io.audio_device_manager",
                          "Bluetooth profile set to %s (SCO %s)",
                          wantSco ? "HFP" : "A2DP",
                          wantSco ? "started" : "stopped");
    }
#else
    (void)profile;
#endif

    m_bluetooth_profile = profile;
    return true;
}

BluetoothProfile AudioDeviceManager::get_bluetooth_profile() const {
    return m_bluetooth_profile;
}

uint32_t AudioDeviceManager::get_sample_rate() const {
    if (m_impl->m_playback_device_initialised) { return m_impl->m_playback_device.sampleRate; }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_device.sampleRate; }
    if (m_impl->m_capture_device_initialised) { return m_impl->m_capture_device.sampleRate; }
    return m_sample_rate;
}

uint32_t AudioDeviceManager::get_capture_sample_rate() const {
#if defined(THL_PLATFORM_ANDROID)
    // AAudio lies about the SCO capture sample rate on some devices (reports
    // 48 kHz when the codec actually delivers 8/16 kHz) but on others the
    // HAL genuinely resamples to 48 kHz.  Use the measured delivery rate
    // from the capture callback when available — it reflects the actual
    // frame rate regardless of what the API reports.
    if (is_android_bluetooth_sco_enabled() &&
        get_current_input_device_name().find("Bluetooth SCO") != std::string::npos) {
        uint32_t measured = m_impl->m_capture_measured_rate.load(std::memory_order_relaxed);
        if (measured > 0) {
            thl::Logger::logf(thl::Logger::LogLevel::Info,
                              "thl.audio_io.audio_device_manager",
                              "Using measured SCO capture rate: %u",
                              measured);
            return measured;
        }
        // Measurement not ready yet — fall back to API-reported rate.
        // Callers should use waitForCaptureRateMeasurement() first when
        // accuracy is critical (e.g. before opening a WAV file).
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "thl.audio_io.audio_device_manager",
                          "SCO capture rate measurement not ready, "
                          "falling back to API-reported rate");
    }
#endif
    return get_sample_rate();
}

bool AudioDeviceManager::wait_for_capture_rate_measurement(uint32_t timeout_ms) const {
#if defined(THL_PLATFORM_ANDROID)
    if (!is_android_bluetooth_sco_enabled() || !m_capture_running.load(std::memory_order_relaxed) ||
        get_current_input_device_name().find("Bluetooth SCO") == std::string::npos) {
        return false;
    }

    constexpr uint32_t k_poll_interval_ms = 50;
    uint32_t elapsed = 0;
    while (elapsed < timeout_ms) {
        if (m_impl->m_capture_measured_rate.load(std::memory_order_relaxed) > 0) { return true; }
        std::this_thread::sleep_for(std::chrono::milliseconds(k_poll_interval_ms));
        elapsed += k_poll_interval_ms;
    }
    thl::Logger::logf(thl::Logger::LogLevel::Warning,
                      "thl.audio_io.audio_device_manager",
                      "Capture rate measurement timed out after %u ms",
                      timeout_ms);
    return false;
#else
    (void)timeout_ms;
    return false;
#endif
}

uint32_t AudioDeviceManager::get_buffer_size() const {
#if defined(THL_PLATFORM_ANDROID)
    if (m_impl->m_playback_device_initialised) {
        return m_impl->m_playback_prepared_period_size * m_impl->m_playback_periods;
    }
    if (m_impl->m_duplex_device_initialised) {
        return m_impl->m_duplex_prepared_period_size * m_impl->m_duplex_periods;
    }
    if (m_impl->m_capture_device_initialised) {
        return m_impl->m_capture_prepared_period_size * m_impl->m_capture_periods;
    }
#else
    if (m_impl->m_playback_device_initialised) { return m_impl->m_playback_prepared_period_size; }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_prepared_period_size; }
    if (m_impl->m_capture_device_initialised) { return m_impl->m_capture_prepared_period_size; }
#endif
    return 0;
}

uint32_t AudioDeviceManager::get_buffer_size(DeviceRole role) const {
    switch (role) {
        case DeviceRole::Playback:
            if (m_impl->m_playback_device_initialised)
#if defined(THL_PLATFORM_ANDROID)
                return m_impl->m_playback_prepared_period_size * m_impl->m_playback_periods;
#else
                return m_impl->m_playback_prepared_period_size;
#endif
            break;
        case DeviceRole::Capture:
            if (m_impl->m_capture_device_initialised)
#if defined(THL_PLATFORM_ANDROID)
                return m_impl->m_capture_prepared_period_size * m_impl->m_capture_periods;
#else
                return m_impl->m_capture_prepared_period_size;
#endif
            break;
        case DeviceRole::Duplex:
            if (m_impl->m_duplex_device_initialised)
#if defined(THL_PLATFORM_ANDROID)
                return m_impl->m_duplex_prepared_period_size * m_impl->m_duplex_periods;
#else
                return m_impl->m_duplex_prepared_period_size;
#endif
            break;
    }
    return get_buffer_size();
}

uint32_t AudioDeviceManager::get_output_latency_samples() const {
    if (!m_impl->m_playback_device_initialised && !m_impl->m_duplex_device_initialised) {
        return 0;
    }
#if defined(THL_PLATFORM_IOS)
    const double seconds = get_ios_output_latency_seconds();
    if (seconds > 0.0) {
        return static_cast<uint32_t>(std::lround(seconds * static_cast<double>(get_sample_rate())));
    }
#endif
    return m_impl->m_playback_device_initialised ? get_buffer_size(DeviceRole::Playback)
                                                 : get_buffer_size(DeviceRole::Duplex);
}

uint32_t AudioDeviceManager::get_period_size() const {
    // Prefer the actual callback frame count resolved from the first callback.
    if (m_impl->m_playback_device_initialised) {
        uint32_t const actual =
            m_impl->m_playback_actual_period_size.load(std::memory_order_relaxed);
        return actual > 0 ? actual : m_impl->m_playback_prepared_period_size;
    }
    if (m_impl->m_duplex_device_initialised) {
        uint32_t const actual = m_impl->m_duplex_actual_period_size.load(std::memory_order_relaxed);
        return actual > 0 ? actual : m_impl->m_duplex_prepared_period_size;
    }
    if (m_impl->m_capture_device_initialised) {
        uint32_t const actual =
            m_impl->m_capture_actual_period_size.load(std::memory_order_relaxed);
        return actual > 0 ? actual : m_impl->m_capture_prepared_period_size;
    }
    return get_buffer_size();
}

uint32_t AudioDeviceManager::get_period_size(DeviceRole role) const {
    switch (role) {
        case DeviceRole::Playback:
            if (m_impl->m_playback_device_initialised) {
                uint32_t const actual =
                    m_impl->m_playback_actual_period_size.load(std::memory_order_relaxed);
                return actual > 0 ? actual : m_impl->m_playback_prepared_period_size;
            }
            break;
        case DeviceRole::Capture:
            if (m_impl->m_capture_device_initialised) {
                uint32_t const actual =
                    m_impl->m_capture_actual_period_size.load(std::memory_order_relaxed);
                return actual > 0 ? actual : m_impl->m_capture_prepared_period_size;
            }
            break;
        case DeviceRole::Duplex:
            if (m_impl->m_duplex_device_initialised) {
                uint32_t const actual =
                    m_impl->m_duplex_actual_period_size.load(std::memory_order_relaxed);
                return actual > 0 ? actual : m_impl->m_duplex_prepared_period_size;
            }
            break;
    }
    return get_period_size();
}

uint32_t AudioDeviceManager::get_period_count() const {
    if (m_impl->m_playback_device_initialised) { return m_impl->m_playback_periods; }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_periods; }
    if (m_impl->m_capture_device_initialised) { return m_impl->m_capture_periods; }
    return 1;
}

uint32_t AudioDeviceManager::get_period_count(DeviceRole role) const {
    switch (role) {
        case DeviceRole::Playback:
            if (m_impl->m_playback_device_initialised) { return m_impl->m_playback_periods; }
            break;
        case DeviceRole::Capture:
            if (m_impl->m_capture_device_initialised) { return m_impl->m_capture_periods; }
            break;
        case DeviceRole::Duplex:
            if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_periods; }
            break;
    }
    return 1;
}

uint32_t AudioDeviceManager::get_burst_size() const {
    if (m_impl->m_playback_device_initialised && m_impl->m_playback_burst_size > 0) {
        return m_impl->m_playback_burst_size;
    }
    if (m_impl->m_duplex_device_initialised && m_impl->m_duplex_burst_size > 0) {
        return m_impl->m_duplex_burst_size;
    }
    if (m_impl->m_capture_device_initialised && m_impl->m_capture_burst_size > 0) {
        return m_impl->m_capture_burst_size;
    }
    return get_period_size();
}

uint32_t AudioDeviceManager::get_burst_size(DeviceRole role) const {
    switch (role) {
        case DeviceRole::Playback:
            if (m_impl->m_playback_device_initialised && m_impl->m_playback_burst_size > 0) {
                return m_impl->m_playback_burst_size;
            }
            break;
        case DeviceRole::Capture:
            if (m_impl->m_capture_device_initialised && m_impl->m_capture_burst_size > 0) {
                return m_impl->m_capture_burst_size;
            }
            break;
        case DeviceRole::Duplex:
            if (m_impl->m_duplex_device_initialised && m_impl->m_duplex_burst_size > 0) {
                return m_impl->m_duplex_burst_size;
            }
            break;
    }
    return get_period_size(role);
}

uint32_t AudioDeviceManager::get_num_input_channels() const {
    if (m_impl->m_capture_device_initialised) { return m_impl->m_capture_device.capture.channels; }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_device.capture.channels; }
    return m_num_input_channels;
}

uint32_t AudioDeviceManager::get_num_output_channels() const {
    if (m_impl->m_playback_device_initialised) {
        return m_impl->m_playback_device.playback.channels;
    }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_device.playback.channels; }
    return m_num_output_channels;
}

std::string AudioDeviceManager::get_current_output_device_name() const {
#if defined(THL_PLATFORM_IOS)
    return get_ios_current_output_route_name();
#elif defined(THL_PLATFORM_ANDROID)
    {
        int32_t device_id = 0;
        if (m_impl->m_playback_device_initialised) {
            device_id = m_impl->m_playback_device.playback.id.aaudio;
        } else if (m_impl->m_duplex_device_initialised) {
            device_id = m_impl->m_duplex_device.playback.id.aaudio;
        }
        return get_android_active_output_device_name(device_id);
    }
#else
    if (m_impl->m_playback_device_initialised) { return m_impl->m_playback_device.playback.name; }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_device.playback.name; }
    return {};
#endif
}

std::string AudioDeviceManager::get_current_input_device_name() const {
#if defined(THL_PLATFORM_IOS)
    return get_ios_current_input_route_name();
#elif defined(THL_PLATFORM_ANDROID)
    {
        int32_t device_id = 0;
        if (m_impl->m_capture_device_initialised) {
            device_id = m_impl->m_capture_device.capture.id.aaudio;
        } else if (m_impl->m_duplex_device_initialised) {
            device_id = m_impl->m_duplex_device.capture.id.aaudio;
        }
        return get_android_active_input_device_name(device_id);
    }
#else
    if (m_impl->m_capture_device_initialised) { return m_impl->m_capture_device.capture.name; }
    if (m_impl->m_duplex_device_initialised) { return m_impl->m_duplex_device.capture.name; }
    return {};
#endif
}

void AudioDeviceManager::process_callbacks(DeviceRole role,
                                           void* device_ptr,
                                           float* output,
                                           const float* input,
                                           uint32_t frame_count) {
    auto* device = static_cast<ma_device*>(device_ptr);
    if (!device) { return; }

    // First, so that the time between two callbacks is the time between their starts.
    m_impl->m_xruns.callback_started(role, core::uptime_ns(), frame_count);

    // Select per-role state.
    RCU<std::vector<AudioIODeviceCallback*>> const* callbacks = nullptr;
    std::atomic<bool>* audio_thread_registered = nullptr;
    uint32_t max_chunk_size = 0;
    std::atomic<uint32_t>* actual_period_size = nullptr;

    switch (role) {
        case DeviceRole::Playback:
            callbacks = &m_playback_callbacks;
            audio_thread_registered = &m_playback_audio_thread_registered;
            max_chunk_size = m_impl->m_playback_prepared_period_size;
            actual_period_size = &m_impl->m_playback_actual_period_size;
            break;
        case DeviceRole::Capture:
            callbacks = &m_capture_callbacks;
            audio_thread_registered = &m_capture_audio_thread_registered;
            max_chunk_size = m_impl->m_capture_prepared_period_size;
            actual_period_size = &m_impl->m_capture_actual_period_size;
            break;
        case DeviceRole::Duplex:
            callbacks = &m_duplex_callbacks;
            audio_thread_registered = &m_duplex_audio_thread_registered;
            max_chunk_size = m_impl->m_duplex_prepared_period_size;
            actual_period_size = &m_impl->m_duplex_actual_period_size;
            break;
    }

    if (!callbacks || !audio_thread_registered) { return; }

    // Record the true period size from the first callback for reporting via
    // getPeriodSize(); a mismatch with the prepared period is logged through the
    // real-time queue (FirstCallbackPeriod.h).
    audio_io::note_first_callback_period(*actual_period_size,
                                         frame_count,
                                         max_chunk_size,
                                         static_cast<int>(role));

#if defined(THL_PLATFORM_ANDROID)
    // Measure actual capture delivery rate by timing callbacks.
    // Only needed for SCO devices where Android lies about the rate.
    if (role == DeviceRole::Capture &&
        m_impl->m_capture_measure_rate.load(std::memory_order_relaxed) &&
        m_impl->m_capture_measured_rate.load(std::memory_order_relaxed) == 0) {
        auto now_us = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                                std::chrono::steady_clock::now().time_since_epoch())
                                                .count());

        uint64_t first_us = m_impl->m_capture_first_callback_us.load(std::memory_order_relaxed);
        if (first_us == 0) {
            m_impl->m_capture_first_callback_us.store(now_us, std::memory_order_relaxed);
            m_impl->m_capture_total_frames.store(frame_count, std::memory_order_relaxed);
        } else {
            uint64_t total =
                m_impl->m_capture_total_frames.load(std::memory_order_relaxed) + frame_count;
            m_impl->m_capture_total_frames.store(total, std::memory_order_relaxed);

            if (total >= Impl::k_rate_calibration_frames) {
                uint64_t elapsed_us = now_us - first_us;
                if (elapsed_us > 0) {
                    uint32_t measured =
                        static_cast<uint32_t>((total * 1000000ULL + elapsed_us / 2) / elapsed_us);
                    // Snap to nearest standard rate
                    constexpr uint32_t k_std_rates[] = {8000, 16000, 32000, 48000};
                    uint32_t best = measured;
                    uint32_t best_dist = UINT32_MAX;
                    for (uint32_t sr : k_std_rates) {
                        uint32_t dist = measured > sr ? measured - sr : sr - measured;
                        if (dist < best_dist) {
                            best_dist = dist;
                            best = sr;
                        }
                    }
                    m_impl->m_capture_measured_rate.store(best, std::memory_order_relaxed);
                    THL_LOG_RT_INFO("thl.audio_io.audio_device_manager",
                                    "Capture rate measurement: %u frames in %llu us "
                                    "= %u Hz (snapped to %u Hz)",
                                    static_cast<uint32_t>(total),
                                    static_cast<unsigned long long>(elapsed_us),
                                    measured,
                                    best);
                }
            }
        }
    }
#endif

    // One-time RCU reader registration for this audio thread.
    if (!audio_thread_registered->load(std::memory_order_relaxed)) [[unlikely]] {
        callbacks->register_reader_thread();
        audio_thread_registered->store(true, std::memory_order_relaxed);
    }

    uint32_t output_channels = device->playback.channels;
    uint32_t input_channels = device->capture.channels;
    if (output_channels == 0 && input_channels == 0) { return; }

#if defined(THL_DEBUG) && !defined(THL_PLATFORM_IOS_SIMULATOR)
    // {
    //     static uint32_t callbackCounter = 0;
    //     if (frameCount != actualPeriodSize->load(std::memory_order_relaxed)) {
    //         thl::Logger::logf(thl::Logger::LogLevel::Warning,
    //                            "thl.audio_io.audio_device_manager",
    //                            "Callback #%u: frameCount %u, prepared %u, previous %u (role %d)",
    //                            callbackCounter, frameCount, maxChunkSize,
    //                            actualPeriodSize->load(std::memory_order_relaxed),
    //                            static_cast<int>(role));
    //         actualPeriodSize->store(frameCount, std::memory_order_relaxed);
    //     }
    //     if (callbackCounter % 100 == 0) {
    //         thl::Logger::logf(thl::Logger::LogLevel::Debug,
    //                            "thl.audio_io.audio_device_manager",
    //                            "Callback #%u: frameCount %u, prepared %u, previous %u (role %d)",
    //                            callbackCounter, frameCount, maxChunkSize,
    //                            actualPeriodSize->load(std::memory_order_relaxed),
    //                            static_cast<int>(role));
    //     }
    //     ++callbackCounter;
    // }
#endif

    // Zero output so callbacks can additively mix.
    if (output && output_channels > 0) {
        std::memset(output, 0, static_cast<size_t>(frame_count) * output_channels * sizeof(float));
    }

    float* safe_output = output_channels > 0 ? output : nullptr;
    const float* safe_input = input_channels > 0 ? input : nullptr;

    // The block's host time (Apple: the render timestamp), minus one block so that
    // adding get_output_latency_samples() (iOS: outputLatency + IOBufferDuration) gives
    // `mHostTime + outputLatency`, the time its first frame is heard (LinkKit).
    const double us_per_frame =
        device->sampleRate > 0 ? 1e6 / static_cast<double>(device->sampleRate) : 0.0;
    const std::optional<int64_t> block_host_us = [&]() -> std::optional<int64_t> {
#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
        if (role == DeviceRole::Capture || us_per_frame <= 0.0) { return std::nullopt; }
        RenderClock& clock = role == DeviceRole::Playback ? m_impl->m_playback_render_clock
                                                          : m_impl->m_duplex_render_clock;
        // A new render: its frames start at its timestamp. miniaudio may call back more
        // than once per render (duplex, deinterleaving), so later calls in the same
        // render are dated by the frames delivered since.
        if (const uint64_t ticks = clock.m_ticks.exchange(0, std::memory_order_relaxed);
            ticks != 0) {
            clock.m_base_ticks = ticks;
            clock.m_base_frames = clock.m_frames.load(std::memory_order_relaxed);
            clock.m_delivered = 0;
            clock.m_valid = true;
        }
        // No render seen for several renders' worth of frames: the unit that carried the
        // notification is gone. Give no time rather than a stale one.
        if (clock.m_valid &&
            clock.m_delivered > 4ULL * std::max<uint64_t>(clock.m_base_frames, frame_count)) {
            clock.m_valid = false;
        }
        const uint64_t delivered = clock.m_delivered;
        clock.m_delivered += frame_count;
        if (!clock.m_valid) { return std::nullopt; }
        return std::llround(static_cast<double>(clock.m_base_ticks) * m_impl->m_ticks_to_us) -
               std::llround(static_cast<double>(clock.m_base_frames) * us_per_frame) +
               std::llround(static_cast<double>(delivered) * us_per_frame);
#else
        return std::nullopt;
#endif
    }();

    // Process in chunks no larger than preparedPeriodSize to avoid overflowing
    // internal DSP buffers allocated by prepare_to_play().
    uint32_t frames_remaining = frame_count;
    uint32_t offset = 0;

    while (frames_remaining > 0) {
        uint32_t chunk =
            (max_chunk_size > 0) ? std::min(frames_remaining, max_chunk_size) : frames_remaining;

        float* chunk_out =
            safe_output ? safe_output + static_cast<size_t>(offset) * output_channels : nullptr;
        const float* chunk_in =
            safe_input ? safe_input + static_cast<size_t>(offset) * input_channels : nullptr;

        const int64_t chunk_host_us =
            block_host_us.value_or(0) + std::llround(static_cast<double>(offset) * us_per_frame);
        callbacks->read([&](const auto& list) {
            for (auto* cb : list) {
                if (block_host_us) { cb->set_block_host_time_us(chunk_host_us); }
                cb->process(chunk_out, chunk_in, chunk, input_channels, output_channels);
            }
        });

        offset += chunk;
        frames_remaining -= chunk;
    }
}

void AudioDeviceManager::data_callback(void* p_device_void,
                                       void* p_output,
                                       const void* p_input,
                                       uint32_t frame_count) {
    auto* p_device = static_cast<ma_device*>(p_device_void);
    auto* user_data = static_cast<DeviceUserData*>(p_device->pUserData);
    if (!user_data || !user_data->m_manager) { return; }

    user_data->m_manager->process_callbacks(user_data->m_role,
                                            p_device,
                                            static_cast<float*>(p_output),
                                            static_cast<const float*>(p_input),
                                            frame_count);

    // Right before miniaudio writes these frames (once this returns), on ALSA: the playback
    // writes ahead of the hardware again if they fell behind (AlsaPlaybackLead.h); past a
    // stream's start that is an underrun. Nothing on another backend or for capture.
    Impl& impl = *user_data->m_manager->m_impl;
    audio_io::AlsaPlaybackLead& lead = impl.playback_lead(user_data->m_role);
    if (lead.keep_lead(playback_device_frames(*p_device, frame_count)) ==
        audio_io::LeadStep::Underrun) {
        impl.m_xruns.count(audio_io::XrunSide::Playback);
    }
}

void AudioDeviceManager::notification_callback(const void* p_notification_void) {
    auto* p_notification = static_cast<const ma_device_notification*>(p_notification_void);
    auto* user_data = static_cast<DeviceUserData*>(p_notification->pDevice->pUserData);
    if (!user_data || !user_data->m_manager) { return; }

#if defined(THL_PLATFORM_MACOS) || defined(THL_PLATFORM_IOS)
    // A reroute may re-create the output unit (macOS): put the render notification back.
    auto* impl = user_data->m_manager->m_impl.get();
    if (p_notification->type == ma_device_notification_type_rerouted &&
        user_data->m_role != DeviceRole::Capture &&
        impl->m_context.backend == ma_backend_coreaudio) {
        attach_render_clock(*p_notification->pDevice,
                            user_data->m_role == DeviceRole::Playback
                                ? impl->m_playback_render_clock
                                : impl->m_duplex_render_clock);
    }
#endif

    // On ALSA the device's own thread, before its first read or write: an xrun the backend
    // logs on this thread is this role's.
    audio_io::XrunMonitor& xruns = user_data->m_manager->m_impl->m_xruns;
    if (p_notification->type == ma_device_notification_type_started) {
        xruns.device_started(user_data->m_role);
        // A PCM started anew, on an empty ring: its first correction is the start's.
        user_data->m_manager->m_impl->playback_lead(user_data->m_role).restart();
    }
    // A stream the backend started again itself, or anew: its first callback is no late one.
    if (p_notification->type == ma_device_notification_type_started ||
        p_notification->type == ma_device_notification_type_rerouted ||
        p_notification->type == ma_device_notification_type_interruption_ended) {
        xruns.restart(user_data->m_role);
    }

    auto cb = atomic_load(user_data->m_manager->m_notification_callback);
    if (cb) { (*cb)(to_notification_type(p_notification->type)); }
}

void AudioDeviceManager::static_log_callback(void* p_user_data,
                                             uint32_t level,
                                             const char* p_message) {
    auto* impl = static_cast<Impl*>(p_user_data);
    if (!impl || !impl->m_log_callback) { return; }

    // Miniaudio levels: 1=error, 2=warning, 3=info, 4=debug.
    Logger::LogLevel normalised;
    switch (level) {
        case 1: normalised = Logger::LogLevel::Error; break;
        case 2: normalised = Logger::LogLevel::Warning; break;
        case 3: normalised = Logger::LogLevel::Info; break;
        case 4: normalised = Logger::LogLevel::Debug; break;
        default: normalised = Logger::LogLevel::Info; break;
    }
    impl->m_log_callback(normalised, p_message);
}

}  // namespace thl::inline THL_ABI_NAMESPACE
