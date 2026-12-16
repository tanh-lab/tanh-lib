#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/core/threading/RCU.h>
#include <tanh/core/threading/SeqLock.h>
#include <tanh/dsp/transport/TransportInfo.h>
#include <tanh/modulation/BlockProcessor.h>
#include <tanh/modulation/ModulationRouting.h>
#include <tanh/modulation/ModulationSource.h>
#include <tanh/modulation/ParameterBackend.h>
#include <tanh/modulation/ResolvedRouting.h>
#include <tanh/modulation/ResolvedTarget.h>
#include <tanh/modulation/SmartHandle.h>
#include <tanh/parameters/ModulationScope.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <variant>
#include <vector>

namespace thl::inline THL_ABI_NAMESPACE {
class State;
}

namespace thl::inline THL_ABI_NAMESPACE::modulation {

// Schedule step types for the processing schedule built by Tarjan SCC.
struct BulkStep {
    ModulationSource* m_source;
};

struct CyclicStep {
    std::vector<ModulationSource*> m_sources;
};

using ScheduleStep = std::variant<BulkStep, CyclicStep>;

/// One entry of ModulationMatrix::set_routings_enabled().
struct RoutingEnabled {
    uint32_t m_routing_id = k_invalid_routing_id;
    bool m_enabled = true;
};

/// A target whose routings form a chain (it has a Multiply routing): its
/// Additive and Multiply routings in chain order, folded after the schedule.
/// m_routings point into the m_routings of the ProcessingConfig that holds it.
struct ChainTarget {
    ResolvedTarget* m_target = nullptr;
    std::vector<const ResolvedRouting*> m_routings;
    // Normalised modulation -> the target's additive buffer: the range's span,
    // or 1 for a target whose buffer is normalised.
    float m_scale = 1.0f;
};

// All state read by the RT thread — bundled into a single RCU instance for
// atomic publication. Pointers in routings_by_source and in the chains
// reference elements in the routings vector of the same ProcessingConfig
// instance; they stay valid for the duration of an RCU read section.
struct ProcessingConfig {
    std::vector<ResolvedRouting> m_routings;
    std::vector<ChainTarget> m_chains;
    std::vector<ScheduleStep> m_schedule;
    std::unordered_map<ModulationSource*, std::vector<const ResolvedRouting*>> m_routings_by_source;
    std::vector<ResolvedTarget*> m_active_targets;

    // Targets shared with the host (ModulationRouting::m_share_with_host): the
    // hand-over pass runs over these after the schedule.
    std::vector<ResolvedTarget*> m_host_share_targets;

    // Every registered source — populated in rebuild_schedule_with_lock(). Used
    // by process() to run the pre_process_block() drain pass exactly once per
    // source per block, before any ScheduleStep. Contains every source added
    // via add_source(), including sources with no routings.
    std::vector<ModulationSource*> m_all_sources;

    // Every registered block processor, in registration order. process() runs
    // them once per block, after clear_per_block() and before the drain pass.
    std::vector<BlockProcessor*> m_block_processors;

    // Built after prepare(): before it, sources have no buffers and
    // process_with_scope() does nothing.
    bool m_prepared = false;
};

class TANH_API ModulationMatrix {
public:
    /// Read parameters through a host-provided backend. The backend, and every
    /// atomic its bindings point at, must outlive the matrix. to_json() and
    /// from_json() then only handle routings.
    explicit ModulationMatrix(ParameterBackend& backend);

#if defined(TANH_STATE_ENABLED)
    /// Read parameters from a thl::State through an internally owned
    /// StateParameterBackend. to_json() and from_json() include the State's
    /// parameters. Only declared when tanh is built with the State component.
    explicit ModulationMatrix(thl::State& state);
#endif

    ~ModulationMatrix();

    ModulationMatrix(const ModulationMatrix&) = delete;
    ModulationMatrix& operator=(const ModulationMatrix&) = delete;

#if defined(TANH_STATE_ENABLED)
    /// The State this matrix was built from, for non-RT writes that don't go
    /// through the matrix (string parameters, presets). Throws
    /// std::logic_error if the matrix was built from a ParameterBackend.
    thl::State& state();
    const thl::State& state() const;
#endif

