#include "tanh/modulation/ModulationMatrix.h"

#include <tanh/core/Exports.h>
#include <tanh/core/threading/SeqLock.h>
#include <tanh/dsp/transport/TransportInfo.h>
#include <tanh/modulation/BlockProcessor.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <stack>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "tanh/core/Logger.h"
#include "tanh/modulation/ModulationRouting.h"
#include "tanh/modulation/ParameterBackend.h"
#include "tanh/modulation/ResolvedRouting.h"
#include "tanh/modulation/ResolvedTarget.h"
#include "tanh/modulation/SmartHandle.h"
#include "tanh/parameters/ModulationScope.h"
#include "tanh/parameters/ParameterDefinitions.h"
#include "tanh/parameters/ParameterExceptions.h"
#include "tanh/utils/RealtimeSanitizer.h"

#if defined(TANH_STATE_ENABLED)
#include "tanh/modulation/StateParameterBackend.h"
#include "tanh/state/State.h"
#endif

using namespace thl::modulation;

namespace {
// Additive and Multiply add into the target's additive buffer (Multiply via a
// chain fold); Replace and ReplaceHold replace it.
constexpr bool is_chained_mode(CombineMode mode) {
    return mode == CombineMode::Additive || mode == CombineMode::Multiply;
}

// A chain routing writes, per sample, its contribution in normalised units and
// whether its source was active there; the fold skips inactive samples. Both
// write paths (bulk and per sample) go through this.
void write_chain_sample(const ResolvedRouting& routing, size_t i, float source_sample, bool active)
    TANH_NONBLOCKING_FUNCTION {
    if (i >= routing.m_chain_buffer.size()) { return; }
    routing.m_chain_buffer[i] =
        active ? source_sample * routing.m_chain_depth.load(std::memory_order_relaxed) +
                     routing.m_chain_offset.load(std::memory_order_relaxed)
               : 0.0f;
    routing.m_chain_active[i] = active ? 1 : 0;
}

// A routing's depth or offset (in its depth mode's units) as a fraction of the
// target's range: the units a chain is folded in.
float to_normalised(float value, DepthMode mode, const ResolvedTarget& target) {
    if (mode == DepthMode::Normalized || target.m_range == nullptr) { return value; }
    const float span = target.m_range->m_max - target.m_range->m_min;
    return span != 0.0f ? value / span : value;
}

// A routing's depth or offset in the units its chain folds: Additive moves the
// target (a fraction of its range), Multiply scales what came before it (a
// plain factor, in any depth mode).
float to_chain_units(float value,
                     CombineMode combine,
                     DepthMode mode,
                     const ResolvedTarget& target) {
    return combine == CombineMode::Multiply ? value : to_normalised(value, mode, target);
}

// After a fold (or a skipped one): no routing of @p chain counts as written or
// active, so a sample a routing does not write next block (a cyclic routing
// skipped mid-block during a gesture) is left out instead of folded stale.
template <typename Chain>
void clear_chain_samples(const Chain& chain, size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    for (const auto* r : chain.m_routings) {
        r->m_chain_written = false;
        std::fill_n(r->m_chain_active.begin(),
                    std::min(num_samples, r->m_chain_active.size()),
                    uint8_t{0});
    }
}
}  // namespace

ModulationMatrix::ModulationMatrix(ParameterBackend& backend) : m_backend(backend) {
    register_global_scope_and_reader();
}

#if defined(TANH_STATE_ENABLED)
ModulationMatrix::ModulationMatrix(thl::State& state)
    : m_owned_backend(std::make_unique<StateParameterBackend>(state))
    , m_backend(*m_owned_backend)
    , m_state(&state) {
    register_global_scope_and_reader();
}

thl::State& ModulationMatrix::state() {
    if (m_state == nullptr) { throw std::logic_error("ModulationMatrix has no thl::State"); }
    return *m_state;
}

const thl::State& ModulationMatrix::state() const {
    if (m_state == nullptr) { throw std::logic_error("ModulationMatrix has no thl::State"); }
    return *m_state;
}
#endif

ModulationMatrix::~ModulationMatrix() = default;

void ModulationMatrix::register_global_scope_and_reader() {
    // Pre-register Global scope at id 0 with voice_count == 1. The name is
    // the reserved "global" string from k_global_scope_name —
    // hosts cannot register it (register_scope rejects "global").
    m_scope_names.emplace_back(k_global_scope_name);
    m_scopes.push_back(ScopeEntry{.m_name = m_scope_names.back().c_str(), .m_voice_count = 1});

    m_config.register_reader_thread();
}

namespace {

// Type of the atomic a binding stores its base value in (a host may store an
// Int parameter as float); the definition's type when there is none.
thl::ParameterType stored_parameter_type(const ParameterBaseValue& base,
                                         thl::ParameterType def_type) {
    if (std::holds_alternative<std::atomic<float>*>(base)) { return thl::ParameterType::Float; }
    if (std::holds_alternative<std::atomic<double>*>(base)) { return thl::ParameterType::Double; }
    if (std::holds_alternative<std::atomic<int>*>(base)) { return thl::ParameterType::Int; }
    if (std::holds_alternative<std::atomic<bool>*>(base)) { return thl::ParameterType::Bool; }
    return def_type;
}

// Same type, range and modulation scope (what the matrix derives its
// processing from).
bool same_shape(const thl::ParameterDefinition& a, const thl::ParameterDefinition& b) {
    const thl::Range& ra = a.m_range;
    const thl::Range& rb = b.m_range;
    return a.m_type == b.m_type && ra.m_min == rb.m_min && ra.m_max == rb.m_max &&
           ra.m_step == rb.m_step && ra.m_periodic == rb.m_periodic &&
           ra.m_curve.m_type == rb.m_curve.m_type && ra.m_curve.m_skew == rb.m_curve.m_skew &&
           a.m_modulation_scope == b.m_modulation_scope;
}

// The binding has a base atomic to read (not std::monostate, not null).
bool has_base_value(const ParameterBaseValue& base) {
    return std::visit(
        [](const auto& alternative) {
            if constexpr (std::is_same_v<std::decay_t<decltype(alternative)>, std::monostate>) {
                return false;
            } else {
                return alternative != nullptr;
            }
        },
        base);
}

}  // namespace

template <typename T>
SmartHandle<T> ModulationMatrix::get_smart_handle(const std::string_view param_key) {
    std::scoped_lock const lock(m_writer_mutex);

    // Same checks, order and exception types as State::get_handle<T>()
    // followed by the modulatable check, for every backend. The backend is
    // asked every time, so a binding that moved rebinds the target.
    const std::optional<ParameterBinding> binding = m_backend.find(param_key);
    if (!binding) {
        m_backend.throw_not_found(param_key);
        // An override that returns must still not hand out a handle.
        throw thl::ParameterNotFoundException(param_key);
    }

    auto* const* base = std::get_if<std::atomic<T>*>(&binding->m_base);
    if (base != nullptr && *base == nullptr) {
        throw std::invalid_argument("Parameter '" + std::string(param_key) +
                                    "' has no base value (null atomic)");
    }
    if (base == nullptr) {
        throw thl::ParameterTypeMismatchException(
            thl::parameter_type_of<T>(),
            stored_parameter_type(binding->m_base, binding->m_def.m_type));
    }

    if (!binding->m_def.is_modulatable()) {
        throw std::invalid_argument("Parameter '" + std::string(param_key) +
                                    "' has modulation disabled");
    }

    return {*base, &ensure_target_with_lock(param_key, *binding)};
}

// Explicit instantiations for all supported types.
// TANH_API (__declspec(dllexport) on Windows) is required so that MSVC exports
// these template specialisations from the shared library.
template TANH_API SmartHandle<float> ModulationMatrix::get_smart_handle<float>(std::string_view);
template TANH_API SmartHandle<double> ModulationMatrix::get_smart_handle<double>(std::string_view);
template TANH_API SmartHandle<int> ModulationMatrix::get_smart_handle<int>(std::string_view);
template TANH_API SmartHandle<bool> ModulationMatrix::get_smart_handle<bool>(std::string_view);

ResolvedTarget& ModulationMatrix::ensure_target_with_lock(const std::string_view id,
                                                          const ParameterBinding& binding) {
    auto it = m_targets.find(id);
    if (it != m_targets.end()) {
        ResolvedTarget& t = it->second;
        const bool moved = t.m_base != binding.m_base || t.m_in_gesture != binding.m_in_gesture ||
                           t.m_host_change_stamp != binding.m_host_change_stamp;
        if (moved) {
            // Audio is stopped (the storage was freed under it otherwise, see
            // get_smart_handle()): swap the pointers, nothing to rebuild. The
            // definition stays the one first resolved.
            if (!same_shape(t.m_def, binding.m_def)) {
                thl::Logger::logf(thl::Logger::LogLevel::Warning,
                                  "modulation",
                                  "Parameter '%.*s' was re-created with another type, range or "
                                  "scope: the matrix keeps the first definition. Build a new "
                                  "matrix to use the new one.",
                                  static_cast<int>(id.size()),
                                  id.data());
            }
            t.m_base = binding.m_base;
            t.m_in_gesture = binding.m_in_gesture;
            t.m_host_change_stamp = binding.m_host_change_stamp;
            t.m_host_share.m_reset_pending.store(true, std::memory_order_release);
        }
        return t;
    }

    // ResolvedTarget is non-movable (holds atomics) — use try_emplace to
    // default-construct the value in place.
    auto [target_it, inserted] = m_targets.try_emplace(std::string(id));
    auto& t = target_it->second;
    t.m_id = id;

    // Copy the binding: metadata for normalized depth processing plus the
    // base/gesture atomics the audio thread reads.
    t.m_def = binding.m_def;
    t.m_range = &t.m_def.m_range;
    t.m_base = binding.m_base;
    t.m_in_gesture = binding.m_in_gesture;
    t.m_host_change_stamp = binding.m_host_change_stamp;
    t.m_uses_normalized_buffer = !t.m_range->is_linear();
    t.m_scope = resolve_parameter_scope_with_lock(id, t.m_def.m_modulation_scope);

    return t;
}

bool ModulationMatrix::resolve_routing_target_with_lock(const std::string_view id) {
    const std::optional<ParameterBinding> binding = m_backend.find(id);
    if (!binding || !binding->m_def.is_modulatable() || !has_base_value(binding->m_base)) {
        return false;
    }
    ensure_target_with_lock(id, *binding);
    return true;
}

// ── Scope registry ──────────────────────────────────────────────────────────

thl::modulation::ModulationScope ModulationMatrix::register_scope(std::string_view name,
                                                                  uint32_t voice_count) {
    std::scoped_lock const lock(m_writer_mutex);

    // Guard the global sentinel. "global" is reserved for k_global_scope
    // (id 0, voice_count fixed at 1); registering that name would collide with the
    // pre-registered global entry. Warn and hand back the pre-registered handle.
    if (name == k_global_scope_name) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "register_scope('%.*s'): name is reserved for "
                          "k_global_scope — returning the global handle.",
                          static_cast<int>(name.size()),
                          name.data());
        return k_global_scope;
    }

    // Idempotent on name — search existing registry. Skip id 0 (the global
    // sentinel's name "global" is handled by the reserved-name guard above).
    for (size_t i = 1; i < m_scopes.size(); ++i) {
        if (name == m_scopes[i].m_name) {
            if (m_scopes[i].m_voice_count != voice_count) {
                thl::Logger::logf(thl::Logger::LogLevel::Warning,
                                  "modulation",
                                  "register_scope('%.*s', %u): voice count changed from %u, "
                                  "rebuilding schedule.",
                                  static_cast<int>(name.size()),
                                  name.data(),
                                  voice_count,
                                  m_scopes[i].m_voice_count);
                m_scopes[i].m_voice_count = voice_count;
                rebuild_schedule_with_lock();
            }
            return ModulationScope{.m_id = static_cast<uint16_t>(i), .m_name = m_scopes[i].m_name};
        }
    }

    // New registration — park the name in stable storage, then index it.
    m_scope_names.emplace_back(name);
    const char* stable_name = m_scope_names.back().c_str();
    const auto new_id = static_cast<uint16_t>(m_scopes.size());
    m_scopes.push_back(ScopeEntry{.m_name = stable_name, .m_voice_count = voice_count});
    return ModulationScope{.m_id = new_id, .m_name = stable_name};
}

std::optional<thl::modulation::ModulationScope> ModulationMatrix::find_scope(
    std::string_view name) const {
    // "global" is the canonical human-readable alias for k_global_scope.
    // An empty name is treated as "no scope specified" and returns nullopt — JSON
    // deserialization that encounters a missing modulationScope key must default
    // to k_global_scope itself, not rely on find_scope("") to resolve it.
    if (name == k_global_scope_name) { return k_global_scope; }

    for (size_t i = 1; i < m_scopes.size(); ++i) {
        if (name == m_scopes[i].m_name) {
            return ModulationScope{.m_id = static_cast<uint16_t>(i), .m_name = m_scopes[i].m_name};
        }
    }
    return std::nullopt;
}

uint32_t ModulationMatrix::voice_count(ModulationScope scope) const {
    if (scope.m_id >= m_scopes.size()) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "voice_count: scope id=%u not registered on this matrix "
                          "(registry size=%zu) — cross-matrix leak or stale handle.",
                          static_cast<unsigned>(scope.m_id),
                          m_scopes.size());
        return 0;
    }
    return m_scopes[scope.m_id].m_voice_count;
}

std::string_view ModulationMatrix::scope_name(ModulationScope scope) const {
    if (scope.m_id >= m_scopes.size()) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "scope_name: scope id=%u not registered on this matrix "
                          "(registry size=%zu) — cross-matrix leak or stale handle.",
                          static_cast<unsigned>(scope.m_id),
                          m_scopes.size());
        return {};
    }
    return m_scopes[scope.m_id].m_name;
}

void ModulationMatrix::set_voice_count(ModulationScope scope, uint32_t new_voice_count) {
    std::scoped_lock const lock(m_writer_mutex);
    if (scope.m_id == 0) {
        thl::Logger::log(thl::Logger::LogLevel::Warning,
                         "modulation",
                         "set_voice_count: refusing to resize k_global_scope "
                         "(voice_count is fixed at 1).");
        return;
    }
    if (scope.m_id >= m_scopes.size()) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "set_voice_count: scope id=%u not registered on this matrix "
                          "(registry size=%zu) — cross-matrix leak or stale handle.",
                          static_cast<unsigned>(scope.m_id),
                          m_scopes.size());
        return;
    }
    if (m_scopes[scope.m_id].m_voice_count == new_voice_count) { return; }
    m_scopes[scope.m_id].m_voice_count = new_voice_count;

    // Re-prepare scoped sources so their voice buffers match the new count
    // (before the first prepare() that does it).
    for (auto& [id, source] : m_sources) {
        if (!m_prepared) { break; }
        if (source->scope().m_id == scope.m_id) {
            source->prepare(m_sample_rate, m_samples_per_block, new_voice_count);
        }
    }
    rebuild_schedule_with_lock();
}

