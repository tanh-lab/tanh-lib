#include "tanh/modulation/detail/MotionLaneStore.h"

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/History.h>
#include <tanh/modulation/MotionLane.h>
#include <tanh/modulation/MotionLaneProcessing.h>
#include <tanh/modulation/detail/MotionTakeRecorder.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "MotionInterpolation.h"
#include "MotionSeam.h"

namespace thl::inline THL_ABI_NAMESPACE::modulation::detail {

/// The lane a publication replaced. Undo and redo do the same: swap it with the published lane.
class MotionLaneStore::HistoryEntry final : public History::Entry {
public:
    HistoryEntry(MotionLaneStore& store, MotionLane lane, const void* owner)
        : m_store(&store), m_lane(std::move(lane)) {
        m_owner = owner;
    }

    void undo() override { m_store->swap_published(m_lane); }
    void redo() override { m_store->swap_published(m_lane); }

    [[nodiscard]] size_t size_bytes() const override {
        size_t bytes = sizeof(*this) + m_lane.m_gate.capacity() +
                       (m_lane.m_channels.capacity() * sizeof(std::vector<float>));
        for (const auto& channel : m_lane.m_channels) {
            bytes += channel.capacity() * sizeof(float);
        }
        return bytes;
    }

private:
    MotionLaneStore* m_store;
    MotionLane m_lane;
};

MotionLaneStore::MotionLaneStore(size_t num_channels)
    : m_num_channels(std::clamp<size_t>(num_channels, 1, k_motion_max_channels)) {
    m_audio_reader = m_lanes.add_reader();
}

MotionLaneStore::~MotionLaneStore() {
    if (m_history != nullptr) { m_history->remove_entries(m_history_owner); }
}

void MotionLaneStore::set_history(History* history, const void* owner) {
    // Entries need an owner to be removed again: without one the store is it.
    if (owner == nullptr) { owner = this; }
    if (history == nullptr) { owner = nullptr; }
    if (history == m_history && owner == m_history_owner) { return; }
    if (m_history != nullptr) { m_history->remove_entries(m_history_owner); }
    m_history = history;
    m_history_owner = owner;
    m_history_serial = 0;  // the next revision is a first one
}

void MotionLaneStore::prepare(size_t max_points) {
    m_max_points = std::max<size_t>(max_points, k_motion_min_points);
    for (auto& s : m_slots) {
        s.m_state.store(SlotState::Free, std::memory_order_relaxed);
        s.m_values.assign(m_num_channels * m_max_points, 0.0f);
        s.m_gate.assign(m_max_points, 0);
        // The seam window is at most a quarter of the loop.
        s.m_raw_tail.assign(m_num_channels * (m_max_points / 4), 0.0f);
    }
}

bool MotionLaneStore::submit(const MotionLoopView& take,
                             uint32_t serial) TANH_NONBLOCKING_FUNCTION {
    Slot* slot = nullptr;
    for (auto& s : m_slots) {
        if (s.m_state.load(std::memory_order_acquire) == SlotState::Free) {
            slot = &s;
            break;
        }
    }
    const size_t n = std::min(take.m_num_points, m_max_points);
    if (slot == nullptr || n == 0 || take.m_num_channels != m_num_channels) { return false; }
    float* values = slot->m_values.data();
    for (size_t c = 0; c < m_num_channels; ++c) {
        std::copy_n(take.m_channels[c], n, values + (c * m_max_points));
    }
    if (take.m_gate != nullptr) {
        std::copy_n(take.m_gate, n, slot->m_gate.begin());
    } else {
        std::fill_n(slot->m_gate.begin(), n, uint8_t{1});
    }
    slot->m_view = take;
    slot->m_view.m_num_points = n;
    slot->m_view.m_seam = take.m_seam < n ? take.m_seam : 0;
    for (size_t c = 0; c < m_num_channels; ++c) {
        slot->m_view.m_channels[c] = values + (c * m_max_points);
    }
    slot->m_view.m_gate = slot->m_gate.data();
    slot->m_seam_window = 0;

    // LoopEnd::Smooth: close the seam in place so the slot plays without a jump until service()
    // publishes it; the raw values of the moved points go to the raw tail. A loop that ends
    // lifted has no seam to close: its next stroke starts where it starts.
    const size_t seam = slot->m_view.m_seam;
    if (n >= k_motion_min_points && motion_seam_is_down(slot->m_gate.data(), n, seam) &&
        m_loop_end.load(std::memory_order_relaxed) == LoopEnd::Smooth) {
        const size_t window = motion_seam_window(n, take.m_length, take.m_timebase);
        const size_t tail_size = m_max_points / 4;
        assert(window <= tail_size);
        for (size_t c = 0; c < m_num_channels; ++c) {
            float* p = values + (c * m_max_points);
            float* tail = slot->m_raw_tail.data() + (c * tail_size);
            auto at = [&](size_t i) -> float& {
                const size_t q = seam + i;
                return p[q >= n ? q - n : q];
            };
            for (size_t j = 0; j < window; ++j) { tail[j] = at(n - window + j); }
            motion_spread_seam(at, n, window, motion_seam_error(at, n));
        }
        slot->m_seam_window = window;
    }
    slot->m_id = m_next_id.fetch_add(1, std::memory_order_relaxed);
    slot->m_serial = serial;
    slot->m_state.store(SlotState::Ready, std::memory_order_release);
    return true;
}

MotionLaneSource MotionLaneStore::slot_source(const Slot& slot) const TANH_NONBLOCKING_FUNCTION {
    return {.m_view = slot.m_view, .m_id = slot.m_id, .m_version = 0};
}

// A slot turns Published after service() made its lane, possibly after this block's read
// scope opened: whether it still plays depends only on the lane this block reads.
MotionLaneSource MotionLaneStore::select(const MotionPlayedLane& published)
    TANH_NONBLOCKING_FUNCTION {
    const uint32_t lane_id = published.m_lane.m_take_id;
    const Slot* newest = nullptr;
    for (auto& s : m_slots) {
        const SlotState state = s.m_state.load(std::memory_order_acquire);
        if (state == SlotState::Free) { continue; }
        if (s.m_id <= lane_id || dropped(s.m_serial)) {
            if (state == SlotState::Published) {
                s.m_state.store(SlotState::Free, std::memory_order_relaxed);
            }
            continue;
        }
        if (newest == nullptr || s.m_id > newest->m_id) { newest = &s; }
    }
    if (newest != nullptr) { return slot_source(*newest); }

    const MotionLane& lane = published.m_lane;
    MotionLaneSource source;
    size_t n = std::min(lane.num_points(), lane.m_gate.size());
    for (const auto& channel : published.m_channels) { n = std::min(n, channel.size()); }
    const size_t channels = std::min(published.m_channels.size(), k_motion_max_channels);
    source.m_id = lane_id;
    source.m_version = published.m_version;
    source.m_smoothed = published.m_smoothed;
    source.m_view = {.m_num_channels = channels,
                     .m_gate = lane.m_gate.data(),
                     .m_num_points = n,
                     .m_timebase = lane.m_timebase,
                     .m_length = lane.m_length,
                     .m_anchor = lane.m_anchor,
                     .m_seam = lane.m_seam < n ? lane.m_seam : 0};
    for (size_t c = 0; c < channels; ++c) {
        source.m_view.m_channels[c] = published.m_channels[c].data();
    }
    return source;
}

bool MotionLaneStore::service() {
    std::array<Slot*, 2> ready{};
    size_t count = 0;
    for (auto& s : m_slots) {
        if (s.m_state.load(std::memory_order_acquire) == SlotState::Ready) { ready[count++] = &s; }
    }
    if (count == 2 && ready[1]->m_id < ready[0]->m_id) { std::swap(ready[0], ready[1]); }
    bool published = false;
    for (size_t k = 0; k < count; ++k) {
        Slot& s = *ready[k];
        // A lane loaded after the take is newer, and a cleared take keeps nothing: drop it.
        if (s.m_id > m_published_id && !dropped(s.m_serial)) {
            const MotionLoopView& v = s.m_view;
            const size_t n = v.m_num_points;
            MotionLane lane;
            lane.m_take_id = s.m_id;
            lane.m_timebase = v.m_timebase;
            lane.m_length = v.m_length;
            lane.m_anchor = v.m_anchor;
            lane.m_rate = static_cast<double>(n) / v.m_length;
            lane.m_seam = v.m_seam;
            const auto end = static_cast<std::ptrdiff_t>(n);
            const size_t tail_size = m_max_points / 4;
            lane.m_channels.resize(m_num_channels);
            for (size_t c = 0; c < m_num_channels; ++c) {
                const float* values = s.m_values.data() + (c * m_max_points);
                lane.m_channels[c].assign(values, values + end);
                // The lane keeps the raw recording; what plays closes the seam again.
                for (size_t j = 0; j < s.m_seam_window; ++j) {
                    const size_t i = (v.m_seam + n - s.m_seam_window + j) % n;
                    lane.m_channels[c][i] = s.m_raw_tail[(c * tail_size) + j];
                }
            }
            lane.m_gate.assign(s.m_gate.begin(), s.m_gate.begin() + end);
            // One take, one step: only its first revision pushes, unless the history moved
            // (undo, redo, mark_clean, clear) since that revision.
            const uint64_t generation = m_history != nullptr ? m_history->generation() : 0;
            const bool first_revision = s.m_serial == 0 || s.m_serial != m_history_serial ||
                                        generation != m_history_generation;
            m_history_serial = s.m_serial;
            m_history_generation = generation;
            publish(std::move(lane), first_revision, k_take_step);
            published = true;
        }
        s.m_state.store(SlotState::Published, std::memory_order_release);
    }
    return published;
}

void MotionLaneStore::publish_played(MotionLane lane) {
    const uint32_t id = lane.m_take_id;
    const float smoothing = m_smoothing.load(std::memory_order_relaxed);
    const LoopEnd loop_end = m_loop_end.load(std::memory_order_relaxed);
    PlayedCurve curve = make_played_curve(lane, smoothing, loop_end);
    const uint32_t version = ++m_played_version;
    m_lanes.replace([&](MotionPlayedLane& l) {
        l.m_channels = std::move(curve.m_channels);
        l.m_smoothed = curve.m_smoothed;
        l.m_version = version;
        l.m_lane = std::move(lane);
    });
    m_published_id = id;
    m_version.fetch_add(1, std::memory_order_acq_rel);
}

void MotionLaneStore::publish(MotionLane lane, bool record_history, std::string_view step_name) {
    // The entry holds the lane this publication replaces; none without a history, while it
    // drops pushes, or for an empty lane replacing an empty lane.
    std::unique_ptr<HistoryEntry> entry;
    if (record_history && m_history != nullptr && !m_history->is_suspended() &&
        !m_history->is_applying()) {
        MotionLane previous = this->lane();
        if (!previous.empty() || !lane.empty()) {
            entry = std::make_unique<HistoryEntry>(*this, std::move(previous), m_history_owner);
        }
    }
    publish_played(std::move(lane));
    if (entry) { m_history->push(std::move(entry), step_name); }
}

void MotionLaneStore::swap_published(MotionLane& kept) {
    // service() ran before the apply (the recorder's flush). A take still running goes on.
    MotionLane current = lane();
    kept.m_take_id = m_next_id.fetch_add(1, std::memory_order_relaxed);
    m_history_serial = 0;
    publish_played(std::move(kept));
    kept = std::move(current);
}

uint32_t MotionLaneStore::load(MotionLane lane, size_t max_points) {
    return replace(std::move(lane), max_points, k_load_step);
}

uint32_t MotionLaneStore::replace(MotionLane lane, size_t max_points, std::string_view step_name) {
    const size_t n = lane.num_points();
    if (n > 0 && (lane.num_channels() != m_num_channels || lane.m_seam >= n)) { return 0; }
    for (const auto& channel : lane.m_channels) {
        if (channel.size() != n) { return 0; }
    }
    if (lane.m_gate.size() != n) {
        if (!lane.m_gate.empty()) { return 0; }
        lane.m_gate.assign(n, 1);
    }
    if (n > 0) {
        if (!std::isfinite(lane.m_length) || !(lane.m_length > 0.0) ||
            !std::isfinite(lane.m_anchor) || !std::isfinite(lane.m_rate) || !(lane.m_rate > 0.0)) {
            return 0;
        }
        for (auto& channel : lane.m_channels) {
            for (float& v : channel) {
                if (!std::isfinite(v)) { return 0; }
                v = std::clamp(v, 0.0f, 1.0f);
            }
        }
        for (auto& g : lane.m_gate) { g = g != 0 ? 1 : 0; }
        lane.m_anchor = wrap_phase(lane.m_anchor, lane.m_length);
        if (n > max_points) { lane.resample(max_points); }
    }
    lane.m_take_id = m_next_id.fetch_add(1, std::memory_order_relaxed);
    const uint32_t id = lane.m_take_id;
    m_history_serial = 0;
    publish(std::move(lane), true, step_name);
    return id;
}

uint32_t MotionLaneStore::clear(std::string_view step_name) {
    return replace(MotionLane{}, 0, step_name);
}

void MotionLaneStore::set_smoothing(float amount) {
    const float a = std::isfinite(amount) ? std::clamp(amount, 0.0f, 1.0f) : 0.0f;
    if (a == m_smoothing.load(std::memory_order_relaxed)) { return; }
    m_smoothing.store(a, std::memory_order_relaxed);
    publish_played(lane());  // same take id: playback glides to the new curve
}

void MotionLaneStore::set_loop_end(LoopEnd mode) {
    if (mode == m_loop_end.load(std::memory_order_relaxed)) { return; }
    m_loop_end.store(mode, std::memory_order_relaxed);
    publish_played(lane());
}

MotionLane MotionLaneStore::lane() const {
    MotionLane copy;
    m_lanes.read([&](const MotionPlayedLane& l) { copy = l.m_lane; });
    return copy;
}

MotionLane MotionLaneStore::played_lane() const {
    MotionLane copy;
    m_lanes.read([&](const MotionPlayedLane& l) {
        copy = l.m_lane;
        copy.m_channels = l.m_channels;
    });
    return copy;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::modulation::detail