    // Allocate internal buffers sized to samples_per_block and rebuild the
    // schedule. Every target's VoiceBuffers / MonoBuffers is freshly allocated
    // and atomically published — old buffers are retired past a synchronize()
    // barrier so in-flight audio blocks always see either the old or the new
    // buffer in full, never a torn mid-resize state.
    //
    // Threading contract: call with audio stopped (stop the driver, or call it
    // from the driver's own reconfiguration callback, like a host's
    // prepareToPlay). prepare() re-prepares every source and block processor
    // and resets the sample counter, all audio-thread state. Routing and
    // source changes stay safe while audio runs.
    void prepare(double sample_rate, size_t samples_per_block);

    using ConfigRCU = thl::RCU<ProcessingConfig>;
    using ReadScope = typename ConfigRCU::ReadScope;

    // Open an RCU read section covering the full audio block. Callers that
    // need to reach into ResolvedTarget buffers outside of ModulationMatrix
    // (e.g. DSP processors reading SmartHandle state) must hold a ReadScope
    // for the duration of those reads — the scope prevents the writer from
    // reclaiming retired VoiceBuffers / MonoBuffers while the audio thread
    // still references them.
    //
    // Register the calling thread as an RCU reader. Call once from every
    // thread that will open read scopes (e.g. the audio thread, during setup)
    // so the reader node is allocated outside the real-time path. The
    // constructing thread is registered automatically.
    void ensure_thread_registered() const { m_config.register_reader_thread(); }

    // Usage on the audio thread:
    //   matrix.ensure_thread_registered();  // once, during setup
    //   auto scope = matrix.read_scope();
    //   matrix.process_with_scope(scope.data(), num_samples);
    //   processor_manager.process(buffer);  // SmartHandle reads safe here
    //   // scope dtor releases the read section
    [[nodiscard]] ReadScope read_scope() const TANH_NONBLOCKING_FUNCTION {
        return m_config.read_scope();
    }

    /// Read section for the audio path on the matrix's own reader slot, which
    /// process() uses too. Needs no per-thread registration, so it is real-time
    /// safe on whatever thread the host renders on. The audio path must not run
    /// on two threads at the same time.
    [[nodiscard]] ReadScope audio_read_scope() const TANH_NONBLOCKING_FUNCTION {
        return m_config.read_scope(m_audio_reader);
    }

    /// Process all sources and fill modulation buffers for all targets.
    /// num_samples must not exceed the samples_per_block given to prepare(), the
    /// host's announced maximum (the length of every buffer). Does nothing
    /// before prepare().
    /// Convenience wrapper that opens a read scope internally — use when the
    /// caller doesn't need to extend the scope across downstream DSP work.
    ///
    /// @p transport is the block's musical time for the block processors
    /// (BlockContext::m_transport): pass the clock's block (or the chunk of it,
    /// TransportInfo::sub_block()) when a processor follows the transport.
    void process(size_t num_samples, const dsp::transport::TransportInfo* transport = nullptr)
        TANH_NONBLOCKING_FUNCTION;

    /// Process variant assuming the caller already holds an open ReadScope.
    /// The config reference must come from that scope's data(); @p transport as
    /// for process().
    void process_with_scope(const ProcessingConfig& config,
                            size_t num_samples,
                            const dsp::transport::TransportInfo* transport = nullptr)
        TANH_NONBLOCKING_FUNCTION;

    // Total number of samples passed through process_with_scope() since the
    // last prepare(). Monotonically increasing within a prepare()-bounded
    // session; reset to 0 by prepare(); unaffected by schedule rebuilds. The
    // matrix uses this internally as the freshness timestamp source for the
    // multi-Replace tie-break, so callers can use the same value to
    // correlate external events with the matrix's notion of "now."
    [[nodiscard]] uint64_t get_num_processed_samples() const TANH_NONBLOCKING_FUNCTION {
        return m_num_processed_samples;
    }