thl::modulation::ModulationScope ModulationMatrix::resolve_parameter_scope_with_lock(
    std::string_view param_key,
    thl::modulation::ModulationScope declared) {
    if (declared == k_global_scope) { return k_global_scope; }

    // Validate: id in range AND name pointer matches this matrix's stable
    // storage. Pointer equality is sufficient — std::list nodes never move,
    // so the same textual name registered on two different matrices yields
    // two different c_str() pointers.
    if (declared.m_id < m_scopes.size() && m_scopes[declared.m_id].m_name == declared.m_name) {
        return declared;
    }

    thl::Logger::logf(thl::Logger::LogLevel::Warning,
                      "modulation",
                      "Parameter '%.*s' declared scope '%s' (id %u) is not registered in this "
                      "matrix; falling back to Global.",
                      static_cast<int>(param_key.size()),
                      param_key.data(),
                      declared.m_name ? declared.m_name : "",
                      declared.m_id);
    return k_global_scope;
}

void ModulationMatrix::prepare(double sample_rate, size_t samples_per_block) {
    // Audio must be stopped (see the threading contract on the declaration).
    std::scoped_lock const lock(m_writer_mutex);

    m_sample_rate = sample_rate;
    m_samples_per_block = samples_per_block;
    m_prepared = true;

    // Reset the global sample counter. The freshly-built ResolvedRoutings in
    // rebuild_schedule_with_lock() default m_active_phase_start /
    // m_last_active_sample to 0, so prepare() and the rebuild together start
    // every routing from a clean slate. Schedule rebuilds outside of
    // prepare() preserve the counter (the matrix's "samples since prepare"
    // notion is not invalidated by routing churn).
    m_num_processed_samples = 0;

    // Every host hand-over starts from the host again.
    for (auto& [id, target] : m_targets) {
        target.m_host_share.m_reset_pending.store(true, std::memory_order_release);
    }

    for (auto* processor : m_block_processors) {
        processor->prepare(sample_rate, samples_per_block);
    }
    for (auto& [id, source] : m_sources) {
        source->prepare(sample_rate, samples_per_block, voice_count(source->scope()));
    }

    // Buffers are (re)allocated inside rebuild_schedule_with_lock() sized against
    // the new m_samples_per_block — no per-target resize pass needed here.
    rebuild_schedule_with_lock();
}

void ModulationMatrix::process(size_t num_samples, const dsp::transport::TransportInfo* transport)
    TANH_NONBLOCKING_FUNCTION {
    const auto scope = audio_read_scope();
    process_with_scope(scope.data(), num_samples, transport);
}

void ModulationMatrix::process_with_scope(const ProcessingConfig& config,
                                          size_t num_samples,
                                          const dsp::transport::TransportInfo* transport)
    TANH_NONBLOCKING_FUNCTION {
    // 0. Before prepare() sources have no buffers. Every buffer holds the
    //    prepared samples_per_block, the host's announced maximum.
    if (!config.m_prepared) { return; }

    // 1. Source per-block reset. Wipes change-point lists by default. Value
    //    buffers and active masks are intentionally *not* touched here —
    //    those are source-authored state (an event-driven source like
    //    XYTouchSource holds last-value + gate across blocks; an LFO rewrites
    //    its buffer every block anyway). Subclasses that want their masks
    //    zeroed at block start override clear_per_block() or call
    //    clear_output_active() / clear_voice_output_active() from it.
    //
    //    Runs *before* pre_process_block so event-driven sources that write
    //    CPs during draining don't have them immediately wiped.
    for (auto* source : config.m_all_sources) { source->clear_per_block(); }

    // 1b. Block processors render what their sources copy out below (e.g. an
    //     XY controller's dots), once per block and before the drain pass.
    const BlockContext context{.m_num_samples = num_samples, .m_transport = transport};
    for (auto* processor : config.m_block_processors) { processor->process_block(context); }

    // 2. Drain pass — every registered source consumes its event queue and
    //    freezes per-block input state (values + masks + CPs). Runs exactly
    //    once per source per block, before any ScheduleStep. Makes cyclic-SCC
    //    iteration safe: the input snapshot is stable across all cycle
    //    iterations. All three state kinds (value buffer, active mask, CP
    //    list) written here survive into the schedule — step 1 already ran.
    for (auto* source : config.m_all_sources) { source->pre_process_block(); }

    // 3. Target per-block reset. Targets are pure aggregators of multiple
    //    sources; everything they hold is block-local and must be cleared.
    for (auto* target : config.m_active_targets) { target->clear_per_block(); }

    // 3b. Routing enabled flags for this block (after the target reset, so an
    //     enable/disable edge can flag a change point at offset 0).
    snapshot_routing_enabled(config, num_samples);

    // 4. Execute schedule steps
    for (const auto& step : config.m_schedule) {
        if (auto* bulk = std::get_if<BulkStep>(&step)) {
            process_source_bulk_with_scope(config, bulk->m_source, num_samples);
        } else if (auto* cyclic = std::get_if<CyclicStep>(&step)) {
            process_cyclic_with_scope(config, cyclic->m_sources, num_samples);
        }
    }

    // 4a. Chains: fold each chain target's routings in their order into its
    //     additive buffer.
    fold_chains_with_scope(config, num_samples);

    // 4b. Host hand-over of the targets shared with the host: blends the
    //     composed Replace output with the base value and flags the ramp's
    //     change points, so it runs after every routing and before step 5.
    apply_host_share_with_scope(config, num_samples);

    // 5. Build final sorted change point lists from flags. Multi-Replace
    //    composition is no longer a separate pass — apply_replace_sample
    //    gates writes inline by (priority, freshness): higher priority
    //    always wins; on a priority tie a live writer beats a held writer,
    //    and same-state ties resolve to the more-recently-started writer.
    for (auto* target : config.m_active_targets) { target->build_change_points(); }

    // 6. Advance the freshness timestamp source by the block size so the
    //    next process_with_scope call writes monotonically-larger active /
    //    held timestamps.
    m_num_processed_samples += num_samples;
}

void ModulationMatrix::add_source(const std::string_view id, ModulationSource* source) {
    std::scoped_lock const lock(m_writer_mutex);

    // Validate the source's scope against the registry. Pointer equality on
    // m_name is sufficient — std::list nodes never move, so the same textual
    // name registered on two different matrices yields two different c_str()
    // pointers (matches resolve_parameter_scope_with_lock's logic).
    const ModulationScope declared = source->scope();
    const bool scope_ok =
        declared == k_global_scope ||
        (declared.m_id < m_scopes.size() && m_scopes[declared.m_id].m_name == declared.m_name);
    if (!scope_ok) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "add_source('%.*s'): source's scope '%s' (id %u) is not registered in "
                          "this matrix — source will be treated as unreachable.",
                          static_cast<int>(id.size()),
                          id.data(),
                          declared.m_name ? declared.m_name : "",
                          declared.m_id);
        return;
    }

    // If the matrix has already been prepared, immediately prepare the source
    // so its m_num_voices is populated. Without this, a source registered
    // after matrix.prepare() stays at 0 voices until the next scope resize.
    if (m_prepared) { source->prepare(m_sample_rate, m_samples_per_block, voice_count(declared)); }

    auto it = m_sources.find(id);
    if (it != m_sources.end()) {
        it->second = source;
        rebuild_schedule_with_lock();
        return;
    }
    m_sources.emplace(std::string(id), source);
    rebuild_schedule_with_lock();
}

void ModulationMatrix::add_block_processor(BlockProcessor& processor) {
    std::scoped_lock const lock(m_writer_mutex);
    if (std::ranges::find(m_block_processors, &processor) != m_block_processors.end()) { return; }
    // Prepared before it is published, like a source added after prepare().
    if (m_prepared) { processor.prepare(m_sample_rate, m_samples_per_block); }
    m_block_processors.push_back(&processor);
    rebuild_schedule_with_lock();
}

void ModulationMatrix::remove_block_processor(BlockProcessor& processor) {
    std::scoped_lock const lock(m_writer_mutex);
    if (std::erase(m_block_processors, &processor) == 0) { return; }
    // The rebuild synchronizes: once it returns, no audio block runs the
    // processor any more and the caller may destroy it.
    rebuild_schedule_with_lock();
}

void ModulationMatrix::remove_source(const std::string_view id) {
    std::scoped_lock const lock(m_writer_mutex);
    m_sources.erase(std::string(id));

    // Remove user-facing routings that reference this source.
    std::erase_if(m_user_routings, [&](const ModulationRouting& r) { return r.m_source_id == id; });

    rebuild_schedule_with_lock();
    // Block until all RT readers have finished with the old config that still
    // referenced the removed source. After this returns the caller may safely
    // delete the ModulationSource object.
    m_config.synchronize();
}

uint32_t ModulationMatrix::add_routing(const ModulationRouting& routing) {
    std::scoped_lock const lock(m_writer_mutex);
    const uint32_t id = add_routing_no_rebuild_with_lock(routing);
    if (id != k_invalid_routing_id) { rebuild_schedule_with_lock(); }
    return id;
}

std::vector<uint32_t> ModulationMatrix::replace_routings(
    const std::function<bool(const ModulationRouting&)>& remove,
    std::span<const ModulationRouting> additions) {
    std::scoped_lock const lock(m_writer_mutex);
    const size_t before = m_user_routings.size();
    if (remove) { std::erase_if(m_user_routings, remove); }
    std::vector<uint32_t> ids;
    ids.reserve(additions.size());
    for (const auto& routing : additions) {
        ids.push_back(add_routing_no_rebuild_with_lock(routing));
    }
    const bool changed =
        m_user_routings.size() != before ||
        std::ranges::any_of(ids, [](uint32_t id) { return id != k_invalid_routing_id; });
    if (changed) { rebuild_schedule_with_lock(); }
    return ids;
}

uint32_t ModulationMatrix::add_routing_no_rebuild_with_lock(const ModulationRouting& routing) {
    // Reject duplicate (source, target) pair.
    for (const auto& existing : m_user_routings) {
        if (existing.m_source_id == routing.m_source_id &&
            existing.m_target_id == routing.m_target_id) {
            thl::Logger::logf(thl::Logger::LogLevel::Warning,
                              "modulation",
                              "Routing rejected: duplicate source '%s' -> target '%s' "
                              "(existing routing id %u).",
                              routing.m_source_id.c_str(),
                              routing.m_target_id.c_str(),
                              existing.m_id);
            return k_invalid_routing_id;
        }
    }

    // Note: multiple Replace/ReplaceHold routings may target the same parameter.
    // Priority (ModulationRouting::m_replace_priority) decides the winner per
    // sample inline in apply_replace_sample / apply_replace_sample_voice.
    // At equal priority the freshness watermark resolves it: live > held,
    // then more recently-started live (resp. more recently-active held)
    // wins. See the comment on ModulationRouting::m_replace_priority for
    // the full ordering rules.

    // Reject routing if source is not registered
    if (m_sources.find(routing.m_source_id) == m_sources.end()) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "Routing rejected: source '%s' is not registered.",
                          routing.m_source_id.c_str());
        return k_invalid_routing_id;
    }

    // Reject routing if target parameter is unknown, not modulatable or has no
    // base atomic (the hand-over pass reads it on the audio thread).
    if (!resolve_routing_target_with_lock(routing.m_target_id)) {
        thl::Logger::logf(thl::Logger::LogLevel::Warning,
                          "modulation",
                          "Routing rejected: target '%s' is not a modulatable parameter.",
                          routing.m_target_id.c_str());
        return k_invalid_routing_id;
    }

    const uint32_t id = m_next_routing_id++;
    m_user_routings.push_back(routing);
    m_user_routings.back().m_id = id;
    return id;
}

void ModulationMatrix::remove_routing(std::string_view source_id, std::string_view target_id) {
    std::scoped_lock const lock(m_writer_mutex);
    std::erase_if(m_user_routings, [&](const ModulationRouting& r) {
        return r.m_source_id == source_id && r.m_target_id == target_id;
    });
    rebuild_schedule_with_lock();
}

void ModulationMatrix::remove_routing(uint32_t routing_id) {
    std::scoped_lock const lock(m_writer_mutex);
    std::erase_if(m_user_routings,
                  [&](const ModulationRouting& r) { return r.m_id == routing_id; });
    rebuild_schedule_with_lock();
}

// ── Private routing helpers ──────────────────────────────────────────────────

ModulationRouting* ModulationMatrix::find_user_routing_with_lock(std::string_view source_id,
                                                                 std::string_view target_id) {
    for (auto& r : m_user_routings) {
        if (r.m_source_id == source_id && r.m_target_id == target_id) { return &r; }
    }
    return nullptr;
}

ModulationRouting* ModulationMatrix::find_user_routing_with_lock(uint32_t routing_id) {
    for (auto& r : m_user_routings) {
        if (r.m_id == routing_id) { return &r; }
    }
    return nullptr;
}

float ModulationMatrix::compute_depth_precomputed(const ModulationRouting& routing,
                                                  const ResolvedTarget& target) {
    return compute_precomputed(routing, target, routing.m_depth);
}

float ModulationMatrix::compute_precomputed(const ModulationRouting& routing,
                                            const ResolvedTarget& target,
                                            float value) {
    const auto* range = target.m_range;
    if (!range) { return value; }

    const float span = range->m_max - range->m_min;
    const bool is_replace = routing.m_combine_mode == CombineMode::Replace ||
                            routing.m_combine_mode == CombineMode::ReplaceHold;
    if (target.m_uses_normalized_buffer && !is_replace) {
        return to_normalised(value, routing.m_depth_mode, target);  // the chains' units too
    }
    return routing.m_depth_mode == DepthMode::Normalized ? value * span : value;
}

bool ModulationMatrix::update_routing_depth_with_lock(ModulationRouting& user_routing,
                                                      float new_depth) {
    user_routing.m_depth = new_depth;

    auto tgt_it = m_targets.find(user_routing.m_target_id);
    if (tgt_it == m_targets.end()) { return false; }

    const float precomputed = compute_depth_precomputed(user_routing, tgt_it->second);
    const uint32_t id = user_routing.m_id;
    m_config.read([&](const ProcessingConfig& config) {
        for (const auto& r : config.m_routings) {
            if (r.m_id == id) {
                r.m_depth.store(new_depth, std::memory_order_relaxed);
                r.m_depth_abs_precomputed.store(precomputed, std::memory_order_relaxed);
                r.m_chain_depth.store(to_chain_units(new_depth,
                                                     r.m_combine_mode,
                                                     user_routing.m_depth_mode,
                                                     tgt_it->second),
                                      std::memory_order_relaxed);
                break;
            }
        }
    });
    return true;
}

