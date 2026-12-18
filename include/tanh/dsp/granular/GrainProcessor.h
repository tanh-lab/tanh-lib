#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/BaseProcessor.h>
#include <tanh/dsp/audio/AudioDataStore.h>
#include <tanh/dsp/granular/GrainEngine.h>
#include <tanh/dsp/granular/GrainVisualizationListener.h>
#include <tanh/dsp/granular/GrainVisualizer.h>
#include <tanh/dsp/granular/GranularTypes.h>
#include <tanh/dsp/granular/VoiceParams.h>
#include <tanh/dsp/sampler/SamplePlayer.h>
#include <tanh/dsp/sampler/SampleView.h>
#include <tanh/dsp/slicing/SliceMap.h>
#include <tanh/dsp/utils/ADSR.h>
#include <tanh/dsp/utils/SmoothedValue.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE::dsp::granular {

// Where a voice's grains fall in its next block: the first `m_next` frames in,
// then every `m_interval` while the density holds.
struct GrainSchedule {
    uint32_t m_next = 0;
    uint32_t m_interval = 1;
    bool m_active = false;
};

// One granular voice: the BaseProcessor facade the host subclasses to bind
// parameters. It owns what is common to every engine mode — the parameter
// snapshot, the master ADSR and note logic, the mode-change fade — and
// dispatches each block to one of two pre-allocated components: the
// GrainEngine (Position / Loop) or a sampler::SamplePlayer (Sample), both
// reading the pitch banks of an AudioDataStore as alternative sources. The
// components never see the parameter system.
class TANH_API GrainProcessorImpl : public thl::dsp::BaseProcessor {
public:
    explicit GrainProcessorImpl(thl::dsp::audio::AudioDataStore& audio_store);
    ~GrainProcessorImpl() override;
    // The engines hold references into this object: never copied.
    GrainProcessorImpl(const GrainProcessorImpl&) = delete;
    GrainProcessorImpl& operator=(const GrainProcessorImpl&) = delete;

    void prepare(const double& sample_rate,
                 const size_t& samples_per_block,
                 const size_t& num_channels) override;
    void process(thl::core::BufferView buffer, uint32_t modulation_offset = 0) override;

    void reset_grains();

    /// Opt in after prepare(), off the audio thread. The host must provide
    /// ScrubEnabled through get_parameter_bool() when opting in.
    void prepare_scrubbing() {
        m_scrub.prepare(m_sample_rate);
        m_player.prepare_scrubbing();
    }

    /// Audio thread, before process(). Hold true for a gesture or automation
    /// lane. ScrubEnabled permits this override and Position supplies its
    /// continuous target. Independent of Playing. Ignored in Granular Position.
    void set_scrub_active(bool active) noexcept { m_scrub_requested = active; }

    bool is_active() const { return m_envelope.is_active(); }
    // The master ADSR, read-only — e.g. for the host to publish its stage and
    // level for display. Audio thread only, between process() calls.
    const thl::dsp::utils::ADSR& get_envelope() const { return m_envelope; }
    // Running counts a host compares between reads (they wrap at 2^32) and
    // the gate as last seen — e.g. to clock or gate a modulator from this
    // voice. Audio thread only, between process() calls.
    [[nodiscard]] uint32_t grains_triggered() const { return m_grain_engine.triggered_count(); }
    /// Seeds the grains' randomness (spread, temperature), which otherwise
    /// starts from std::random_device: for tests that compare renders. Not
    /// while audio runs.
    void seed(uint32_t value) { m_grain_engine.seed(value); }
    [[nodiscard]] uint32_t notes_started() const { return m_notes_started; }
    [[nodiscard]] bool gate_held() const { return m_last_playing_state; }
    // When this voice's grains start in the next block, from the trigger clock
    // as the last block left it — e.g. to start a modulator on a grain in the
    // same block, ahead of render. Inactive while the voice is silent, plays
    // the Sample mode or has finished its one pass. A note-on in the next
    // block restarts the clock, and a density change there moves every grain
    // after the first. Audio thread only, between process() calls.
    [[nodiscard]] GrainSchedule grain_schedule() const;

    void set_visualization_listener(GrainVisualizationListener* listener);
    void add_visualization_listener(GrainVisualizationListener* listener);
    void remove_visualization_listener(GrainVisualizationListener* listener);
    void set_visualization_update_rate(float fps);

protected:
    enum Parameter {
        Playing,
        Volume,

        Size,
        Density,
        Velocity,

        TemperatureSize,
        TemperaturePosition,
        TemperatureVelocity,

        SampleIndex,
        SampleStart,
        SampleWindow,
        SampleLoopPoint,

        ChannelModeParam,
        Spread,

        EngineModeParam,
        Position,
        Spray,
        Tilt,

        GrainWindowShape,
        GrainWindowTilt,

        EnvelopeAttack,
        EnvelopeDecay,
        EnvelopeSustain,
        EnvelopeRelease,
        EnvelopeAttackCurve,
        EnvelopeDecayCurve,
        EnvelopeReleaseCurve,