    // ── Scope registry ───────────────────────────────────────────────────
    // Register (or look up) a named polyphony scope. Returns a ModulationScope
    // handle whose m_name points into stable storage owned by this matrix.
    //
    // Idempotent on name: a second call with the same name returns the same
    // handle. If voice_count differs from the stored value, the count is
    // updated, the schedule is rebuilt (affected VoiceBuffers re-allocated),
    // and a warning is logged.
    //
    // k_global_scope is pre-registered at construction with
    // voice_count == 1 and the reserved name "global" (k_global_scope_name).
    // Registering that name is rejected with a warning and returns the
    // pre-registered global handle.
    ModulationScope register_scope(std::string_view name, uint32_t voice_count);

    // Look up an already-registered scope by name. "global" is the canonical
    // human-readable alias for k_global_scope. An empty name, or
    // any other unregistered name, returns std::nullopt — JSON deserialization
    // must handle a missing "modulationScope" key by defaulting to
    // k_global_scope itself, not by asking find_scope("").
    [[nodiscard]] std::optional<ModulationScope> find_scope(std::string_view name) const;

    // Voice count for a registered scope. Returns 1 for
    // k_global_scope, 0 if the handle is not registered on this
    // matrix.
    [[nodiscard]] uint32_t voice_count(ModulationScope scope) const;

    // Name lookup — returns the stored name for a registered scope;
    // k_global_scope_name ("global") for the global handle; an
    // empty string_view for handles not registered on this matrix.
    [[nodiscard]] std::string_view scope_name(ModulationScope scope) const;

    // Runtime voice-count update for a registered scope. Triggers a schedule
    // rebuild so affected VoiceBuffers are re-sized. No-op if scope is
    // k_global_scope or not registered.
    void set_voice_count(ModulationScope scope, uint32_t voice_count);

    /// Block processors: run once per block before any source (BlockProcessor.h).
    /// add_block_processor() prepares @p processor if prepare() was called.
    /// Both rebuild the schedule, like add_source() and remove_source(), which
    /// drops active ReplaceHold holds; remove_block_processor() blocks until the
    /// audio thread no longer uses it.
    /// The processor must stay alive while registered.
    void add_block_processor(BlockProcessor& processor);
    void remove_block_processor(BlockProcessor& processor);

    // Source management
    void add_source(const std::string_view id, ModulationSource* source);

    // Remove source and block until all RT readers have finished with the old
    // config. After this returns the caller may safely delete the source.
    void remove_source(const std::string_view id);

    // Get a SmartHandle for a backend parameter. Lazily creates a ResolvedTarget
    // the first time a parameter key is requested. The returned SmartHandle
    // holds a stable pointer into the target map — no registration needed.
    // The backend is asked every time: a binding that moved (State::clear()
    // and the key created again) rebinds the target, keeping its first
    // definition. Stop audio for that and resolve every key again before it
    // restarts: until then targets point at the freed atomics. Handles from
    // before the move are invalid, like the State's own.
    //
    // T must match the parameter's native type (the ParameterBinding::m_base
    // alternative: float, double, int, bool).
    //
    // Same error contract for every backend, checked in this order:
    // - thl::ParameterNotFoundException if the backend doesn't know the key
    //   (ParameterBackend::throw_not_found(); a State-backed matrix throws
    //   State's subclasses, e.g. thl::StateGroupNotFoundException for a
    //   missing group);
    // - thl::ParameterTypeMismatchException if T doesn't match the type of
    //   the bound base atomic;
    // - std::invalid_argument if the parameter has modulation disabled.
    template <typename T>
    SmartHandle<T> get_smart_handle(std::string_view param_key);

    // Routing management
    // Returns a unique routing ID, or k_invalid_routing_id (0) if rejected.
    // Rejects duplicate (source, target) pairs and duplicate Replace on the same target.
    uint32_t add_routing(const ModulationRouting& routing);
    void remove_routing(std::string_view source_id, std::string_view target_id);
    void remove_routing(uint32_t routing_id);