bool ModulationMatrix::update_routing_offset_with_lock(ModulationRouting& user_routing,
                                                       float new_offset) {
    user_routing.m_offset = new_offset;

    auto tgt_it = m_targets.find(user_routing.m_target_id);
    if (tgt_it == m_targets.end()) { return false; }

    const float precomputed = compute_precomputed(user_routing, tgt_it->second, new_offset);
    const uint32_t id = user_routing.m_id;
    m_config.read([&](const ProcessingConfig& config) {
        for (const auto& r : config.m_routings) {
            if (r.m_id == id) {
                r.m_offset_abs_precomputed.store(precomputed, std::memory_order_relaxed);
                r.m_chain_offset.store(to_chain_units(new_offset,
                                                      r.m_combine_mode,
                                                      user_routing.m_depth_mode,
                                                      tgt_it->second),
                                       std::memory_order_relaxed);
                break;
            }
        }
    });
    return true;
}

bool ModulationMatrix::update_routing_offset(std::string_view source_id,
                                             std::string_view target_id,
                                             float new_offset) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(source_id, target_id);
    if (!routing) { return false; }
    return update_routing_offset_with_lock(*routing, new_offset);
}

bool ModulationMatrix::update_routing_offset(uint32_t routing_id, float new_offset) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(routing_id);
    if (!routing) { return false; }
    return update_routing_offset_with_lock(*routing, new_offset);
}

bool ModulationMatrix::update_routing_replace_range_with_lock(ModulationRouting& user_routing,
                                                              float range_min,
                                                              float range_max) {
    user_routing.m_replace_range_min = range_min;
    user_routing.m_replace_range_max = range_max;
    user_routing.m_has_replace_range = true;

    const uint32_t id = user_routing.m_id;
    m_config.read([&](const ProcessingConfig& config) {
        for (const auto& r : config.m_routings) {
            if (r.m_id == id) {
                r.m_replace_range_min.store(range_min, std::memory_order_relaxed);
                r.m_replace_range_max.store(range_max, std::memory_order_relaxed);
                r.m_has_replace_range.store(true, std::memory_order_relaxed);
                break;
            }
        }
    });
    return true;
}

bool ModulationMatrix::clear_routing_replace_range_with_lock(ModulationRouting& user_routing) {
    user_routing.m_has_replace_range = false;

    const uint32_t id = user_routing.m_id;
    m_config.read([&](const ProcessingConfig& config) {
        for (const auto& r : config.m_routings) {
            if (r.m_id == id) {
                r.m_has_replace_range.store(false, std::memory_order_relaxed);
                break;
            }
        }
    });
    return true;
}

void ModulationMatrix::store_routing_enabled_with_lock(const ProcessingConfig& config,
                                                       uint32_t routing_id,
                                                       bool enabled) {
    for (const auto& r : config.m_routings) {
        if (r.m_id == routing_id) {
            if (!enabled) { r.m_disable_count.fetch_add(1, std::memory_order_relaxed); }
            r.m_enabled.store(enabled, std::memory_order_relaxed);
            return;
        }
    }
}

// ── Public routing update methods ───────────────────────────────────────────

bool ModulationMatrix::update_routing_depth(std::string_view source_id,
                                            std::string_view target_id,
                                            float new_depth) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(source_id, target_id);
    if (!routing) { return false; }
    return update_routing_depth_with_lock(*routing, new_depth);
}

bool ModulationMatrix::update_routing_depth(uint32_t routing_id, float new_depth) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(routing_id);
    if (!routing) { return false; }
    return update_routing_depth_with_lock(*routing, new_depth);
}

bool ModulationMatrix::update_routing_replace_range(std::string_view source_id,
                                                    std::string_view target_id,
                                                    float range_min,
                                                    float range_max) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(source_id, target_id);
    if (!routing) { return false; }
    return update_routing_replace_range_with_lock(*routing, range_min, range_max);
}

bool ModulationMatrix::update_routing_replace_range(uint32_t routing_id,
                                                    float range_min,
                                                    float range_max) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(routing_id);
    if (!routing) { return false; }
    return update_routing_replace_range_with_lock(*routing, range_min, range_max);
}

bool ModulationMatrix::update_routing_replace_range_normalized(std::string_view source_id,
                                                               std::string_view target_id,
                                                               float norm_min,
                                                               float norm_max) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(source_id, target_id);
    if (!routing) { return false; }
    // A routing's target was resolved when it was added: its cached definition is the range.
    const auto target = m_targets.find(target_id);
    if (target == m_targets.end()) { return false; }
    // A normalized range takes them as they are.
    if (routing->m_replace_range_normalized) {
        return update_routing_replace_range_with_lock(*routing, norm_min, norm_max);
    }
    const Range& range = target->second.m_def.m_range;
    return update_routing_replace_range_with_lock(*routing,
                                                  range.from_normalized(norm_min),
                                                  range.from_normalized(norm_max));
}

bool ModulationMatrix::clear_routing_replace_range(std::string_view source_id,
                                                   std::string_view target_id) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(source_id, target_id);
    if (!routing) { return false; }
    return clear_routing_replace_range_with_lock(*routing);
}

bool ModulationMatrix::clear_routing_replace_range(uint32_t routing_id) {
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(routing_id);
    if (!routing) { return false; }
    return clear_routing_replace_range_with_lock(*routing);
}

bool ModulationMatrix::set_routing_enabled(uint32_t routing_id, bool enabled) {
    const RoutingEnabled change{.m_routing_id = routing_id, .m_enabled = enabled};
    return set_routings_enabled({&change, 1}) == 1;
}

bool ModulationMatrix::set_routing_enabled(std::string_view source_id,
                                           std::string_view target_id,
                                           bool enabled) {
    // Looked up and applied under one lock: a from_json() in between could
    // give the id to another routing.
    std::scoped_lock const lock(m_writer_mutex);
    auto* routing = find_user_routing_with_lock(source_id, target_id);
    if (!routing) { return false; }
    const RoutingEnabled change{.m_routing_id = routing->m_id, .m_enabled = enabled};
    return set_routings_enabled_with_lock({&change, 1}) == 1;
}

size_t ModulationMatrix::set_routings_enabled(std::span<const RoutingEnabled> changes) {
    std::scoped_lock const lock(m_writer_mutex);
    return set_routings_enabled_with_lock(changes);
}

size_t ModulationMatrix::set_routings_enabled_with_lock(std::span<const RoutingEnabled> changes) {
    // One seqlock batch (the mutex makes this the only writer): the audio
    // thread sees all of these flags or none (snapshot_routing_enabled()).
    // Closed on every exit, a throw included (m_config.read() may register
    // this thread as a reader), or the sequence would stay odd for good.
    struct WriteSection {
        explicit WriteSection(thl::SeqLock& seqlock) : m_seqlock(seqlock) {
            m_seqlock.write_begin();
        }
        ~WriteSection() { m_seqlock.write_end(); }
        WriteSection(const WriteSection&) = delete;
        WriteSection& operator=(const WriteSection&) = delete;
        WriteSection(WriteSection&&) = delete;
        WriteSection& operator=(WriteSection&&) = delete;
        thl::SeqLock& m_seqlock;
    };
    const WriteSection section(m_enabled_lock);

    size_t applied = 0;
    m_config.read([&](const ProcessingConfig& config) {
        for (const auto& c : changes) {
            auto* routing = find_user_routing_with_lock(c.m_routing_id);
            if (!routing) { continue; }
            routing->m_enabled = c.m_enabled;
            store_routing_enabled_with_lock(config, c.m_routing_id, c.m_enabled);
            ++applied;
        }
    });
    return applied;
}

const ResolvedTarget* ModulationMatrix::get_target(const std::string_view id) const {
    auto it = m_targets.find(id);
    return it != m_targets.end() ? &it->second : nullptr;
}

ResolvedTarget* ModulationMatrix::get_target(const std::string_view id) {
    auto it = m_targets.find(id);
    return it != m_targets.end() ? &it->second : nullptr;
}

// ── Schedule rebuild (Tarjan SCC + topological sort) ──────────────────────────

void ModulationMatrix::rebuild_schedule() {
    std::scoped_lock const lock(m_writer_mutex);
    rebuild_schedule_with_lock();
}

std::vector<ScheduleStep> ModulationMatrix::get_schedule() const {
    return m_config.read([](const ProcessingConfig& config) { return config.m_schedule; });
}

