#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/dsp/sampler/LoopRegion.h>
#include <tanh/dsp/sampler/VarispeedFollower.h>

namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler {

/// A tape-style position override. One instance per voice. All controls run
/// on the audio thread, independently of note gates. Coordinates are physical
/// waveform time, 0 to 1 from first to last frame, even in a reversed window.
class TANH_API ScrubHead {
public:
    /// Set output rate and tracking bandwidth. Call before the first gesture.
    void prepare(double sample_rate, double follow_hz = 12);
    /// Place the head at the touch without sweeping across the previous gap.
    void begin(double position) noexcept;
    /// Travel to position over this many output frames. A new move can
    /// interrupt an unfinished segment. Split render blocks at event offsets.
    void move(double position, size_t frames) noexcept;
    /// Relinquish control. The player continues from the last rendered position.
    void end() noexcept { m_active = false; }
    /// True between begin() and end().
    [[nodiscard]] bool active() const noexcept { return m_active; }
    /// Bind the current nonempty playback window before stepping a block.
    /// SamplePlayer and GrainEngine do this automatically.
    void bind(const LoopRegion& region, size_t total_frames) noexcept;
    /// Advance one output frame and return the virtual position in the window.
    double step() noexcept TANH_NONBLOCKING_FUNCTION;
    /// Current virtual position in source frames after bind().
    [[nodiscard]] double position() const noexcept { return m_follower.position(); }
    /// Signed virtual source frames per output frame.
    [[nodiscard]] double speed() const noexcept { return m_follower.speed(); }
    /// Maximum absolute speed in source frames per output frame.
    static constexpr double k_max_speed = 8;

private:
    double project(double normalized) const noexcept;
    double clamp_to_region(double position) const noexcept;
    VarispeedFollower m_follower;
    LoopRegion m_region{};
    size_t m_total{}, m_remaining{};
    double m_target{}, m_destination{}, m_delta{}, m_jump{24000};
    bool m_active{}, m_start{};
};
}  // namespace thl::inline THL_ABI_NAMESPACE::dsp::sampler