    /// Remove every routing `remove` returns true for, then add `additions`,
    /// as one change: one schedule rebuild, so every audio block sees either
    /// the old set or the new one, and the caller waits for the audio thread
    /// once instead of once per routing. Each addition is checked like
    /// add_routing() against the set left after the removals (and the
    /// additions before it). Returns one id per addition, in order:
    /// k_invalid_routing_id where it was rejected. Not real-time safe.
    std::vector<uint32_t> replace_routings(
        const std::function<bool(const ModulationRouting&)>& remove,
        std::span<const ModulationRouting> additions);

    // Update routing depth without schedule rebuild. Thread-safe.
    // Returns false if the routing was not found.
    bool update_routing_depth(std::string_view source_id,
                              std::string_view target_id,
                              float new_depth);
    bool update_routing_depth(uint32_t routing_id, float new_depth);

    // Update a routing's offset (ModulationRouting::m_offset) without a
    // schedule rebuild. Thread-safe. Returns false if the routing was not found.
    bool update_routing_offset(std::string_view source_id,
                               std::string_view target_id,
                               float new_offset);
    bool update_routing_offset(uint32_t routing_id, float new_offset);

    // Set replace range on a routing without schedule rebuild. Thread-safe.
    // Maps source [0,1] to [range_min, range_max] in the routing's units: plain
    // parameter units, or normalized ones for a routing with
    // m_replace_range_normalized.
    // Only meaningful for Replace/ReplaceHold combine modes.
    // Returns false if the routing was not found.
    bool update_routing_replace_range(std::string_view source_id,
                                      std::string_view target_id,
                                      float range_min,
                                      float range_max);
    bool update_routing_replace_range(uint32_t routing_id, float range_min, float range_max);

    // Normalized-[0,1] variant: converts the endpoints to plain units with the
    // target parameter's Range (cached when the routing was added); a routing
    // with m_replace_range_normalized keeps them as they are.
    // Callers that already work in normalized coordinates can avoid a
    // separate lookup.
    // Returns false if the routing was not found.
    bool update_routing_replace_range_normalized(std::string_view source_id,
                                                 std::string_view target_id,
                                                 float norm_min,
                                                 float norm_max);

    // Clear replace range (revert to src * depth_precomputed behavior). Thread-safe.
    // Returns false if the routing was not found.
    bool clear_routing_replace_range(std::string_view source_id, std::string_view target_id);
    bool clear_routing_replace_range(uint32_t routing_id);

    /// Enable or disable a routing without a schedule rebuild (non-RT; the
    /// audio thread picks the flag up at the next block). A disabled routing
    /// writes nothing to its target, including Replace and ReplaceHold, and
    /// drops its held value. Both edges flag a change point at offset 0.
    /// Returns false if the routing was not found.
    bool set_routing_enabled(uint32_t routing_id, bool enabled);
    bool set_routing_enabled(std::string_view source_id, std::string_view target_id, bool enabled);

    /// Times of the host hand-over of every target shared with the host
    /// (ModulationRouting::m_share_with_host). Any thread; the audio thread
    /// picks them up at the next block. Defaults: HostShareTimes. Each time is
    /// clamped to [0, HostShareTimes::k_max_ms]; NaN gives its default.
    void set_host_share_times(const HostShareTimes& times);
    [[nodiscard]] HostShareTimes host_share_times() const;

    /// Apply several enable flags as one batch: every audio block sees either
    /// none or all of them, so switching between two sets of routings never
    /// gives a block in which neither or both write. The audio thread never
    /// waits. Unknown ids are skipped. Returns the number of routings found.
    size_t set_routings_enabled(std::span<const RoutingEnabled> changes);

    // Access the resolved target for reading modulation data.
    const ResolvedTarget* get_target(const std::string_view id) const;
    ResolvedTarget* get_target(const std::string_view id);

    // Returns a snapshot of the processing schedule (thread-safe).
    std::vector<ScheduleStep> get_schedule() const;

    // Rebuild the processing schedule. Thread-safe (acquires writer mutex).
    void rebuild_schedule();