void ModulationMatrix::rebuild_schedule_with_lock() {
    // ── Pass 1: Validate routings by scope and collect per-target needs ──
    //
    // Scope validity table (src.scope × tgt.scope):
    //   (Global, Global)           → accepted as GlobalToGlobal
    //   (Global, S ≠ Global)       → accepted as GlobalToScoped (broadcast)
    //   (S, S)                     → accepted as ScopedToScoped (same non-global scope)
    //   (S1, S2) both non-global,
    //     S1 != S2                 → rejected as CrossScope
    //   (S ≠ Global, Global)       → rejected as ScopedToGlobal (scope-narrowing)
    //
    // Allocation is still routing-derived: we collect per-target flags for
    // additive/replace and same-scope-routing presence, then allocate only
    // what's needed. A per-voice-scope parameter with only Global routings
    // allocates MonoBuffers only.
    struct TargetInfo {
        bool m_has_same_scope_routing = false;
        bool m_global_additive = false;
        bool m_global_replace = false;
        bool m_same_scope_additive = false;
        bool m_same_scope_replace = false;
        // Total Replace/ReplaceHold routings on this target across both
        // scope pairings. ≥2 triggers allocation of the per-sample priority
        // and freshness buffers so apply_replace_sample / _voice can gate
        // writes inline; single-Replace targets skip both buffers and take
        // the unconditional-write fast path.
        uint32_t m_replace_count = 0;
        // A global Replace/ReplaceHold routing asks to share the target with
        // the host (ModulationRouting::m_share_with_host).
        bool m_host_share = false;
    };
    std::unordered_map<std::string, TargetInfo> target_info;

    // Tracks routings rejected during pass 1a so pass 2 skips them cleanly.
    std::unordered_set<uint32_t> rejected_routing_ids;

    for (const auto& routing : m_user_routings) {
        auto src_it = m_sources.find(routing.m_source_id);
        auto tgt_it = m_targets.find(routing.m_target_id);
        if (src_it == m_sources.end() || tgt_it == m_targets.end()) { continue; }

        const ModulationScope src_scope = src_it->second->scope();
        const ModulationScope tgt_scope = tgt_it->second.m_scope;
        const bool src_global = src_scope == k_global_scope;
        const bool tgt_global = tgt_scope == k_global_scope;

        // Reject ScopedToGlobal: voice source into a mono-only parameter.
        if (!src_global && tgt_global) {
            thl::Logger::logf(
                thl::Logger::LogLevel::Warning,
                "modulation",
                "Routing rejected (ScopedToGlobal): scoped source '%s' (scope '%s') -> "
                "global target '%s'. Scope narrowing is not supported.",
                routing.m_source_id.c_str(),
                src_scope.m_name,
                routing.m_target_id.c_str());
            rejected_routing_ids.insert(routing.m_id);
            continue;
        }

        // Reject CrossScope: two different non-global scopes.
        if (!src_global && !tgt_global && src_scope != tgt_scope) {
            thl::Logger::logf(
                thl::Logger::LogLevel::Warning,
                "modulation",
                "Routing rejected (CrossScope): source '%s' scope '%s' != target '%s' scope '%s'. "
                "Cross-scope modulation is not supported.",
                routing.m_source_id.c_str(),
                src_scope.m_name,
                routing.m_target_id.c_str(),
                tgt_scope.m_name);
            rejected_routing_ids.insert(routing.m_id);
            continue;
        }

        const bool same_scope = !src_global && !tgt_global && src_scope == tgt_scope;
        const bool is_replace = routing.m_combine_mode == CombineMode::Replace ||
                                routing.m_combine_mode == CombineMode::ReplaceHold;
        auto& info = target_info[routing.m_target_id];
        if (same_scope) {
            info.m_has_same_scope_routing = true;
            if (is_replace) {
                info.m_same_scope_replace = true;
            } else {
                info.m_same_scope_additive = true;
            }
        } else {
            // src_global == true (the only remaining accepted case)
            if (is_replace) {
                info.m_global_replace = true;
                if (routing.m_share_with_host) { info.m_host_share = true; }
            } else {
                info.m_global_additive = true;
            }
        }
        if (is_replace) { ++info.m_replace_count; }
    }

    // ── Pass 1b: Allocate per-target buffers ─────────────────────────────
    // Rule:
    //   - Any same-scope routing → VoiceBuffers (sized via matrix voice_count
    //     of the target's scope). Global routings to the same target broadcast
    //     into those VoiceBuffers (the existing GlobalToScoped write path).
    //   - No same-scope routing, only global routings → MonoBuffers.
    //   - No routings → no buffers.
    for (auto& [id, target] : m_targets) {
        auto it = target_info.find(id);
        const bool has_any = it != target_info.end();
        const bool has_poly = has_any && it->second.m_has_same_scope_routing;
        const bool has_mono =
            has_any && !has_poly && (it->second.m_global_additive || it->second.m_global_replace);

        // Per-sample priority watermark: only allocated when ≥2 Replace
        // routings target this parameter. Single-Replace targets keep the
        // unconditional-write fast path with priority_buf == nullptr.
        const bool vrp = has_any && it->second.m_replace_count >= 2;

        // The host hand-over runs on mono buffers only: a polyphonic target
        // keeps its routings' plain Replace behaviour.
        const bool share = has_mono && it->second.m_host_share;
        const bool share_ignored = has_poly && it->second.m_host_share;
        if (share_ignored && !target.m_host_share_ignored_warned) {
            thl::Logger::logf(thl::Logger::LogLevel::Warning,
                              "modulation",
                              "Target '%s' is polyphonic: m_share_with_host is ignored.",
                              id.c_str());
        }
        target.m_host_share_ignored_warned = share_ignored;

        // Voice buffers. Skip allocation when the scope is registered with zero
        // voices — there's nothing for downstream consumers to index into.
        const uint32_t nv = has_poly ? voice_count(target.m_scope) : 0u;
        if (has_poly && nv > 0) {
            const bool va = it->second.m_same_scope_additive || it->second.m_global_additive;
            const bool vr = it->second.m_same_scope_replace || it->second.m_global_replace;
            auto* cur = target.m_voice_owner.get();
            const bool geometry_matches = cur != nullptr && cur->m_num_voices == nv &&
                                          cur->m_block_size == m_samples_per_block &&
                                          cur->m_has_additive == va && cur->m_has_replace == vr &&
                                          cur->m_has_replace_priority == vrp;
            if (!geometry_matches) {
                auto fresh = std::make_unique<VoiceBuffers>(nv, m_samples_per_block, va, vr, vrp);
                target.m_voice.store(fresh.get(), std::memory_order_release);
                if (target.m_voice_owner) {
                    target.m_voice_retired.push_back(std::move(target.m_voice_owner));
                }
                target.m_voice_owner = std::move(fresh);
            }
        } else if (target.m_voice_owner) {
            target.m_voice.store(nullptr, std::memory_order_release);
            target.m_voice_retired.push_back(std::move(target.m_voice_owner));
        }

        // Mono buffers
        if (has_mono) {
            const bool ma = it->second.m_global_additive;
            const bool mr = it->second.m_global_replace;
            auto* cur = target.m_mono_owner.get();
            const bool geometry_matches =
                cur != nullptr && cur->m_block_size == m_samples_per_block &&
                cur->m_has_additive == ma && cur->m_has_replace == mr &&
                cur->m_has_replace_priority == vrp && cur->m_has_host_share == share;
            if (!geometry_matches) {
                auto fresh = std::make_unique<MonoBuffers>(m_samples_per_block, ma, mr, vrp, share);
                target.m_mono.store(fresh.get(), std::memory_order_release);
                if (target.m_mono_owner) {
                    target.m_mono_retired.push_back(std::move(target.m_mono_owner));
                }
                target.m_mono_owner = std::move(fresh);
            }
        } else if (target.m_mono_owner) {
            target.m_mono.store(nullptr, std::memory_order_release);
            target.m_mono_retired.push_back(std::move(target.m_mono_owner));
        }
    }

    // ── Pass 2: Resolve routings ────────────────────────────────────────
    std::vector<ResolvedRouting> new_routings;
    // The Multiply routings that add on a polyphonic target now: each is warned
    // about once while it stays so, and again if it comes back after a change.
    std::unordered_set<uint32_t> poly_multiply;
    for (auto& routing : m_user_routings) {
        auto src_it = m_sources.find(routing.m_source_id);
        auto tgt_it = m_targets.find(routing.m_target_id);

        if (src_it == m_sources.end() || tgt_it == m_targets.end()) { continue; }
        if (rejected_routing_ids.contains(routing.m_id)) { continue; }

        // Derive routing mode from target buffer allocation + source scope.
        // Pass 1 rejected the CrossScope and ScopedToGlobal cases, so only
        // three accepted modes remain.
        const bool src_global = src_it->second->is_global();
        const bool tgt_poly = tgt_it->second.m_voice_owner != nullptr;

        RoutingMode routing_mode;
        if (tgt_poly) {
            routing_mode = src_global ? RoutingMode::GlobalToScoped : RoutingMode::ScopedToScoped;
        } else {
            routing_mode = RoutingMode::GlobalToGlobal;
        }

        // Voice mismatch warning for ScopedToScoped. Read both counts from the
        // scope registry rather than from the live source/target state: the
        // source hasn't necessarily been prepare()'d yet when add_routing is
        // called before matrix.prepare(), and the target's voice_owner may
        // not be allocated at this point either. The scope registry is the
        // authoritative count for both ends.
        if (routing_mode == RoutingMode::ScopedToScoped) {
            const uint32_t src_v = voice_count(src_it->second->scope());
            const uint32_t tgt_v = voice_count(tgt_it->second.m_scope);
            if (src_v != tgt_v) {
                thl::Logger::logf(
                    thl::Logger::LogLevel::Warning,
                    "modulation",
                    "Voice count mismatch: source '%s' has %u voices, target '%s' has %u "
                    "— only %u voices will be modulated",
                    routing.m_source_id.c_str(),
                    src_v,
                    routing.m_target_id.c_str(),
                    tgt_v,
                    std::min(src_v, tgt_v));
            }
        }

        // Multiply folds a mono chain: on a polyphonic target it adds.
        CombineMode combine_mode = routing.m_combine_mode;
        if (combine_mode == CombineMode::Multiply && routing_mode != RoutingMode::GlobalToGlobal) {
            poly_multiply.insert(routing.m_id);
            if (!m_warned_poly_multiply.contains(routing.m_id)) {
                thl::Logger::logf(
                    thl::Logger::LogLevel::Warning,
                    "modulation",
                    "Multiply routing '%s' -> '%s' on a polyphonic target adds instead.",
                    routing.m_source_id.c_str(),
                    routing.m_target_id.c_str());
            }
            combine_mode = CombineMode::Additive;
        }

        ResolvedRouting r;
        r.m_id = routing.m_id;
        r.m_source = src_it->second;
        r.m_target = &tgt_it->second;
        r.m_depth.store(routing.m_depth, std::memory_order_relaxed);
        r.m_depth_mode = routing.m_depth_mode;
        r.m_combine_mode = combine_mode;
        r.m_chain_position = routing.m_chain_position;
        r.m_chain_depth.store(
            to_chain_units(routing.m_depth, combine_mode, routing.m_depth_mode, tgt_it->second),
            std::memory_order_relaxed);
        r.m_chain_offset.store(
            to_chain_units(routing.m_offset, combine_mode, routing.m_depth_mode, tgt_it->second),
            std::memory_order_relaxed);
        r.m_routing_mode = routing_mode;
        r.m_max_decimation = routing.m_max_decimation;
        r.m_replace_priority = routing.m_replace_priority;
        // Hold-priority defaults to the active priority when the user hasn't
        // overridden it — matches pre-feature behavior for ReplaceHold.
        r.m_replace_hold_priority =
            routing.m_replace_hold_priority.value_or(routing.m_replace_priority);
        // On a target shared with the host a gesture is host activity, handed
        // over by the hand-over pass instead of skipping the routing.
        const bool tgt_shared =
            tgt_it->second.m_mono_owner != nullptr && tgt_it->second.m_mono_owner->m_has_host_share;
        r.m_skip_during_gesture = routing.m_skip_during_gesture && !tgt_shared;
        r.m_enabled.store(routing.m_enabled, std::memory_order_relaxed);
        r.m_block_enabled = routing.m_enabled;
        r.m_enabled_edge_pending = true;
        r.m_samples_until_update = 0;

        // Replace range — copy from user routing.
        r.m_replace_range_min.store(routing.m_replace_range_min, std::memory_order_relaxed);
        r.m_replace_range_max.store(routing.m_replace_range_max, std::memory_order_relaxed);
        r.m_has_replace_range.store(routing.m_has_replace_range, std::memory_order_relaxed);
        r.m_replace_range_normalized.store(routing.m_replace_range_normalized,
                                           std::memory_order_relaxed);

        // Size per-voice held state for polyphonic Replace routings. Plain
        // Replace also gets m_held_voice_values sized so the apply helpers
        // can write into it on every active sample without a per-mode branch
        // (the values just go unread when the routing isn't ReplaceHold).
        // m_held_voice_active gates the ReplaceHold fallback so voices that
        // have never received a live contribution stay silent.
        const bool tgt_replace = r.m_combine_mode == CombineMode::Replace ||
                                 r.m_combine_mode == CombineMode::ReplaceHold;

        if (tgt_replace && tgt_poly) {
            const uint32_t nv = tgt_it->second.m_voice_owner->m_num_voices;
            r.m_held_voice_values.assign(nv, 0.0f);
            r.m_held_voice_active.assign(nv, uint8_t{0});

            // Freshness vectors are sized for *every* poly Replace routing,
            // even when this target currently has a single Replace writer and
            // the fast path would never read them. Which path a routing takes
            // is decided at RT by the buffer's m_has_replace_priority flag, and
            // that buffer is published one step before the ProcessingConfig
            // (see the flag-gate rationale above apply_routing_global_to_global).
            // In that window an old single-Replace routing can load a fresh
            // buffer whose flag has just gone false → true, take the multi-
            // Replace branch, and index vectors its own rebuild never sized.
            // Sizing unconditionally costs nv * 17 bytes per routing and closes
            // the window; the alternative — gating on a flag the routing cannot
            // see — does not exist here.
            r.m_voice_active_phase_start.assign(nv, uint64_t{0});
            r.m_voice_last_active_sample.assign(nv, uint64_t{0});
            r.m_voice_was_active_prev.assign(nv, uint8_t{0});
        }
        r.m_held_mono_active = false;
        r.m_active_phase_start = 0;
        r.m_last_active_sample = 0;
        r.m_was_active_prev = false;

        // Pre-compute effective depth for the RT hot path.
        r.m_depth_abs_precomputed.store(compute_depth_precomputed(routing, tgt_it->second),
                                        std::memory_order_relaxed);
        r.m_offset_abs_precomputed.store(
            compute_precomputed(routing, tgt_it->second, routing.m_offset),
            std::memory_order_relaxed);
        new_routings.push_back(r);
    }
    m_warned_poly_multiply = std::move(poly_multiply);

    // Chain targets: a global target with a Multiply routing. Its Additive and
    // Multiply routings write to their own buffers, folded in chain order
    // after the schedule.
    std::unordered_set<const ResolvedTarget*> chain_targets;
    for (const auto& r : new_routings) {
        if (r.m_combine_mode == CombineMode::Multiply) { chain_targets.insert(r.m_target); }
    }
    for (auto& r : new_routings) {
        if (chain_targets.contains(r.m_target) && is_chained_mode(r.m_combine_mode)) {
            r.m_chain_buffer.assign(m_samples_per_block, 0.0f);
            r.m_chain_active.assign(m_samples_per_block, 0);
        }
    }

    // Build target → owning source map (for dependency graph).
    std::unordered_map<std::string, std::string> target_owner;
    for (auto& [source_id, source] : m_sources) {
        for (auto& key : source->parameter_keys()) { target_owner[key] = source_id; }
    }

    // Build dependency graph
    std::vector<std::string> source_ids;
    source_ids.reserve(m_sources.size());
    for (auto& [id, _] : m_sources) { source_ids.push_back(id); }

    std::unordered_map<std::string, std::vector<std::string>> adj;
    std::unordered_map<std::string, bool> has_self_edge;
    for (auto& id : source_ids) {
        adj[id] = {};
        has_self_edge[id] = false;
    }

    for (auto& routing : m_user_routings) {
        auto owner_it = target_owner.find(routing.m_target_id);
        if (owner_it == target_owner.end()) { continue; }

        const std::string_view owner_id = owner_it->second;
        if (owner_id == routing.m_source_id) {
            has_self_edge[std::string(owner_id)] = true;
        } else {
            adj[std::string(owner_id)].push_back(routing.m_source_id);
        }
    }

    // Build the schedule via Tarjan SCC
    std::vector<ScheduleStep> new_schedule;
    build_schedule_from_graph(source_ids, adj, has_self_edge, new_schedule);

    // Collect active target pointers — only targets with resolved routings
    std::vector<ResolvedTarget*> new_active_targets;
    new_active_targets.reserve(target_info.size());
    for (auto& [id, target] : m_targets) {
        if (target_info.contains(id)) { new_active_targets.push_back(&target); }
    }

    // Targets shared with the host. One that was not shared by the previous
    // rebuild starts its hand-over from the host (the audio thread resets it).
    std::vector<ResolvedTarget*> new_host_share_targets;
    for (auto& [id, target] : m_targets) {
        const bool shared = target_info.contains(id) && target.m_mono_owner != nullptr &&
                            target.m_mono_owner->m_has_host_share;
        if (shared) {
            if (!target.m_host_share_published) {
                target.m_host_share.m_reset_pending.store(true, std::memory_order_release);
            }
            new_host_share_targets.push_back(&target);
        }
        target.m_host_share_published = shared;
    }

    // Collect every registered source for the drain pass. Includes sources
    // with no routings — pre_process_block() must still run so input-driven
    // sources can consume events and maintain their internal state.
    std::vector<ModulationSource*> new_all_sources;
    new_all_sources.reserve(m_sources.size());
    for (auto& [id, source] : m_sources) { new_all_sources.push_back(source); }

    // Publish everything atomically via RCU.
    //
    // replace(), not update(): every one of ProcessingConfig's members is
    // assigned below, so copying the live version first would be wasted work —
    // and worse, it would be a data race. The audio thread writes per-routing
    // scratch state (m_held_voice_values, m_voice_was_active_prev and the rest
    // of the mutable freshness fields) straight through the const ResolvedRouting
    // it is processing; update()'s deep copy reads those same bytes on the
    // writer thread with nothing ordering them. replace() builds the new config
    // from an empty one and never touches the version the readers hold.
    m_config.replace([&](ProcessingConfig& config) {
        config.m_routings = std::move(new_routings);
        config.m_schedule = std::move(new_schedule);
        config.m_active_targets = std::move(new_active_targets);
        config.m_host_share_targets = std::move(new_host_share_targets);
        config.m_all_sources = std::move(new_all_sources);
        config.m_block_processors = m_block_processors;
        config.m_prepared = m_prepared;
        config.m_routings_by_source.clear();
        for (const auto& r : config.m_routings) {
            config.m_routings_by_source[r.m_source].push_back(&r);
        }

        // One chain per chain target, in the order the routings first name it
        // (deterministic, unlike the set of target pointers).
        config.m_chains.clear();
        for (const auto& r : config.m_routings) {
            if (r.m_chain_buffer.empty()) { continue; }
            auto it = std::ranges::find(config.m_chains, r.m_target, &ChainTarget::m_target);
            if (it == config.m_chains.end()) {
                ChainTarget chain;
                chain.m_target = r.m_target;
                const auto* range = r.m_target->m_range;
                if (range != nullptr && !r.m_target->m_uses_normalized_buffer) {
                    chain.m_scale = range->m_max - range->m_min;
                }
                config.m_chains.push_back(std::move(chain));
                it = std::prev(config.m_chains.end());
            }
            it->m_routings.push_back(&r);
        }
        for (auto& chain : config.m_chains) {
            std::ranges::sort(chain.m_routings, {}, [](const ResolvedRouting* r) {
                return std::pair{r->m_chain_position, r->m_id};
            });
        }
    });

    // Drain retired buffers. After m_config.update() the old ProcessingConfig
    // is retired into the RCU's deferred-reclamation list; after synchronize()
    // returns, every in-flight audio block that was still inside a ReadScope
    // has left it, so the target-owned buffer pointers they may have read are
    // guaranteed to be past their last use. Only then is it safe to destroy
    // the retired VoiceBuffers / MonoBuffers instances.
    m_config.synchronize();
    for (auto& [id, target] : m_targets) {
        target.m_voice_retired.clear();
        target.m_mono_retired.clear();
    }
}

