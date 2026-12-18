#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Numbers.h>
#include <tanh/dsp/granular/ChannelMixer.h>
#include <tanh/dsp/granular/GrainEngine.h>
#include <tanh/dsp/granular/GrainVisualizer.h>
#include <tanh/dsp/granular/GranularTypes.h>
#include <tanh/dsp/granular/HeadPolicy.h>
#include <tanh/dsp/sampler/SampleView.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>

namespace thl::inline THL_ABI_NAMESPACE::dsp::granular {

GrainEngine::GrainEngine() : m_random_generator(std::random_device{}()), m_uni_dist(0.0f, 1.0f) {}

void GrainEngine::prepare(double sample_rate, size_t num_channels) {
    m_sample_rate = sample_rate;
    m_channels = std::min(num_channels, k_max_channel_support);
    // Grains sized at the old rate must not survive a re-prepare.
    deactivate_all();
    m_next_grain_time = 0;
    m_loop_head.reset();
    m_position_head.reset();
}

HeadPolicy& GrainEngine::head_for(HeadMode mode) {
    return mode == HeadMode::Spray ? static_cast<HeadPolicy&>(m_position_head)
                                   : static_cast<HeadPolicy&>(m_loop_head);
}

const HeadPolicy& GrainEngine::head_for(HeadMode mode) const {
    return mode == HeadMode::Spray ? static_cast<const HeadPolicy&>(m_position_head)
                                   : static_cast<const HeadPolicy&>(m_loop_head);
}

bool GrainEngine::any_grain_active() const {
    return std::ranges::any_of(m_grains, [](const Grain& g) { return g.m_active; });
}

void GrainEngine::reset_schedule(HeadMode mode) {
    m_next_grain_time = 0;
    head_for(mode).reset();
}

void GrainEngine::deactivate_all() {
    for (size_t gi = 0; gi < m_grains.size(); ++gi) {
        if (!m_grains[gi].m_active) { continue; }
        m_grains[gi].m_active = false;
        if (m_viz != nullptr) { m_viz->grain_finished(static_cast<int>(gi)); }
    }
}

void GrainEngine::render(std::span<const sampler::SampleView> sources,
                         size_t source,
                         const GrainParams& params,
                         HeadMode mode,
                         float* const* out,
                         size_t num_channels,
                         size_t num_frames,
                         size_t elapsed_samples) {
    m_block_sources = sources;
    update_trigger_rate(params.m_density);
    const Source src = select_source(sources, source);
    if (src.m_index != m_current_source) {
        m_current_source = src.m_index;
        m_next_grain_time = 0;  // a source switch retriggers at once
    }
    HeadPolicy& head = head_for(mode);
    const LoopRegion region = head.region(src.m_frames, params.m_head);
    for (size_t gi = 0; gi < m_grains.size(); ++gi) {
        if (m_grains[gi].m_active) { prime_grain(gi, sources, params); }
    }

    switch (params.m_channel_mode) {
        case ChannelMode::MonoToStereo:
            render_frames<ChannelMode::MonoToStereo>(out,
                                                     num_channels,
                                                     num_frames,
                                                     params,
                                                     src,
                                                     region,
                                                     mode,
                                                     elapsed_samples);
            break;
        case ChannelMode::TrueStereo:
            render_frames<ChannelMode::TrueStereo>(out,
                                                   num_channels,
                                                   num_frames,
                                                   params,
                                                   src,
                                                   region,
                                                   mode,
                                                   elapsed_samples);
            break;
        default:
            render_frames<ChannelMode::TrueMultichannel>(out,
                                                         num_channels,
                                                         num_frames,
                                                         params,
                                                         src,
                                                         region,
                                                         mode,
                                                         elapsed_samples);
            break;
    }

    report_visualization(num_frames, src);
}

void GrainEngine::prime_grain(size_t index,
                              std::span<const sampler::SampleView> sources,
                              const GrainParams& params) {
    Grain& grain = m_grains[index];
    m_grain_sources[index] = grain.m_sample_index < sources.size() ? sources[grain.m_sample_index]
                                                                   : sampler::SampleView{};
    float const pan = 0.5f + (grain.m_position_spread - 0.5f) * params.m_spread;
    float const compensation =
        params.m_channel_mode == ChannelMode::MonoToStereo ? 1.0f : k_stereo_energy_compensation;
    grain.m_gain_left = (1.0f - pan) * compensation;
    grain.m_gain_right = pan * compensation;
}

template <ChannelMode M>
void GrainEngine::render_frames(float* const* out,
                                size_t num_channels,
                                size_t num_frames,
                                const GrainParams& params,
                                const Source& src,
                                const LoopRegion& region,
                                HeadMode mode,
                                size_t elapsed_samples) {
    size_t const write_channels = std::min(m_channels, num_channels);

    HeadPolicy& head = head_for(mode);
    auto* scrub = mode == HeadMode::Scan ? params.m_scrub : nullptr;
    if (scrub && scrub->active() && !head.finished() && src.m_frames && region.size()) {
        scrub->bind(region, src.m_frames);
    } else {
        scrub = nullptr;
    }
    for (size_t i = 0; i < num_frames; ++i) {
        if (scrub) {
            // Only new grains move. Leave the schedule and existing grains alone.
            auto const position = scrub->step();
            if (!m_next_grain_time) { m_loop_head.set_scan_position(region, position, true); }
        }
        trigger_due_grain(src, region, params, head, elapsed_samples + i);

        channel_mixer::Frame frame{};
        for (size_t gi = 0; gi < m_grains.size(); ++gi) {
            Grain& grain = m_grains[gi];
            if (!grain.m_active) { continue; }
            const sampler::SampleView& view = m_grain_sources[gi];

            if (view.valid()) {
                float const envelope =
                    m_window.at(grain.phase(), grain.m_window_shape, grain.m_window_tilt);
                float const position = grain.source_position();
                if constexpr (M == ChannelMode::MonoToStereo) {
                    float mono = 0.0f;
                    for (size_t ch = 0; ch < view.m_num_channels; ++ch) {
                        mono += sampler::interpolate_wrapped(view.m_channels[ch],
                                                             view.m_num_frames,
                                                             position);
                    }
                    if (view.m_num_channels > 1) {
                        mono /= static_cast<float>(view.m_num_channels);
                    }
                    mono *= envelope;
                    frame[0] += mono * grain.m_gain_left;
                    frame[1] += mono * grain.m_gain_right;
                } else if constexpr (M == ChannelMode::TrueStereo) {
                    float const s0 = sampler::interpolate_wrapped(view.m_channels[0],
                                                                  view.m_num_frames,
                                                                  position);
                    float const s1 = view.m_num_channels > 1
                                         ? sampler::interpolate_wrapped(view.m_channels[1],
                                                                        view.m_num_frames,
                                                                        position)
                                         : s0;
                    frame[0] += s0 * envelope * grain.m_gain_left;
                    frame[1] += s1 * envelope * grain.m_gain_right;
                } else {
                    size_t const channels = std::min(m_channels, view.m_num_channels);
                    for (size_t ch = 0; ch < channels; ++ch) {
                        float const s = sampler::interpolate_wrapped(view.m_channels[ch],
                                                                     view.m_num_frames,
                                                                     position);
                        frame[ch] +=
                            s * envelope * ((ch % 2 == 0) ? grain.m_gain_left : grain.m_gain_right);
                    }
                }
            }

            grain.m_current_position++;
            if (grain.m_current_position >= grain.m_grain_size) {
                grain.m_active = false;
                if (m_viz != nullptr) { m_viz->grain_finished(static_cast<int>(gi)); }
            }
        }

        for (size_t ch = 0; ch < write_channels; ++ch) { out[ch][i] = frame[ch]; }
        // Channels the engine was not prepared for are silent, not stale.
        for (size_t ch = write_channels; ch < num_channels; ++ch) { out[ch][i] = 0.0f; }
    }
    if (scrub) { m_loop_head.set_scan_position(region, scrub->position(), false); }
}

void GrainEngine::update_trigger_rate(float density) {
    // Density maps exponentially in rate so equal knob travel gives equal
    // rate ratios. (Clamped in the snapshot: an LFO trough can't collapse
    // the trigger rate and silence a held voice.)
    float const rate = k_min_grain_rate * std::pow(k_max_grain_rate / k_min_grain_rate, density);
    m_min_grain_interval = static_cast<size_t>(m_sample_rate / rate);
}

GrainEngine::Source GrainEngine::select_source(std::span<const sampler::SampleView> sources,
                                               size_t index) {
    Source src;
    if (sources.empty()) { return src; }
    src.m_index = std::min(index, sources.size() - 1);
    const sampler::SampleView& view = sources[src.m_index];
    src.m_valid = view.valid();
    src.m_frames = src.m_valid ? view.m_num_frames : 0;
    src.m_channels = std::max<size_t>(1, view.m_num_channels);
    return src;
}

void GrainEngine::trigger_due_grain(const Source& src,
                                    const LoopRegion& region,
                                    const GrainParams& params,
                                    HeadPolicy& head,
                                    size_t elapsed_samples) {
    if (m_next_grain_time > 0) {
        m_next_grain_time--;
        return;
    }
    trigger_grain(src, region, params, head, elapsed_samples);
    m_next_grain_time = m_min_grain_interval - 1;
}

void GrainEngine::report_visualization(size_t num_frames, const Source& src) {
    if (m_viz == nullptr || src.m_frames == 0 || !m_viz->grain_frame_due(num_frames)) { return; }
    auto const total_f = static_cast<float>(src.m_frames);
    m_viz->report_master_level();
    for (size_t gi = 0; gi < m_grains.size(); ++gi) {
        auto const& grain = m_grains[gi];
        if (!grain.m_active) { continue; }
        m_viz->grain_updated(static_cast<int>(gi),
                             grain.source_position() / total_f,
                             m_window.at(grain.phase(), grain.m_window_shape, grain.m_window_tilt));
    }
}

void GrainEngine::trigger_grain(const Source& src,
                                const LoopRegion& region,
                                const GrainParams& params,
                                HeadPolicy& head,
                                size_t elapsed_samples) {
    if (head.finished()) { return; }
    Grain* grain = find_free_grain();
    if (grain == nullptr || !src.m_valid) { return; }

    // Draw order matters for the RNG stream: size, velocity, head, pan.
    size_t grain_size = calculate_grain_size(params.m_size, params.m_temperature_size);
    float const velocity =
        std::max(calculate_velocity(params.m_pitch, params.m_temperature_pitch), k_min_grain_pitch);

    if (region.size() == 0) { return; }
    float const temperature =
        apply_temperature_ramp(params.m_temperature_position, elapsed_samples);
    FramePos const start = head.pick_start(region,
                                           temperature,
                                           m_min_grain_interval,
                                           params.m_head,
                                           m_random_generator);
    if (start == k_no_grain) { return; }  // the one-shot scan is over

    size_t const covered = fit_to_region(start, region, velocity, grain_size);
    if (covered == 0) { return; }

    // In a reversed region the grain enters at the mirrored frame and runs
    // backwards: negative velocity, so it covers [start - covered, start].
    start_grain(*grain,
                region.physical(start),
                grain_size,
                region.m_reverse ? -velocity : velocity,
                src.m_index,
                params);
    prime_grain(static_cast<size_t>(grain - m_grains.data()), m_block_sources, params);
    ++m_triggered_count;

    if (m_viz == nullptr) { return; }
    auto const total = static_cast<float>(src.m_frames);
    float const duration_ms =
        static_cast<float>(grain_size) / static_cast<float>(m_sample_rate) * 1000.0f;
    // Signed like the grain itself: a reversed grain covers [start - length, start].
    m_viz->grain_triggered(static_cast<int>(grain - m_grains.data()),
                           static_cast<float>(region.physical(start)) / total,
                           static_cast<float>(covered) / total,
                           region.m_reverse ? -velocity : velocity,
                           duration_ms);
}

Grain* GrainEngine::find_free_grain() {
    for (auto& grain : m_grains) {
        if (!grain.m_active) { return &grain; }
    }
    return nullptr;
}

size_t GrainEngine::fit_to_region(FramePos start,
                                  const LoopRegion& region,
                                  float velocity,
                                  size_t& grain_size) {
    auto covered = static_cast<size_t>(std::ceil(static_cast<float>(grain_size) * velocity));
    auto const end_frame = static_cast<FramePos>(region.m_end);
    FramePos const grain_end = start + static_cast<FramePos>(covered);
    if (grain_end <= end_frame) { return covered; }
    covered = static_cast<size_t>(std::max(FramePos{0}, end_frame - start));
    if (covered == 0) { return 0; }
    grain_size = std::max(static_cast<size_t>(1),
                          static_cast<size_t>(static_cast<float>(covered) / velocity));
    return covered;
}

void GrainEngine::start_grain(Grain& grain,
                              FramePos start,
                              size_t grain_size,
                              float velocity,
                              size_t source,
                              const GrainParams& params) {
    grain.m_start_position = static_cast<size_t>(start);
    grain.m_current_position = 0;
    grain.m_grain_size = grain_size;
    grain.m_velocity = velocity;
    grain.m_active = true;
    grain.m_sample_index = source;
    grain.m_position_spread = m_uni_dist(m_random_generator);
    grain.m_window_shape = params.m_window_shape;
    grain.m_window_tilt = params.m_window_tilt;
}

size_t GrainEngine::calculate_grain_size(float grain_size_param, float temperature) {
    auto min_size = static_cast<size_t>(k_min_grain_size * m_sample_rate);
    auto max_size = static_cast<size_t>(k_max_grain_size * m_sample_rate);
    size_t const range = max_size - min_size;
    size_t grain_size =
        min_size + static_cast<size_t>(grain_size_param * static_cast<float>(range));

    // Randomize grain size based on temperature
    float rand_value = m_uni_dist(m_random_generator);  // [0, 1)
    rand_value = (rand_value * 2.f - 1.f) / 2.f;        // [-0.5, 0.5)
    rand_value *= std::pow(temperature, k_size_temperature_curve);
    auto lower_interval = static_cast<float>(grain_size - min_size);
    auto upper_interval = static_cast<float>(max_size - grain_size);
    if (rand_value < 0.f) {
        grain_size =
            static_cast<size_t>(static_cast<float>(grain_size) + lower_interval * rand_value);
    } else {
        // Do not make the grain size much larger for small values
        grain_size = static_cast<size_t>(static_cast<float>(grain_size) +
                                         upper_interval * rand_value * k_size_jitter_upper_scale +
                                         static_cast<float>(grain_size) * rand_value);
    }
    return std::clamp(grain_size, min_size, max_size);
}

float GrainEngine::calculate_velocity(float velocity, float temperature) {
    float velocity_factor = m_uni_dist(m_random_generator);  // [0, 1)
    velocity_factor = (velocity_factor * 2.f - 1.f);         // [-1, 1)
    velocity_factor *= std::pow(temperature, k_velocity_temperature_curve);
    if (velocity_factor < 0.f) {
        velocity /= (1.f - velocity_factor * (k_velocity_jitter_ratio - 1.f));
    } else {
        velocity *= (1.f + velocity_factor * (k_velocity_jitter_ratio - 1.f));
    }
    return velocity;
}

float GrainEngine::apply_temperature_ramp(float temperature, size_t elapsed_samples) const {
    auto ramp_samples = static_cast<float>(k_temperature_ramp_duration * m_sample_rate);
    float ramp_factor = 1.0f;
    if (static_cast<float>(elapsed_samples) < ramp_samples) {
        ramp_factor = std::sin((static_cast<float>(elapsed_samples) / ramp_samples) *
                               std::numbers::pi_v<float> / 2.0f);
    }
    // Blend between ramped and unramped: low temperature -> ramp active,
    // high -> ramp bypassed
    float const ramped = temperature * ramp_factor;
    return ramped + (temperature - ramped) * temperature;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::granular