    // ── Serialization ───────────────────────────────────────────────────
    // Serialize modulation routings (and optionally State parameters) to JSON.
    // include_state=true wraps both under {"parameters":..., "modulation_routings":...}
    // ("parameters" is omitted when the matrix has no State).
    // include_state=false returns just the routings array.
    nlohmann::json to_json(bool include_state = true);

    // Deserialize from JSON. Forwards "parameters" to State::from_json() if
    // present and the matrix has a State (ignored otherwise): first, so when
    // that throws (a key that is no parameter, a value that does not fit)
    // nothing has changed, and outside the writer mutex, so the State's
    // listeners may call the matrix. Then reads "modulation_routings" if
    // present, replaces all user routings, and rebuilds the schedule.
    void from_json(const nlohmann::json& json);

private:
    // Constructor setup shared by both constructors.
    void register_global_scope_and_reader();

    // Internal rebuild — must be called with m_writer_mutex held.
    void rebuild_schedule_with_lock();

    // Ensure a target exists for id, created from the backend's binding for
    // it, or rebound to it if the binding's atomics moved. Returns a stable
    // reference. Must be called with m_writer_mutex held.
    ResolvedTarget& ensure_target_with_lock(std::string_view id, const ParameterBinding& binding);

    // Resolve a routing's target through the backend: false if the key is
    // unknown, not modulatable or has no base atomic. m_writer_mutex held.
    bool resolve_routing_target_with_lock(std::string_view id);

    // Routing lookup helpers — must be called with m_writer_mutex held.
    // add_routing() without the rebuild: the checks, then the append.
    uint32_t add_routing_no_rebuild_with_lock(const ModulationRouting& routing);
    ModulationRouting* find_user_routing_with_lock(std::string_view source_id,
                                                   std::string_view target_id);
    ModulationRouting* find_user_routing_with_lock(uint32_t routing_id);

    // Compute the precomputed depth value for a routing given its target.
    static float compute_depth_precomputed(const ModulationRouting& routing,
                                           const ResolvedTarget& target);
    // A depth-like value (depth, offset) in the routing's depth mode -> the
    // units of the target's additive or replace buffer.
    static float compute_precomputed(const ModulationRouting& routing,
                                     const ResolvedTarget& target,
                                     float value);

    // Routing update helpers — must be called with m_writer_mutex held.
    bool update_routing_depth_with_lock(ModulationRouting& user_routing, float new_depth);
    bool update_routing_offset_with_lock(ModulationRouting& user_routing, float new_offset);
    // The chain targets' fold, after the schedule (ModulationRouting::m_chain_position).
    void fold_chains_with_scope(const ProcessingConfig& config,
                                size_t num_samples) TANH_NONBLOCKING_FUNCTION;
    bool update_routing_replace_range_with_lock(ModulationRouting& user_routing,
                                                float range_min,
                                                float range_max);
    bool clear_routing_replace_range_with_lock(ModulationRouting& user_routing);
    size_t set_routings_enabled_with_lock(std::span<const RoutingEnabled> changes);
    static void store_routing_enabled_with_lock(const ProcessingConfig& config,
                                                uint32_t routing_id,
                                                bool enabled);
    // Audio thread: load every routing's enabled flag for this block.
    void snapshot_routing_enabled(const ProcessingConfig& config,
                                  size_t num_samples) TANH_NONBLOCKING_FUNCTION;

    // Process helpers — called from within RCU read section.
    void process_source_bulk_with_scope(const ProcessingConfig& config,
                                        ModulationSource* source,
                                        size_t num_samples);
    void process_cyclic_with_scope(const ProcessingConfig& config,
                                   const std::vector<ModulationSource*>& sources,
                                   size_t num_samples);

    void apply_routing_change_points_with_scope(const ResolvedRouting& routing, size_t num_samples);

    // Host hand-over pass over config.m_host_share_targets, after the schedule.
    void apply_host_share_with_scope(const ProcessingConfig& config,
                                     size_t num_samples) TANH_NONBLOCKING_FUNCTION;