void ModulationMatrix::build_schedule_from_graph(
    const std::vector<std::string>& source_ids,
    const std::unordered_map<std::string, std::vector<std::string>>& adj,
    const std::unordered_map<std::string, bool>& has_self_edge,
    std::vector<ScheduleStep>& out_schedule) {
    // Tarjan's SCC algorithm
    int index_counter = 0;
    std::unordered_map<std::string, int> index;
    std::unordered_map<std::string, int> lowlink;
    std::unordered_map<std::string, bool> on_stack;
    std::stack<std::string> stack;
    std::vector<std::vector<std::string>> sccs;

    std::function<void(const std::string&)> strongconnect = [&](const std::string& v) {
        index[v] = index_counter;
        lowlink[v] = index_counter;
        ++index_counter;
        stack.push(v);
        on_stack[v] = true;

        auto adj_it = adj.find(v);
        if (adj_it != adj.end()) {
            for (auto& w : adj_it->second) {
                if (index.find(w) == index.end()) {
                    strongconnect(w);
                    lowlink[v] = std::min(lowlink[v], lowlink[w]);
                } else if (on_stack[w]) {
                    lowlink[v] = std::min(lowlink[v], index[w]);
                }
            }
        }

        if (lowlink[v] == index[v]) {
            std::vector<std::string> scc;
            std::string w;
            do {
                w = stack.top();
                stack.pop();
                on_stack[w] = false;
                scc.push_back(w);
            } while (w != v);
            sccs.push_back(std::move(scc));
        }
    };

    for (auto& id : source_ids) {
        if (index.find(id) == index.end()) { strongconnect(id); }
    }

    for (auto& scc : sccs) {
        auto self_it = has_self_edge.find(scc[0]);
        bool const self_loop = self_it != has_self_edge.end() && self_it->second;

        if (scc.size() == 1 && !self_loop) {
            auto src_it = m_sources.find(scc[0]);
            if (src_it != m_sources.end()) { out_schedule.emplace_back(BulkStep{src_it->second}); }
        } else {
            CyclicStep step;
            step.m_sources.reserve(scc.size());
            for (auto& id : scc) {
                auto src_it = m_sources.find(id);
                if (src_it != m_sources.end()) { step.m_sources.push_back(src_it->second); }
            }
            out_schedule.emplace_back(std::move(step));
        }
    }
}

// ── Routing application helpers ─────────────────────────────────────────────

namespace {

// High bit of the per-sample freshness watermark indicating "a live writer
// wrote this slot." Live writers OR this into their freshness; held writers
// leave it clear. Because any value with bit 63 set is strictly greater than
// any value without, the comparison `fresh >= freshness_buf[i]` naturally
// enforces "live > held at same priority" with no extra branch.
constexpr uint64_t k_live_freshness_bit = uint64_t{1} << 63;

// Helper: apply a single replace sample with ReplaceHold support.
//
// priority_buf / freshness_buf are null on single-Replace targets (no
// contention — fast path writes unconditionally and skips freshness state
// updates entirely). On multi-Replace targets the writes are gated: higher
// priority always wins, and on a priority tie the freshness watermark
// resolves it — live > held, then more recently-started live (resp. more
// recently-active held) wins.
//
// Active and held writes use independent priorities (m_replace_priority vs
// m_replace_hold_priority) so a routing can yield the parameter to a peer
// when it transitions from active to held.
inline void apply_replace_sample(const ResolvedRouting& routing,
                                 float* replace_buf,
                                 uint8_t* active_buf,
                                 uint32_t* priority_buf,
                                 uint64_t* freshness_buf,
                                 size_t i,
                                 uint64_t block_offset,
                                 float value,
                                 bool src_active) TANH_NONBLOCKING_FUNCTION {
    if (priority_buf == nullptr) {
        // Single-Replace fast path: no contender, no priority/freshness work.
        if (src_active) {
            replace_buf[i] = value;
            active_buf[i] = 1;
            routing.m_held_value = value;
            routing.m_held_mono_active = true;
        } else if (routing.m_combine_mode == CombineMode::ReplaceHold &&
                   routing.m_held_mono_active) {
            replace_buf[i] = routing.m_held_value;
            active_buf[i] = 1;
        }
        return;
    }

    // Multi-Replace path: track freshness and gate writes against the
    // per-sample watermark.
    const uint64_t now = block_offset + i;
    const bool was_prev_active = routing.m_was_active_prev;
    routing.m_was_active_prev = src_active;

    if (src_active) {
        if (!was_prev_active) { routing.m_active_phase_start = now; }
        routing.m_last_active_sample = now;

        const uint32_t prio = routing.m_replace_priority;
        const uint64_t fresh = k_live_freshness_bit | routing.m_active_phase_start;
        const bool wins =
            prio > priority_buf[i] || (prio == priority_buf[i] && fresh >= freshness_buf[i]);
        if (wins) {
            replace_buf[i] = value;
            active_buf[i] = 1;
            priority_buf[i] = prio;
            freshness_buf[i] = fresh;
        }
        routing.m_held_value = value;
        routing.m_held_mono_active = true;
    } else if (routing.m_combine_mode == CombineMode::ReplaceHold && routing.m_held_mono_active) {
        // Only hold after the source has been active at least once — a routing
        // that has never seen a live sample must not broadcast active=1 with
        // the default-0 held value.
        const uint32_t prio = routing.m_replace_hold_priority;
        const uint64_t fresh = routing.m_last_active_sample;  // bit 63 clear
        const bool wins =
            prio > priority_buf[i] || (prio == priority_buf[i] && fresh >= freshness_buf[i]);
        if (wins) {
            replace_buf[i] = routing.m_held_value;
            active_buf[i] = 1;
            priority_buf[i] = prio;
            freshness_buf[i] = fresh;
        }
    }
}

// Helper: apply a single replace sample for poly with per-voice held values.
//
// On single-Replace targets (priority_buf == nullptr) there is no contender —
// take the fast path that writes unconditionally and skips every freshness-
// state access. Both paths bounds-check `voice` against the vector they are
// about to index: the routing was sized against the voice count of the buffer
// live at *its* rebuild, and the buffer this block loaded may already be a
// newer one.
inline void apply_replace_sample_voice(const ResolvedRouting& routing,
                                       float* replace_buf,
                                       uint8_t* active_buf,
                                       uint32_t* priority_buf,
                                       uint64_t* freshness_buf,
                                       size_t i,
                                       uint64_t block_offset,
                                       float value,
                                       bool src_active,
                                       uint32_t voice) TANH_NONBLOCKING_FUNCTION {
    if (voice >= routing.m_held_voice_values.size()) { return; }

    if (priority_buf == nullptr) {
        // Single-Replace fast path: write unconditionally; do not touch
        // freshness vectors (they are not allocated on this target).
        if (src_active) {
            replace_buf[i] = value;
            active_buf[i] = 1;
            routing.m_held_voice_values[voice] = value;
            routing.m_held_voice_active[voice] = 1;
        } else if (routing.m_combine_mode == CombineMode::ReplaceHold &&
                   routing.m_held_voice_active[voice]) {
            replace_buf[i] = routing.m_held_voice_values[voice];
            active_buf[i] = 1;
        }
        return;
    }

    // Multi-Replace path. The three freshness vectors are sized together, so
    // one check covers all of them.
    if (voice >= routing.m_voice_was_active_prev.size()) { return; }

    const uint64_t now = block_offset + i;
    const bool was_prev_active = routing.m_voice_was_active_prev[voice] != 0;
    routing.m_voice_was_active_prev[voice] = src_active ? uint8_t{1} : uint8_t{0};

    if (src_active) {
        if (!was_prev_active) { routing.m_voice_active_phase_start[voice] = now; }
        routing.m_voice_last_active_sample[voice] = now;

        const uint32_t prio = routing.m_replace_priority;
        const uint64_t fresh = k_live_freshness_bit | routing.m_voice_active_phase_start[voice];
        const bool wins =
            prio > priority_buf[i] || (prio == priority_buf[i] && fresh >= freshness_buf[i]);
        if (wins) {
            replace_buf[i] = value;
            active_buf[i] = 1;
            priority_buf[i] = prio;
            freshness_buf[i] = fresh;
        }
        routing.m_held_voice_values[voice] = value;
        routing.m_held_voice_active[voice] = 1;
    } else if (routing.m_combine_mode == CombineMode::ReplaceHold &&
               routing.m_held_voice_active[voice]) {
        // Per-voice gate on the fallback: voices that have never contributed
        // a live sample stay inactive instead of holding the default-0 value.
        const uint32_t prio = routing.m_replace_hold_priority;
        const uint64_t fresh = routing.m_voice_last_active_sample[voice];
        const bool wins =
            prio > priority_buf[i] || (prio == priority_buf[i] && fresh >= freshness_buf[i]);
        if (wins) {
            replace_buf[i] = routing.m_held_voice_values[voice];
            active_buf[i] = 1;
            priority_buf[i] = prio;
            freshness_buf[i] = fresh;
        }
    }
}

// Compute the replace value for a single sample, applying range mapping if active.
inline float compute_replace_value(const ResolvedRouting& routing,
                                   float src_sample) TANH_NONBLOCKING_FUNCTION {
    if (routing.m_has_replace_range.load(std::memory_order_relaxed)) {
        const float raw_depth = routing.m_depth.load(std::memory_order_relaxed);
        const float rmin = routing.m_replace_range_min.load(std::memory_order_relaxed);
        const float rmax = routing.m_replace_range_max.load(std::memory_order_relaxed);
        const float depth_abs = std::abs(raw_depth);
        const float value = raw_depth >= 0.0f ? rmin + src_sample * depth_abs * (rmax - rmin)
                                              : rmax - src_sample * depth_abs * (rmax - rmin);
        // A normalized range goes through the target's curve to plain units
        // (clamped: a bipolar source or a depth above 1 must not reach pow() below 0).
        if (routing.m_replace_range_normalized.load(std::memory_order_relaxed) &&
            routing.m_target != nullptr && routing.m_target->m_range != nullptr) {
            return routing.m_target->m_range->from_normalized(std::clamp(value, 0.0f, 1.0f));
        }
        return value;
    }
    return src_sample * routing.m_depth_abs_precomputed.load(std::memory_order_relaxed);
}

// compute_replace_value() with the routing's settings read once, for a whole
// block: the same arithmetic, in the same order, so the values are the same.
// (A setting written mid-block lands at the next block instead.)
struct ReplaceMap {
    explicit ReplaceMap(const ResolvedRouting& routing) {
        m_range = routing.m_has_replace_range.load(std::memory_order_relaxed);
        if (m_range) {
            const float raw_depth = routing.m_depth.load(std::memory_order_relaxed);
            m_up = raw_depth >= 0.0f;
            m_min = routing.m_replace_range_min.load(std::memory_order_relaxed);
            m_max = routing.m_replace_range_max.load(std::memory_order_relaxed);
            m_depth_abs = std::abs(raw_depth);
            if (routing.m_replace_range_normalized.load(std::memory_order_relaxed) &&
                routing.m_target != nullptr) {
                m_curve = routing.m_target->m_range;
            }
        } else {
            m_depth_abs = routing.m_depth_abs_precomputed.load(std::memory_order_relaxed);
        }
    }

    float operator()(float src_sample) const TANH_NONBLOCKING_FUNCTION {
        if (!m_range) { return src_sample * m_depth_abs; }
        const float value = m_up ? m_min + src_sample * m_depth_abs * (m_max - m_min)
                                 : m_max - src_sample * m_depth_abs * (m_max - m_min);
        if (m_curve != nullptr) {
            // The curve (a pow() or so) only where the input changed: a
            // source holds its value between change points.
            const auto bits = std::bit_cast<uint32_t>(value);
            if (!m_have_last || bits != m_last_in) {
                m_last_out = m_curve->from_normalized(std::clamp(value, 0.0f, 1.0f));
                m_last_in = bits;
                m_have_last = true;
            }
            return m_last_out;
        }
        return value;
    }