        // Slicing on/off, Loop / one-shot and Loop Snap: plain bools, not
        // modulation targets. The slice map itself comes through
        // read_slice_map().
        SlicerEnabled,
        LoopEnabled,
        LoopSnap,
        ScrubEnabled,  // plain bool, default false. Position remains the modulation target.

        NumParameters
    };

private:
    // Template wrapper for get_parameter
    template <typename T>
    T get_parameter(Parameter parameter, uint32_t modulation_offset = 0);

    virtual float get_parameter_float(Parameter parameter, uint32_t modulation_offset = 0) = 0;
    virtual bool get_parameter_bool(Parameter parameter, uint32_t modulation_offset = 0) = 0;
    virtual int get_parameter_int(Parameter parameter, uint32_t modulation_offset = 0) = 0;

    // The host's slice map for this voice's engine, copied once per block
    // when SlicerEnabled is set. Return false (the default) for no map:
    // slicing is then off whatever the flag says. Called on the audio
    // thread: no locks, no allocation — a seqlock / atomic copy, nothing more.
    virtual bool read_slice_map(slicing::SliceMap& /*out*/) { return false; }

    // A host with different marker semantics can convert the three region
    // controls using the same slice snapshot as playback. Audio thread.
    virtual void map_region(VoiceParams&) const noexcept {}

    // process() in order:
    AudioBlock begin_block(thl::core::BufferView& buffer);  // pointers, clear
    // The one place the parameter system is read: once per process() call,
    // clamped into the ranges the components rely on.
    VoiceParams read_params(uint32_t modulation_offset);
    void update_envelope(const VoiceParams& params);   // hand the ADSR this block's values
    void update_mode_fade(const VoiceParams& params);  // mode-switch state machine
    void handle_gate(const VoiceParams& params);       // note-on / note-off edges
    bool is_sounding() const;
    void silence();          // envelope idle or no sample: drop grains, head, viz
    void refresh_sources();  // one SampleView per pitch bank, rebuilt per load
    void reset_player();     // tells the visualisation first
    void render_engine(const AudioBlock& block, const VoiceParams& params);
    bool render_player(const AudioBlock& block, const VoiceParams& params);
    void apply_voice_gain(const AudioBlock& block, const VoiceParams& params);
    void report_visualization();

    thl::dsp::utils::ADSR m_envelope;
    thl::dsp::audio::AudioDataStore& m_audio_store;

    double m_sample_rate = 48000.0;
    size_t m_channels = 2;

    // Shared collaborators, declared before the components that hold them.
    GrainVisualizer m_viz;
    // Both components pre-allocated: a mode switch is a dispatch change after
    // the fade, never an allocation.
    GrainEngine m_grain_engine;
    sampler::SamplePlayer m_player;
    sampler::ScrubHead m_scrub;
    bool m_scrub_requested{false};
    // Shortest region a Window near 0 leaves the scan head (the player's
    // own minimum span, see PlayerSettings::m_min_loop_seconds).
    size_t m_min_region_frames{1};

    // The store's banks as views, rebuilt when its load generation changes.
    static constexpr size_t k_max_sources = 128;
    std::vector<sampler::SampleView> m_sources;
    uint32_t m_sources_generation{0};
    bool m_sources_valid{false};

    // The player renders the source's channels here, then the channel mode
    // maps them into the mix scratch (k_max_channel_support x max block).
    size_t m_scratch_frames{0};
    std::vector<float> m_head_scratch;
    std::vector<float> m_mix_scratch;

    // Note logic
    bool m_last_playing_state{false};
    uint32_t m_notes_started{0};  // rising gates, see notes_started()
    bool m_was_sounding{false};   // silence() runs once per idle stretch
    size_t m_playback_elapsed_samples{0};
    // One-shot latch: the head reached End and the envelope was released.
    // While the gate is still held the ADSR reaching idle must not re-trigger
    // a note-on (handle_gate would, on !envelope_active). Clears when the
    // gate falls, on a mode switch and on reset.
    bool m_one_shot_done{false};

    // Engine mode. The active mode only changes once the mode-change fade has
    // reached silence, so a switch on a sounding voice never clicks.
    EngineMode m_active_mode{EngineMode::GranularLoop};
    float m_mode_gain{1.0f};
    float m_mode_gain_step{1.0f};

    // Volume is a per-sub-block constant in VoiceParams; without a ramp a
    // modulated step lands straight on the output. The ADSR already moves per
    // sample, so this is the only unsmoothed term in the voice gain.
    thl::dsp::utils::SmoothedValue m_volume_smoother;
    bool m_mode_fade_out{false};
};

// Template specializations for get_parameter
template <>
inline float GrainProcessorImpl::get_parameter<float>(Parameter p, uint32_t modulation_offset) {
    return get_parameter_float(p, modulation_offset);
}
template <>
inline bool GrainProcessorImpl::get_parameter<bool>(Parameter p, uint32_t modulation_offset) {
    return get_parameter_bool(p, modulation_offset);
}
template <>
inline int GrainProcessorImpl::get_parameter<int>(Parameter p, uint32_t modulation_offset) {
    return get_parameter_int(p, modulation_offset);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::granular