    // Tarjan SCC helper
    void build_schedule_from_graph(
        const std::vector<std::string>& source_ids,
        const std::unordered_map<std::string, std::vector<std::string>>& adj,
        const std::unordered_map<std::string, bool>& has_self_edge,
        std::vector<ScheduleStep>& out_schedule);

    // The State constructor's backend. Declared before m_backend so it is
    // initialised first.
    std::unique_ptr<ParameterBackend> m_owned_backend;
    ParameterBackend& m_backend;

    // Non-null only for a matrix built from a thl::State.
    thl::State* m_state = nullptr;

    double m_sample_rate = 48000.0;
    size_t m_samples_per_block = 512;
    bool m_prepared = false;  // prepare() was called

    // Monotonic count of samples processed since the last prepare(). Read
    // and advanced from the RT thread inside process_with_scope; reset to 0
    // by prepare(). Doubles as the timestamp source for the multi-Replace
    // freshness tie-break. Survives schedule rebuilds — the user-visible
    // "samples since prepare" value is not invalidated by routing changes.
    uint64_t m_num_processed_samples = 0;

    // HostShareTimes, written by set_host_share_times() (any thread), loaded
    // once per block by the hand-over pass.
    std::atomic<float> m_host_share_take_ms{HostShareTimes::k_take_ms};
    std::atomic<float> m_host_share_return_ms{HostShareTimes::k_return_ms};
    std::atomic<float> m_host_share_hold_ms{HostShareTimes::k_hold_ms};

    // Writer mutex — serializes all non-RT methods
    std::mutex m_writer_mutex;

    // Seqlock over the routings' enabled flags (set_routings_enabled() batches).
    // Written under m_writer_mutex.
    thl::SeqLock m_enabled_lock;

    // Registered sources (not owned) — protected by m_writer_mutex
    std::map<std::string, ModulationSource*, std::less<>> m_sources;

    // Registered block processors (not owned), in registration order — protected
    // by m_writer_mutex.
    std::vector<BlockProcessor*> m_block_processors;

    // Registered targets (owned) — protected by m_writer_mutex.
    // Pointer stability guaranteed by std::unordered_map.
    std::map<std::string, ResolvedTarget, std::less<>> m_targets;

    // User-facing routings — protected by m_writer_mutex
    std::vector<ModulationRouting> m_user_routings;

    // Monotonically increasing routing ID counter — protected by m_writer_mutex.
    // Starts at 1; 0 is k_invalid_routing_id.
    uint32_t m_next_routing_id = 1;

    // Multiply routings already warned about acting as Additive (a polyphonic
    // target): each warns once, not on every rebuild. Message thread, under the lock.
    std::unordered_set<uint32_t> m_warned_poly_multiply;

    // RT-safe processing config — RCU-protected for lock-free RT reads
    thl::RCU<ProcessingConfig> m_config;

    // Reader slot of the audio path (audio_read_scope(), process()); owned by m_config.
    ConfigRCU::Reader m_audio_reader = m_config.add_reader();

    // Scope registry. Entries in m_scope_names own the name strings; the
    // c_str() pointers from these std::string nodes are stored on
    // ModulationScope handles and in m_scopes below. std::list guarantees
    // node stability so the stored c_str() stays valid for the matrix's
    // lifetime (or until deletion — scope deletion is not supported).
    struct ScopeEntry {
        const char* m_name;  // Points at m_scope_names node's c_str()
        uint32_t m_voice_count;
    };
    std::list<std::string> m_scope_names;
    std::vector<ScopeEntry> m_scopes;  // Indexed by ModulationScope::m_id

    // Resolve a parameter's declared ModulationScope against this matrix's
    // registry. Called from ensure_target_with_lock. Validates three
    // fault modes (unknown id, id out of range, name mismatch) and falls
    // back to k_global_scope with a one-time warning.
    [[nodiscard]] ModulationScope resolve_parameter_scope_with_lock(std::string_view param_key,
                                                                    ModulationScope declared);
};

}  // namespace thl::inline THL_ABI_NAMESPACE::modulation