    bool m_range = false;
    bool m_up = true;
    float m_min = 0.0f;
    float m_max = 1.0f;
    float m_depth_abs = 0.0f;
    const thl::Range* m_curve = nullptr;
    // The last curve conversion (operator()).
    mutable uint32_t m_last_in = 0;
    mutable float m_last_out = 0.0f;
    mutable bool m_have_last = false;
};

// Whether no sample of `mask` is set (vectorizes; cheaper than the per-sample
// work it lets a resting source skip).
inline bool none_active(const uint8_t* mask, size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    uint8_t any = 0;
    for (size_t i = 0; i < num_samples; ++i) { any |= mask[i]; }
    return any == 0;
}

// apply_replace_sample_voice() over a block for one voice of a multi-Replace
// target (priority and freshness gates): the same writes and the same routing
// state, kept in locals. `src_active` null: every sample is active.
inline bool replace_block_multi_voice(const ResolvedRouting& routing,
                                      const ReplaceMap& map,
                                      const float* src,
                                      const uint8_t* src_active,
                                      float* out,
                                      uint8_t* out_active,
                                      uint32_t* priority_buf,
                                      uint64_t* freshness_buf,
                                      size_t num_samples,
                                      uint64_t block_offset,
                                      uint32_t voice) TANH_NONBLOCKING_FUNCTION {
    if (voice >= routing.m_held_voice_values.size() ||
        voice >= routing.m_voice_was_active_prev.size() || num_samples == 0) {
        return false;
    }
    const bool hold = routing.m_combine_mode == CombineMode::ReplaceHold;
    bool held_active = routing.m_held_voice_active[voice] != 0;
    float held_value = routing.m_held_voice_values[voice];
    uint64_t last_active = routing.m_voice_last_active_sample[voice];

    if (src_active != nullptr && none_active(src_active, num_samples)) {
        // At rest: the edge detector ends low, and only the held value (if
        // any) competes, with the same priority and freshness all block.
        routing.m_voice_was_active_prev[voice] = 0;
        if (!hold || !held_active) { return false; }
        const uint32_t prio = routing.m_replace_hold_priority;
        const uint64_t fresh = last_active;
        for (size_t i = 0; i < num_samples; ++i) {
            if (prio > priority_buf[i] || (prio == priority_buf[i] && fresh >= freshness_buf[i])) {
                out[i] = held_value;
                out_active[i] = 1;
                priority_buf[i] = prio;
                freshness_buf[i] = fresh;
            }
        }
        return true;
    }

    bool was_prev = routing.m_voice_was_active_prev[voice] != 0;
    uint64_t phase_start = routing.m_voice_active_phase_start[voice];
    const uint32_t live_prio = routing.m_replace_priority;
    const uint32_t hold_prio = routing.m_replace_hold_priority;
    for (size_t i = 0; i < num_samples; ++i) {
        const bool active = src_active == nullptr || src_active[i] != 0;
        const uint64_t now = block_offset + i;
        const bool prev = was_prev;
        was_prev = active;
        if (active) {
            if (!prev) { phase_start = now; }
            last_active = now;
            const float value = map(src[i]);
            const uint64_t fresh = k_live_freshness_bit | phase_start;
            if (live_prio > priority_buf[i] ||
                (live_prio == priority_buf[i] && fresh >= freshness_buf[i])) {
                out[i] = value;
                out_active[i] = 1;
                priority_buf[i] = live_prio;
                freshness_buf[i] = fresh;
            }
            held_value = value;
            held_active = true;
        } else if (hold && held_active) {
            const uint64_t fresh = last_active;
            if (hold_prio > priority_buf[i] ||
                (hold_prio == priority_buf[i] && fresh >= freshness_buf[i])) {
                out[i] = held_value;
                out_active[i] = 1;
                priority_buf[i] = hold_prio;
                freshness_buf[i] = fresh;
            }
        }
    }
    routing.m_voice_was_active_prev[voice] = was_prev ? 1 : 0;
    routing.m_voice_active_phase_start[voice] = phase_start;
    routing.m_voice_last_active_sample[voice] = last_active;
    routing.m_held_voice_values[voice] = held_value;
    routing.m_held_voice_active[voice] = held_active ? 1 : 0;
    return true;
}

// apply_replace_sample() over a block on a single-Replace target (no priority
// or freshness state): the same writes, with the held state kept in locals.
// `src_active` null: every sample is active.
inline bool replace_block_single(const ReplaceMap& map,
                                 bool hold,
                                 const float* src,
                                 const uint8_t* src_active,
                                 float* out,
                                 uint8_t* out_active,
                                 size_t num_samples,
                                 float& held_value,
                                 bool& held_active) TANH_NONBLOCKING_FUNCTION {
    if (num_samples == 0) { return false; }
    if (src_active == nullptr) {
        for (size_t i = 0; i < num_samples; ++i) { out[i] = map(src[i]); }
        std::memset(out_active, 1, num_samples);
        held_value = out[num_samples - 1];
        held_active = true;
        return true;
    }
    if (none_active(src_active, num_samples)) {
        // At rest: only the held value, if any.
        if (!hold || !held_active) { return false; }
        std::fill_n(out, num_samples, held_value);
        std::memset(out_active, 1, num_samples);
        return true;
    }
    float value = held_value;
    bool active = held_active;
    for (size_t i = 0; i < num_samples; ++i) {
        if (src_active[i] != 0) {
            value = map(src[i]);
            active = true;
            out[i] = value;
            out_active[i] = 1;
        } else if (hold && active) {
            out[i] = value;
            out_active[i] = 1;
        }
    }
    held_value = value;
    held_active = active;
    return true;
}

// GlobalToGlobal: write to mono additive or mono replace buffer.
//
// Flag-gate rationale (applies to every apply_routing_* helper and to the
// change-point propagation sites below).
//
// Rebuild discipline is:
//   1. writer atomically publishes fresh VoiceBuffers / MonoBuffers on each
//      target (with the new set of m_has_additive / m_has_replace flags);
//   2. writer publishes the new ProcessingConfig via m_config.update;
//   3. writer calls m_config.synchronize() to drain in-flight readers;
//   4. writer reclaims retired buffers.
//
// Between steps 1 and 2, an audio block that entered its RCU read scope
// before step 2 is still executing the *old* routings — a routing that was
// classified against the old buffer's flags — but every buffer pointer it
// loads already points at the *new* buffer (step 1 already happened). If the
// new buffer's flag set has shrunk (e.g. the last Additive routing for this
// target was removed, so m_has_additive went true → false), the old routing
// will try to touch m_additive_storage / m_change_point_flags_storage etc.
// that were never allocated on the new buffer → assert / UB.
//
// Gating on the flags we just loaded from the atomic-published buffer turns
// that stale write into a safe no-op. Correctness for the *next* block is
// restored automatically because step 3 guarantees it sees the new config.
//
// The gate covers the case where a flag *shrinks*. m_has_replace_priority can
// also *grow* (false → true, when a second Replace routing lands on the
// target), which sends the old routing down a branch it was never resolved
// for. There is no buffer state to gate on there — the branch is correct to
// take, it just indexes per-routing state — so that case is closed on the
// other side instead: the per-voice freshness vectors are sized for every
// poly Replace routing, contended or not (see pass 2 of
// rebuild_schedule_with_lock).
void apply_routing_global_to_global(const ResolvedRouting& routing,
                                    const ModulationSource* source,
                                    size_t num_samples,
                                    uint64_t block_offset) TANH_NONBLOCKING_FUNCTION {
    auto* mb = routing.m_target->m_mono.load(std::memory_order_acquire);
    if (mb == nullptr) { return; }
    const auto& src_output = source->get_output_buffer();
    if (is_chained_mode(routing.m_combine_mode)) {
        if (!mb->m_has_additive) { return; }
        // A chain target's routing writes its contribution for the fold pass.
        if (!routing.m_chain_buffer.empty()) {
            const bool fully_active = source->is_fully_active();
            for (size_t i = 0; i < num_samples; ++i) {
                write_chain_sample(
                    routing,
                    i,
                    src_output[i],
                    fully_active || source->get_output_active_at(static_cast<uint32_t>(i)) != 0);
            }
            routing.m_chain_written = true;
            return;
        }
        const float depth = routing.m_depth_abs_precomputed.load(std::memory_order_relaxed);
        const float offset = routing.m_offset_abs_precomputed.load(std::memory_order_relaxed);
        mb->m_dirty = true;
        if (source->is_fully_active()) {
            for (size_t i = 0; i < num_samples; ++i) {
                mb->m_additive_buffer[i] += src_output[i] * depth + offset;
            }
        } else {
            for (size_t i = 0; i < num_samples; ++i) {
                if (source->get_output_active_at(static_cast<uint32_t>(i))) {
                    mb->m_additive_buffer[i] += src_output[i] * depth + offset;
                }
            }
        }
    } else {
        if (!mb->m_has_replace) { return; }
        uint32_t* prio_buf = mb->m_has_replace_priority ? mb->m_replace_priority.data() : nullptr;
        uint64_t* fresh_buf = mb->m_has_replace_priority ? mb->m_replace_freshness.data() : nullptr;
        uint8_t* live_buf = mb->m_has_host_share ? mb->m_replace_live.data() : nullptr;
        const uint8_t* activity = source->output_activity();
        if (live_buf != nullptr) {
            mb->m_dirty = true;
            for (size_t i = 0; i < num_samples; ++i) {
                if (activity != nullptr
                        ? activity[i] != 0
                        : source->is_fully_active() ||
                              source->get_output_active_at(static_cast<uint32_t>(i))) {
                    live_buf[i] = 1;
                }
            }
        }
        const ReplaceMap map(routing);
        if (prio_buf == nullptr) {
            if (replace_block_single(
                    map,
                    routing.m_combine_mode == CombineMode::ReplaceHold,
                    src_output.data(),
                    source->is_fully_active() ? nullptr : source->get_output_active().data(),
                    mb->m_replace_buffer.data(),
                    mb->m_replace_active.data(),
                    num_samples,
                    routing.m_held_value,
                    routing.m_held_mono_active)) {
                mb->m_dirty = true;
            }
        } else if (source->is_fully_active()) {
            mb->m_dirty = true;
            for (size_t i = 0; i < num_samples; ++i) {
                apply_replace_sample(routing,
                                     mb->m_replace_buffer.data(),
                                     mb->m_replace_active.data(),
                                     prio_buf,
                                     fresh_buf,
                                     i,
                                     block_offset,
                                     map(src_output[i]),
                                     true);
            }
        } else {
            mb->m_dirty = true;
            for (size_t i = 0; i < num_samples; ++i) {
                const bool active = source->get_output_active_at(static_cast<uint32_t>(i));
                apply_replace_sample(routing,
                                     mb->m_replace_buffer.data(),
                                     mb->m_replace_active.data(),
                                     prio_buf,
                                     fresh_buf,
                                     i,
                                     block_offset,
                                     map(src_output[i]),
                                     active);
            }
        }
    }
}

// ScopedToScoped: write to per-voice additive or replace buffers.
void apply_routing_scoped_to_scoped(const ResolvedRouting& routing,
                                    const ModulationSource* source,
                                    size_t num_samples,
                                    uint64_t block_offset) TANH_NONBLOCKING_FUNCTION {
    auto* vb = routing.m_target->m_voice.load(std::memory_order_acquire);
    if (vb == nullptr) { return; }
    const uint32_t nv = std::min(source->num_voices(), vb->m_num_voices);
    if (is_chained_mode(routing.m_combine_mode)) {
        // See flag-gate rationale on apply_routing_mono_to_mono.
        if (!vb->m_has_additive) { return; }
        const float depth = routing.m_depth_abs_precomputed.load(std::memory_order_relaxed);
        const float offset = routing.m_offset_abs_precomputed.load(std::memory_order_relaxed);
        vb->m_dirty = true;
        if (source->is_fully_active()) {
            for (uint32_t v = 0; v < nv; ++v) {
                const float* in = source->voice_output(v);
                float* out = vb->additive_voice(v);
                for (size_t i = 0; i < num_samples; ++i) { out[i] += in[i] * depth + offset; }
            }
        } else {
            for (uint32_t v = 0; v < nv; ++v) {
                const float* in = source->voice_output(v);
                const uint8_t* src_active = source->voice_output_active(v);
                float* out = vb->additive_voice(v);
                for (size_t i = 0; i < num_samples; ++i) {
                    if (src_active[i]) { out[i] += in[i] * depth + offset; }
                }
            }
        }
    } else {
        if (!vb->m_has_replace) { return; }
        const ReplaceMap map(routing);
        if (!vb->m_has_replace_priority) {
            const bool hold = routing.m_combine_mode == CombineMode::ReplaceHold;
            const uint32_t held_voices =
                std::min(nv, static_cast<uint32_t>(routing.m_held_voice_values.size()));
            for (uint32_t v = 0; v < held_voices; ++v) {
                float held_value = routing.m_held_voice_values[v];
                bool held_active = routing.m_held_voice_active[v] != 0;
                vb->m_dirty |= replace_block_single(
                    map,
                    hold,
                    source->voice_output(v),
                    source->is_fully_active() ? nullptr : source->voice_output_active(v),
                    vb->replace_voice(v),
                    vb->replace_active_voice(v),
                    num_samples,
                    held_value,
                    held_active);
                routing.m_held_voice_values[v] = held_value;
                routing.m_held_voice_active[v] = held_active ? 1 : 0;
            }
        } else {
            for (uint32_t v = 0; v < nv; ++v) {
                vb->m_dirty |= replace_block_multi_voice(
                    routing,
                    map,
                    source->voice_output(v),
                    source->is_fully_active() ? nullptr : source->voice_output_active(v),
                    vb->replace_voice(v),
                    vb->replace_active_voice(v),
                    vb->replace_priority_voice(v),
                    vb->replace_freshness_voice(v),
                    num_samples,
                    block_offset,
                    v);
            }
        }
    }
}

// GlobalToScoped: broadcast mono source to all voice buffers.
void apply_routing_global_to_scoped(const ResolvedRouting& routing,
                                    const ModulationSource* source,
                                    size_t num_samples,
                                    uint64_t block_offset) TANH_NONBLOCKING_FUNCTION {
    const auto& src_output = source->get_output_buffer();
    auto* vb = routing.m_target->m_voice.load(std::memory_order_acquire);
    if (vb == nullptr) { return; }
    if (is_chained_mode(routing.m_combine_mode)) {
        if (!vb->m_has_additive) { return; }
        const float depth = routing.m_depth_abs_precomputed.load(std::memory_order_relaxed);
        const float offset = routing.m_offset_abs_precomputed.load(std::memory_order_relaxed);
        vb->m_dirty = true;
        if (source->is_fully_active()) {
            for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                float* out = vb->additive_voice(v);
                for (size_t i = 0; i < num_samples; ++i) {
                    out[i] += src_output[i] * depth + offset;
                }
            }
        } else {
            for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                float* out = vb->additive_voice(v);
                for (size_t i = 0; i < num_samples; ++i) {
                    if (source->get_output_active_at(static_cast<uint32_t>(i))) {
                        out[i] += src_output[i] * depth + offset;
                    }
                }
            }
        }
    } else {
        if (!vb->m_has_replace) { return; }
        const ReplaceMap map(routing);
        if (!vb->m_has_replace_priority) {
            // One mono held state across the voices, in voice order, as the
            // per-sample path keeps it.
            const bool hold = routing.m_combine_mode == CombineMode::ReplaceHold;
            const uint8_t* src_active =
                source->is_fully_active() ? nullptr : source->get_output_active().data();
            for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                vb->m_dirty |= replace_block_single(map,
                                                    hold,
                                                    src_output.data(),
                                                    src_active,
                                                    vb->replace_voice(v),
                                                    vb->replace_active_voice(v),
                                                    num_samples,
                                                    routing.m_held_value,
                                                    routing.m_held_mono_active);
            }
        } else if (source->is_fully_active()) {
            vb->m_dirty = true;
            for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                float* out = vb->replace_voice(v);
                uint8_t* active = vb->replace_active_voice(v);
                uint32_t* prio =
                    vb->m_has_replace_priority ? vb->replace_priority_voice(v) : nullptr;
                uint64_t* fresh =
                    vb->m_has_replace_priority ? vb->replace_freshness_voice(v) : nullptr;
                for (size_t i = 0; i < num_samples; ++i) {
                    apply_replace_sample(routing,
                                         out,
                                         active,
                                         prio,
                                         fresh,
                                         i,
                                         block_offset,
                                         map(src_output[i]),
                                         true);
                }
            }
        } else {
            vb->m_dirty = true;
            for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                float* out = vb->replace_voice(v);
                uint8_t* active = vb->replace_active_voice(v);
                uint32_t* prio =
                    vb->m_has_replace_priority ? vb->replace_priority_voice(v) : nullptr;
                uint64_t* fresh =
                    vb->m_has_replace_priority ? vb->replace_freshness_voice(v) : nullptr;
                for (size_t i = 0; i < num_samples; ++i) {
                    const bool src_act = source->get_output_active_at(static_cast<uint32_t>(i));
                    apply_replace_sample(routing,
                                         out,
                                         active,
                                         prio,
                                         fresh,
                                         i,
                                         block_offset,
                                         map(src_output[i]),
                                         src_act);
                }
            }
        }
    }
}

