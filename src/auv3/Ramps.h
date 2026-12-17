// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

namespace tanh_auv3 {
// AU schedules linear ramps. CLAP has point events. Keep exact start/end
// offsets and bound the intermediate DSP splits to one per 16 samples.
// Entries stay until end_block so subsequent ramps observe earlier writes
// even though the plugin hasn't consumed this block's events yet.
class Ramps {
    struct Lane {
        uint32_t m_id;
        double m_start, m_target;
        uint32_t m_duration, m_elapsed, m_offset;

        double value() const noexcept {
            if (m_elapsed == m_duration) { return m_target; }
            return m_start + (m_target - m_start) * (static_cast<double>(m_elapsed) / m_duration);
        }
        template <class Emit>
        void advance(uint32_t end, Emit emit) noexcept {
            while (m_offset < end && m_elapsed < m_duration) {
                const auto step = std::min({16u, end - m_offset, m_duration - m_elapsed});
                m_offset += step;
                m_elapsed += step;
                if (m_offset < end) { emit(m_id, value(), m_offset); }
            }
        }
    };
    std::vector<Lane> m_lanes;

public:
    void prepare(uint32_t count) { m_lanes.reserve(count); }
    void cancel(uint32_t id) noexcept {
        m_lanes.erase(std::remove_if(m_lanes.begin(),
                                     m_lanes.end(),
                                     [id](const Lane& lane) { return lane.m_id == id; }),
                      m_lanes.end());
    }
    void reset() noexcept { m_lanes.clear(); }

    template <class Read, class Emit>
    double change(uint32_t id,
                  double target,
                  uint32_t offset,
                  uint32_t duration,
                  Read read,
                  Emit emit) noexcept {
        auto it = std::find_if(m_lanes.begin(), m_lanes.end(), [id](const Lane& l) {
            return l.m_id == id;
        });
        double start = target;
        if (it != m_lanes.end()) {
            if (offset && it->m_offset == 0 && it->m_elapsed != 0) { emit(id, it->value(), 0); }
            it->advance(offset, emit);
            if (duration) { start = it->value(); }
            *it = {id, start, target, duration, 0, offset};
        } else {
            if (m_lanes.size() == m_lanes.capacity()) { return target; }
            if (duration) { start = read(id); }
            m_lanes.push_back({id, start, target, duration, 0, offset});
        }
        return start;
    }
    template <class Emit>
    void end_block(uint32_t frames, Emit emit) noexcept {
        for (auto& lane : m_lanes) {
            if (lane.m_offset == 0 && lane.m_elapsed != 0) { emit(lane.m_id, lane.value(), 0); }
            lane.advance(frames, emit);
        }
        m_lanes.erase(std::remove_if(m_lanes.begin(),
                                     m_lanes.end(),
                                     [frames](const Lane& l) {
                                         return l.m_elapsed == l.m_duration && l.m_offset < frames;
                                     }),
                      m_lanes.end());
        for (auto& lane : m_lanes) { lane.m_offset = 0; }
    }
};
}  // namespace tanh_auv3