// Apply this block's enabled flag to a routing. On an edge (or the first block
// after a rebuild), flag a change point at offset 0 of the target; on a disable
// edge also drop the held ReplaceHold state and the freshness edge detectors,
// so a re-enabled routing writes nothing until its source is active again.
void apply_routing_enabled(const ResolvedRouting& routing, bool enabled) TANH_NONBLOCKING_FUNCTION {
    // A disable since the previous block counts even if it was undone already.
    const bool disabled = routing.m_loaded_disable_count != routing.m_block_disable_count;
    const bool edge = enabled != routing.m_block_enabled || disabled;
    if (!edge && !routing.m_enabled_edge_pending) { return; }
    routing.m_block_enabled = enabled;
    routing.m_block_disable_count = routing.m_loaded_disable_count;
    routing.m_enabled_edge_pending = false;

    if (!enabled || disabled) {
        routing.m_held_mono_active = false;
        routing.m_was_active_prev = false;
        std::ranges::fill(routing.m_held_voice_active, 0);
        std::ranges::fill(routing.m_voice_was_active_prev, 0);
    }

    if (auto* mb = routing.m_target->m_mono.load(std::memory_order_acquire);
        mb != nullptr && (mb->m_has_additive || mb->m_has_replace) &&
        !mb->m_change_point_flags.empty()) {
        mb->m_change_point_flags[0] = 1;
        mb->m_dirty = true;
    }
    if (auto* vb = routing.m_target->m_voice.load(std::memory_order_acquire);
        vb != nullptr && (vb->m_has_additive || vb->m_has_replace)) {
        vb->m_dirty = true;
        for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
            const size_t base = static_cast<size_t>(v) * vb->m_block_size;
            if (base < vb->m_change_point_flags_storage.size()) {
                vb->m_change_point_flags_storage[base] = 1;
            }
        }
    }
}

// Apply a single source sample for cyclic (per-sample) processing.
void apply_modulation_sample_mono(const ResolvedRouting& routing,
                                  float src_sample,
                                  bool src_active,
                                  bool src_live,
                                  size_t i,
                                  uint64_t block_offset) TANH_NONBLOCKING_FUNCTION {
    auto* mb = routing.m_target->m_mono.load(std::memory_order_acquire);
    if (mb == nullptr) { return; }
    mb->m_dirty = true;
    if (is_chained_mode(routing.m_combine_mode)) {
        if (!mb->m_has_additive) { return; }
        if (!routing.m_chain_buffer.empty()) {
            write_chain_sample(routing, i, src_sample, src_active);
            routing.m_chain_written = true;
            return;
        }
        const float depth = routing.m_depth_abs_precomputed.load(std::memory_order_relaxed);
        const float offset = routing.m_offset_abs_precomputed.load(std::memory_order_relaxed);
        if (src_active) { mb->m_additive_buffer[i] += src_sample * depth + offset; }
    } else {
        if (!mb->m_has_replace) { return; }
        uint32_t* prio_buf = mb->m_has_replace_priority ? mb->m_replace_priority.data() : nullptr;
        uint64_t* fresh_buf = mb->m_has_replace_priority ? mb->m_replace_freshness.data() : nullptr;
        if (mb->m_has_host_share && src_live) { mb->m_replace_live[i] = 1; }
        apply_replace_sample(routing,
                             mb->m_replace_buffer.data(),
                             mb->m_replace_active.data(),
                             prio_buf,
                             fresh_buf,
                             i,
                             block_offset,
                             compute_replace_value(routing, src_sample),
                             src_active);
    }
}

}  // namespace

// ── Routing enabled flags ─────────────────────────────────────────────────────

void ModulationMatrix::snapshot_routing_enabled(const ProcessingConfig& config,
                                                size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    // A zero-sample block has no offset 0 to flag: leave edges for the next block.
    if (num_samples == 0) { return; }

    // Seqlock read of every routing's flag: a batch written by
    // set_routings_enabled() is seen completely or not at all. While a write is
    // in progress or raced the loads, the previous block's flags stay in force
    // for one more block. Wait-free: no retry.
    const auto token = m_enabled_lock.read_begin();
    if (!token) { return; }
    for (const auto& r : config.m_routings) {
        r.m_loaded_enabled = r.m_enabled.load(std::memory_order_relaxed);
        r.m_loaded_disable_count = r.m_disable_count.load(std::memory_order_relaxed);
    }
    if (!m_enabled_lock.read_valid(*token)) { return; }
    for (const auto& r : config.m_routings) { apply_routing_enabled(r, r.m_loaded_enabled); }
}

// ── Per-source bulk processing ────────────────────────────────────────────────

void ModulationMatrix::fold_chains_with_scope(const ProcessingConfig& config,
                                              size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    for (const auto& chain : config.m_chains) {
        auto* mb = chain.m_target->m_mono.load(std::memory_order_acquire);
        if (mb == nullptr || !mb->m_has_additive) {
            // Skipped, the routings' flags still go: a later block must not
            // fold what they wrote now.
            clear_chain_samples(chain, num_samples);
            continue;
        }
        mb->m_dirty = true;
        for (size_t i = 0; i < num_samples; ++i) {
            // The chain starts at 0 (no movement): an Additive routing adds to
            // it, a Multiply routing scales what the ones before it give, so a
            // Multiply with nothing active before it leaves 0. A routing
            // inactive at this sample is left out.
            float value = 0.0f;
            for (const auto* r : chain.m_routings) {
                if (!r->m_chain_written || i >= r->m_chain_buffer.size() ||
                    r->m_chain_active[i] == 0) {
                    continue;
                }
                const float c = r->m_chain_buffer[i];
                if (r->m_combine_mode == CombineMode::Multiply) {
                    value *= c;
                } else {
                    value += c;
                }
            }
            mb->m_additive_buffer[i] += value * chain.m_scale;
        }
        clear_chain_samples(chain, num_samples);
    }
}

void ModulationMatrix::process_source_bulk_with_scope(const ProcessingConfig& config,
                                                      ModulationSource* source,
                                                      size_t num_samples) {
    auto it = config.m_routings_by_source.find(source);
    if (it == config.m_routings_by_source.end()) { return; }

    const uint64_t block_offset = m_num_processed_samples;

    // Per-source state reset has already happened in process_with_scope step 1
    // (clear_per_block) and step 2 (pre_process_block may have repopulated
    // masks + CPs). Do NOT re-clear here — that would discard event-driven
    // sources' freshly drained input.

    // Source scope dictates which process variant to call:
    //   - global scope  → one mono process(num_samples)
    //   - scoped source → process_voice(v, num_samples) per voice
    // GlobalToScoped routings still use the mono buffer, so a global source
    // is processed once regardless of how many routings it feeds.
    if (source->is_global()) {
        source->process(num_samples);
    } else {
        for (uint32_t v = 0; v < source->num_voices(); ++v) {
            source->process_voice(v, num_samples);
        }
    }

    for (const auto* routing : it->second) {
        if (!routing->m_block_enabled) { continue; }
        if (routing->m_skip_during_gesture && routing->m_target->is_in_gesture()) { continue; }

        // Multi-Replace targets gate writes inline via the priority watermark
        // in apply_replace_sample / apply_replace_sample_voice — no deferred
        // post-schedule pass is needed.
        switch (routing->m_routing_mode) {
            case RoutingMode::GlobalToGlobal:
                apply_routing_global_to_global(*routing, source, num_samples, block_offset);
                break;
            case RoutingMode::ScopedToScoped:
                apply_routing_scoped_to_scoped(*routing, source, num_samples, block_offset);
                break;
            case RoutingMode::GlobalToScoped:
                apply_routing_global_to_scoped(*routing, source, num_samples, block_offset);
                break;
            case RoutingMode::ScopedToGlobal:
            case RoutingMode::CrossScope: break;  // rejected at schedule-build time
        }

        // Propagate change points to target flags. m_change_point_flags[_storage]
        // is only allocated when at least one of m_has_additive / m_has_replace
        // is set; guard so old-config routings landing on a flag-shrunken buffer
        // become a no-op instead of writing to empty storage.
        if (routing->m_routing_mode == RoutingMode::GlobalToGlobal) {
            if (auto* mb = routing->m_target->m_mono.load(std::memory_order_acquire);
                mb != nullptr && (mb->m_has_additive || mb->m_has_replace)) {
                for (const uint32_t cp : source->get_change_points()) {
                    if (cp < num_samples) {
                        mb->m_change_point_flags[cp] = 1;
                        mb->m_dirty = true;
                    }
                }
            }
        } else if (routing->m_routing_mode == RoutingMode::ScopedToScoped) {
            if (auto* vb = routing->m_target->m_voice.load(std::memory_order_acquire);
                vb != nullptr && (vb->m_has_additive || vb->m_has_replace)) {
                const uint32_t nv = std::min(source->num_voices(), vb->m_num_voices);
                for (uint32_t v = 0; v < nv; ++v) {
                    const auto& vcp = source->get_voice_change_points(v);
                    const size_t base = static_cast<size_t>(v) * vb->m_block_size;
                    for (const uint32_t cp : vcp) {
                        if (cp < num_samples) {
                            vb->m_change_point_flags_storage[base + cp] = 1;
                            vb->m_dirty = true;
                        }
                    }
                }
            }
        } else if (routing->m_routing_mode == RoutingMode::GlobalToScoped) {
            if (auto* vb = routing->m_target->m_voice.load(std::memory_order_acquire);
                vb != nullptr && (vb->m_has_additive || vb->m_has_replace)) {
                // Broadcast mono change points to all voices
                for (const uint32_t cp : source->get_change_points()) {
                    if (cp >= num_samples) { continue; }
                    vb->m_dirty = true;
                    for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                        const size_t base = static_cast<size_t>(v) * vb->m_block_size;
                        vb->m_change_point_flags_storage[base + cp] = 1;
                    }
                }
            }
        }

        apply_routing_change_points_with_scope(*routing, num_samples);
    }
}

// ── Cyclic group processing (per-sample with z⁻¹) ────────────────────────────

void ModulationMatrix::process_cyclic_with_scope(const ProcessingConfig& config,
                                                 const std::vector<ModulationSource*>& sources,
                                                 size_t num_samples) {
    const uint64_t block_offset = m_num_processed_samples;

    // Per-source state reset was done in process_with_scope step 1
    // (clear_per_block). Do NOT re-clear — same reasoning as the bulk path.

    // Per-sample processing: interleave sources, apply routings immediately
    for (size_t i = 0; i < num_samples; ++i) {
        for (auto* source : sources) {
            // Mono path — only global-scope sources
            if (source->is_global()) {
                source->process(1, i);
                const float sample = source->get_output_at(static_cast<uint32_t>(i));
                const bool active = source->is_fully_active() ||
                                    source->get_output_active_at(static_cast<uint32_t>(i)) != 0;
                const uint8_t* activity = source->output_activity();
                const bool live = activity != nullptr ? activity[i] != 0 : active;

                auto it = config.m_routings_by_source.find(source);
                if (it != config.m_routings_by_source.end()) {
                    for (const auto* routing : it->second) {
                        if (routing->m_routing_mode == RoutingMode::GlobalToGlobal) {
                            if (!routing->m_block_enabled) { continue; }
                            if (routing->m_skip_during_gesture &&
                                routing->m_target->is_in_gesture()) {
                                continue;
                            }
                            apply_modulation_sample_mono(*routing,
                                                         sample,
                                                         active,
                                                         live,
                                                         i,
                                                         block_offset);
                        }
                    }
                }
            }

            // Voice path — only scoped (non-global) sources
            if (!source->is_global()) {
                auto it = config.m_routings_by_source.find(source);
                for (uint32_t v = 0; v < source->num_voices(); ++v) {
                    source->process_voice(v, 1, i);
                    const float sample = source->voice_output(v)[i];
                    const bool active =
                        source->is_fully_active() || source->voice_output_active(v)[i] != 0;

                    if (it != config.m_routings_by_source.end()) {
                        for (const auto* routing : it->second) {
                            if (routing->m_routing_mode != RoutingMode::ScopedToScoped ||
                                !routing->m_block_enabled) {
                                continue;
                            }
                            auto* vb = routing->m_target->m_voice.load(std::memory_order_acquire);
                            if (vb == nullptr || v >= vb->m_num_voices) { continue; }
                            if (routing->m_skip_during_gesture &&
                                routing->m_target->is_in_gesture()) {
                                continue;
                            }
                            vb->m_dirty = true;
                            if (is_chained_mode(routing->m_combine_mode)) {
                                if (!vb->m_has_additive) { continue; }
                                if (active) {
                                    const float depth = routing->m_depth_abs_precomputed.load(
                                        std::memory_order_relaxed);
                                    const float offset = routing->m_offset_abs_precomputed.load(
                                        std::memory_order_relaxed);
                                    vb->additive_voice(v)[i] += sample * depth + offset;
                                }
                            } else {
                                if (!vb->m_has_replace) { continue; }
                                uint32_t* prio = vb->m_has_replace_priority
                                                     ? vb->replace_priority_voice(v)
                                                     : nullptr;
                                uint64_t* fresh = vb->m_has_replace_priority
                                                      ? vb->replace_freshness_voice(v)
                                                      : nullptr;
                                apply_replace_sample_voice(*routing,
                                                           vb->replace_voice(v),
                                                           vb->replace_active_voice(v),
                                                           prio,
                                                           fresh,
                                                           i,
                                                           block_offset,
                                                           compute_replace_value(*routing, sample),
                                                           active,
                                                           v);
                            }
                        }
                    }
                }
            }
        }
    }

    // Propagate change points from sources to target flags
    for (auto* source : sources) {
        auto it = config.m_routings_by_source.find(source);
        if (it == config.m_routings_by_source.end()) { continue; }

        for (const auto* routing : it->second) {
            if (!routing->m_block_enabled) { continue; }
            if (routing->m_skip_during_gesture && routing->m_target->is_in_gesture()) { continue; }

            if (routing->m_routing_mode == RoutingMode::GlobalToGlobal) {
                if (auto* mb = routing->m_target->m_mono.load(std::memory_order_acquire);
                    mb != nullptr && (mb->m_has_additive || mb->m_has_replace)) {
                    for (const uint32_t cp : source->get_change_points()) {
                        if (cp < num_samples) {
                            mb->m_change_point_flags[cp] = 1;
                            mb->m_dirty = true;
                        }
                    }
                }
            } else if (routing->m_routing_mode == RoutingMode::ScopedToScoped) {
                if (auto* vb = routing->m_target->m_voice.load(std::memory_order_acquire);
                    vb != nullptr && (vb->m_has_additive || vb->m_has_replace)) {
                    const uint32_t nv = std::min(source->num_voices(), vb->m_num_voices);
                    for (uint32_t v = 0; v < nv; ++v) {
                        const auto& vcp = source->get_voice_change_points(v);
                        const size_t base = static_cast<size_t>(v) * vb->m_block_size;
                        for (const uint32_t cp : vcp) {
                            if (cp < num_samples) {
                                vb->m_change_point_flags_storage[base + cp] = 1;
                                vb->m_dirty = true;
                            }
                        }
                    }
                }
            }
            apply_routing_change_points_with_scope(*routing, num_samples);
        }
    }
}

// ── Routing change point helper ───────────────────────────────────────────────

void ModulationMatrix::apply_routing_change_points_with_scope(const ResolvedRouting& routing,
                                                              size_t num_samples) {
    if (routing.m_max_decimation == 0) { return; }

    auto* mb = routing.m_target->m_mono.load(std::memory_order_acquire);
    auto* vb = routing.m_target->m_voice.load(std::memory_order_acquire);
    // Gate by allocation of the change-point flag storage — only valid when at
    // least one of additive / replace is present on the corresponding buffer.
    const bool mb_ok = mb != nullptr && (mb->m_has_additive || mb->m_has_replace);
    const bool vb_ok = vb != nullptr && (vb->m_has_additive || vb->m_has_replace);
    if (!mb_ok && !vb_ok) { return; }
    if (mb_ok) { mb->m_dirty = true; }
    if (vb_ok) { vb->m_dirty = true; }
    for (size_t i = 0; i < num_samples; ++i) {
        if (routing.m_samples_until_update == 0) {
            if (mb_ok) { mb->m_change_point_flags[i] = 1; }
            if (vb_ok) {
                for (uint32_t v = 0; v < vb->m_num_voices; ++v) {
                    const size_t base = static_cast<size_t>(v) * vb->m_block_size;
                    vb->m_change_point_flags_storage[base + i] = 1;
                }
            }
            routing.m_samples_until_update = routing.m_max_decimation;
        }
        --routing.m_samples_until_update;
    }
}

// ── Host hand-over ──────────────────────────────────────────────────────────

namespace {

// A time in [0, HostShareTimes::k_max_ms]; NaN gives @p fallback.
float sanitize_host_share_ms(float ms, float fallback) {
    if (std::isnan(ms)) { return fallback; }
    return std::clamp(ms, 0.0f, HostShareTimes::k_max_ms);
}

}  // namespace

void ModulationMatrix::set_host_share_times(const HostShareTimes& times) {
    m_host_share_take_ms.store(sanitize_host_share_ms(times.m_take_ms, HostShareTimes::k_take_ms),
                               std::memory_order_relaxed);
    m_host_share_return_ms.store(
        sanitize_host_share_ms(times.m_return_ms, HostShareTimes::k_return_ms),
        std::memory_order_relaxed);
    m_host_share_hold_ms.store(sanitize_host_share_ms(times.m_hold_ms, HostShareTimes::k_hold_ms),
                               std::memory_order_relaxed);
}

HostShareTimes ModulationMatrix::host_share_times() const {
    return {.m_take_ms = m_host_share_take_ms.load(std::memory_order_relaxed),
            .m_return_ms = m_host_share_return_ms.load(std::memory_order_relaxed),
            .m_hold_ms = m_host_share_hold_ms.load(std::memory_order_relaxed)};
}

namespace {

// Per-block hand-over constants, from HostShareTimes and the sample rate.
struct HostShareStep {
    float m_take_step = 1.0f;    // weight increment per sample toward the modulation
    float m_return_step = 1.0f;  // weight decrement per sample toward the host
    uint64_t m_hold_samples = 0;
};

float ramp_step(float ms, double sample_rate) TANH_NONBLOCKING_FUNCTION {
    const double samples = std::max(0.0, static_cast<double>(ms)) * sample_rate / 1000.0;
    return samples < 1.0 ? 1.0f : static_cast<float>(1.0 / samples);
}

// One target's hand-over for one block. Both writers' activity is evaluated
// per sample:
//   host       = a stamp change or a gesture seen at block start keeps it
//                active for the block plus the hold;
//   modulation = live: a Replace routing's source active at that sample
//                (m_replace_live); present: anything written (live or held).
// The last writer to become active owns the target (the modulation on a tie);
// when the owner stops, the other takes over if it is active, else the owner
// keeps it. A modulation owner with nothing written (plain Replace inactive,
// routing disabled, hold dropped) hands back to the host. The weight ramps
// linearly toward the owner and the heard value is
//   base + w * (modulation - base),
// with the base loaded once per block. At w == 0 the Replace mask is cleared, so
// SmartHandle reads the live base value.
void apply_host_share(ResolvedTarget& target,
                      size_t num_samples,
                      const HostShareStep& step) TANH_NONBLOCKING_FUNCTION {
    auto* mb = target.m_mono.load(std::memory_order_acquire);
    // Flag-gate (see apply_routing_global_to_global): an old config may still
    // list a target whose new buffer is no longer shared.
    if (mb == nullptr || !mb->m_has_host_share || num_samples == 0) { return; }
    mb->m_dirty = true;

    HostShareState& s = target.m_host_share;
    if (s.m_reset_pending.exchange(false, std::memory_order_acquire)) { s.reset(); }

    bool host_changed = false;
    if (target.m_host_change_stamp != nullptr) {
        // Acquire: pairs with the backend's release bump after its value store.
        const uint64_t stamp = target.m_host_change_stamp->load(std::memory_order_acquire);
        if (s.m_has_stamp && stamp != s.m_last_stamp) { host_changed = true; }
        s.m_last_stamp = stamp;
        s.m_has_stamp = true;
    }
    if (host_changed || target.is_in_gesture()) {
        s.m_host_active_remaining = num_samples + step.m_hold_samples;
    }

    const float base = target.read_base_as_float();
    float* replace = mb->m_replace_buffer.data();
    uint8_t* active = mb->m_replace_active.data();
    const uint8_t* live = mb->m_replace_live.data();
    uint8_t* change_points = mb->m_change_point_flags.data();

    for (size_t i = 0; i < num_samples; ++i) {
        const bool host = s.m_host_active_remaining > 0;
        if (host) { --s.m_host_active_remaining; }
        const bool modulation = live[i] != 0;
        const bool present = active[i] != 0;
        if (present) { s.m_modulation_value = replace[i]; }

        const bool host_rise = host && !s.m_host_was_active;
        const bool modulation_rise = modulation && !s.m_modulation_was_live;
        s.m_host_was_active = host;
        s.m_modulation_was_live = modulation;

        // The later rise wins (the modulation on a tie); an owner that stops
        // hands over to the other if that one is active.
        const bool owner_is_host = s.m_owner == HostShareOwner::Host;
        if (modulation_rise || (owner_is_host && !host && modulation)) {
            s.m_owner = HostShareOwner::Modulation;
        } else if (host_rise || (!owner_is_host && !modulation && host)) {
            s.m_owner = HostShareOwner::Host;
        }
        if (s.m_owner == HostShareOwner::Modulation && !present) {
            s.m_owner = HostShareOwner::Host;
        }

        // Snapped to the end within half a step, so the ramp ends after
        // exactly the ramp's samples despite float accumulation.
        const float previous = s.m_weight;
        const bool to_modulation = s.m_owner == HostShareOwner::Modulation;
        float w = to_modulation ? previous + step.m_take_step : previous - step.m_return_step;
        if (to_modulation && w >= 1.0f - (0.5f * step.m_take_step)) { w = 1.0f; }
        if (!to_modulation && w <= 0.5f * step.m_return_step) { w = 0.0f; }
        s.m_weight = w;

        // Change points where the ramp starts and ends and every
        // k_change_point_interval samples in between.
        if (w != previous) {
            const bool edge = previous == 0.0f || previous == 1.0f || w == 0.0f || w == 1.0f;
            if (edge || s.m_change_point_countdown == 0) {
                change_points[i] = 1;
                s.m_change_point_countdown = HostShareTimes::k_change_point_interval;
            }
            --s.m_change_point_countdown;
        }

        if (w <= 0.0f) {
            active[i] = 0;
        } else {
            replace[i] =
                w >= 1.0f ? s.m_modulation_value : base + (w * (s.m_modulation_value - base));
            active[i] = 1;
        }
    }
}

}  // namespace

void ModulationMatrix::apply_host_share_with_scope(const ProcessingConfig& config,
                                                   size_t num_samples) TANH_NONBLOCKING_FUNCTION {
    if (config.m_host_share_targets.empty()) { return; }
    const HostShareStep step{
        .m_take_step =
            ramp_step(m_host_share_take_ms.load(std::memory_order_relaxed), m_sample_rate),
        .m_return_step =
            ramp_step(m_host_share_return_ms.load(std::memory_order_relaxed), m_sample_rate),
        .m_hold_samples = static_cast<uint64_t>(
            std::max(0.0,
                     static_cast<double>(m_host_share_hold_ms.load(std::memory_order_relaxed))) *
            m_sample_rate / 1000.0)};
    for (auto* target : config.m_host_share_targets) {
        apply_host_share(*target, num_samples, step);
    }
}

// ── Serialization ───────────────────────────────────────────────────────────

namespace {

const char* depth_mode_to_string(DepthMode mode) {
    switch (mode) {
        case DepthMode::Absolute: return "absolute";
        case DepthMode::Normalized: return "normalized";
    }
    return "normalized";
}

DepthMode depth_mode_from_string(const std::string& str) {
    if (str == "absolute") { return DepthMode::Absolute; }
    return DepthMode::Normalized;
}

const char* combine_mode_to_string(CombineMode mode) {
    switch (mode) {
        case CombineMode::Additive: return "additive";
        case CombineMode::Replace: return "replace";
        case CombineMode::ReplaceHold: return "replace_hold";
        case CombineMode::Multiply: return "multiply";
    }
    return "additive";
}

CombineMode combine_mode_from_string(const std::string& str) {
    if (str == "replace") { return CombineMode::Replace; }
    if (str == "replace_hold") { return CombineMode::ReplaceHold; }
    if (str == "multiply") { return CombineMode::Multiply; }
    return CombineMode::Additive;
}

}  // namespace

nlohmann::json  // NOLINT(misc-include-cleaner)
    ModulationMatrix::to_json(bool include_state) {
    std::scoped_lock const lock(m_writer_mutex);

    nlohmann::json routings_array = nlohmann::json::array();
    for (const auto& r : m_user_routings) {
        nlohmann::json obj;
        obj["id"] = r.m_id;
        obj["source_id"] = r.m_source_id;
        obj["target_id"] = r.m_target_id;
        obj["depth"] = r.m_depth;
        obj["depth_mode"] = depth_mode_to_string(r.m_depth_mode);
        obj["combine_mode"] = combine_mode_to_string(r.m_combine_mode);
        obj["max_decimation"] = r.m_max_decimation;
        if (r.m_has_replace_range) {
            obj["replace_range_min"] = r.m_replace_range_min;
            obj["replace_range_max"] = r.m_replace_range_max;
            if (r.m_replace_range_normalized) { obj["replace_range_normalized"] = true; }
        }
        if (r.m_skip_during_gesture) { obj["skip_during_gesture"] = true; }
        if (r.m_share_with_host) { obj["share_with_host"] = true; }
        if (!r.m_enabled) { obj["enabled"] = false; }
        // Only when set, so older presets and readers see what they did.
        if (r.m_offset != 0.0f) { obj["offset"] = r.m_offset; }
        if (r.m_chain_position != 0) { obj["chain_position"] = r.m_chain_position; }
        if (r.m_replace_priority != 0) { obj["replace_priority"] = r.m_replace_priority; }
        if (r.m_replace_hold_priority.has_value()) {
            obj["replace_hold_priority"] = *r.m_replace_hold_priority;
        }
        routings_array.push_back(std::move(obj));
    }

    if (!include_state) { return routings_array; }

    nlohmann::json root;
#if defined(TANH_STATE_ENABLED)
    if (m_state != nullptr) { root["parameters"] = m_state->to_json(); }
#endif
    root["modulation_routings"] = std::move(routings_array);
    return root;
}

void ModulationMatrix::from_json(const nlohmann::json& json) {
    // Parameters first and without the writer mutex: State::from_json() runs the State's
    // listeners, which may call back into the matrix, and when it throws the routings are
    // still the old ones.
#if defined(TANH_STATE_ENABLED)
    if (m_state != nullptr && json.contains("parameters") && json["parameters"].is_array()) {
        m_state->from_json(json["parameters"]);
    }
#endif

    std::scoped_lock const lock(m_writer_mutex);

    // Helper: parse a single routing JSON object into a ModulationRouting.
    auto parse_routing = [](const nlohmann::json& obj) -> ModulationRouting {
        ModulationRouting r;
        r.m_id = obj.value("id", k_invalid_routing_id);
        r.m_source_id = obj.value("source_id", "");
        r.m_target_id = obj.value("target_id", "");
        r.m_depth = obj.value("depth", 1.0f);
        r.m_depth_mode = depth_mode_from_string(obj.value("depth_mode", "normalized"));
        r.m_combine_mode = combine_mode_from_string(obj.value("combine_mode", "additive"));
        r.m_max_decimation = obj.value("max_decimation", uint32_t{0});
        r.m_skip_during_gesture = obj.value("skip_during_gesture", false);
        r.m_share_with_host = obj.value("share_with_host", false);
        r.m_enabled = obj.value("enabled", true);
        r.m_offset = obj.value("offset", 0.0f);
        r.m_chain_position = obj.value("chain_position", int32_t{0});
        r.m_replace_priority = obj.value("replace_priority", uint32_t{0});
        if (obj.contains("replace_hold_priority")) {
            r.m_replace_hold_priority = obj["replace_hold_priority"].get<uint32_t>();
        }
        if (obj.contains("replace_range_min") && obj.contains("replace_range_max")) {
            r.m_replace_range_min = obj.value("replace_range_min", 0.0f);
            r.m_replace_range_max = obj.value("replace_range_max", 1.0f);
            r.m_has_replace_range = true;
            r.m_replace_range_normalized = obj.value("replace_range_normalized", false);
        }
        return r;
    };

    // Helper: after loading routings, assign IDs to any that are missing and
    // advance m_next_routing_id past the highest loaded ID.
    auto finalize_ids = [this]() {
        uint32_t max_id = 0;
        for (const auto& r : m_user_routings) {
            if (r.m_id != k_invalid_routing_id && r.m_id > max_id) { max_id = r.m_id; }
        }
        m_next_routing_id = max_id + 1;
        // Assign IDs to routings that didn't have one in the JSON.
        for (auto& r : m_user_routings) {
            if (r.m_id == k_invalid_routing_id) { r.m_id = m_next_routing_id++; }
        }
    };

    // Helper: resolve every loaded routing's target, as add_routing() does, so
    // the routings work (and update_routing_replace_range_normalized() finds
    // their range) without a get_smart_handle() first. Unresolvable ones stay
    // stored and are skipped by the rebuild.
    auto resolve_targets = [this]() {
        for (const auto& r : m_user_routings) {
            (void)resolve_routing_target_with_lock(r.m_target_id);
        }
    };

    // Restore routings
    if (json.contains("modulation_routings") && json["modulation_routings"].is_array()) {
        m_user_routings.clear();
        for (const auto& obj : json["modulation_routings"]) {
            m_user_routings.push_back(parse_routing(obj));
        }
        finalize_ids();
        resolve_targets();
        rebuild_schedule_with_lock();
    } else if (json.is_array()) {
        // Bare routings array (from to_json(false))
        m_user_routings.clear();
        for (const auto& obj : json) { m_user_routings.push_back(parse_routing(obj)); }
        finalize_ids();
        resolve_targets();
        rebuild_schedule_with_lock();
    }
}
