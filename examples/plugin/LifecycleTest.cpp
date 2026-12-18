// SPDX-License-Identifier: Apache-2.0
#include <clap/ext/latency.h>
#include <clap/ext/params.h>
#include <clap/ext/state.h>
#include <clap/ext/tail.h>
#include <clap/factory/plugin-factory.h>
#include <clap/host.h>
#include <clap/version.h>
#include <tanh/clap/Adapter.h>
#include <tanh/plugin/Processor.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>

#include "../../src/auv3/Bridge.h"

namespace {
using namespace thl::plugin;
void check(bool ok, const char* message) {
    if (!ok) { throw std::runtime_error(message); }
}
struct Probe final : Processor {
    Host* m_host = nullptr;
    uint32_t m_latency = 4;
    int m_resets = 0, m_prepares = 0, m_releases = 0, m_callbacks = 0;
    void connect(Host& host) override { m_host = &host; }
    bool prepare(double, uint32_t) override {
        ++m_prepares;
        return true;
    }
    void reset() noexcept override { ++m_resets; }
    void release() noexcept override { ++m_releases; }
    void main_thread() override { ++m_callbacks; }
    uint32_t latency() const noexcept override { return m_latency; }
    uint32_t tail_samples() const noexcept override { return 24000; }
    std::span<const Parameter> parameters() const noexcept override {
        static constexpr std::array k_parameters{Parameter{.m_id = 2,
                                                           .m_name = "Time",
                                                           .m_minimum = 0,
                                                           .m_maximum = 10,
                                                           .m_initial = 2,
                                                           .m_module = "FX",
                                                           .m_unit = "ms",
                                                           .m_stepped = true,
                                                           .m_automatable = false}};
        return k_parameters;
    }
    void process(float* const*,
                 float* const*,
                 uint32_t,
                 uint32_t,
                 const Transport&) noexcept override {}
};
Probe* probe = nullptr;
struct Counts {
    int m_dirty = 0, m_restart = 0, m_latency = 0, m_tail = 0;
};
Counts& counts(const clap_host_t* host) {
    return *static_cast<Counts*>(host->host_data);
}
const void* host_extension(const clap_host_t*, const char* id) {
    static const clap_host_state_t k_state{[](const clap_host_t* h) { ++counts(h).m_dirty; }};
    static const clap_host_tail_t k_tail{[](const clap_host_t* h) { ++counts(h).m_tail; }};
    static const clap_host_latency_t k_latency{[](const clap_host_t* h) { ++counts(h).m_latency; }};
    if (!std::strcmp(id, CLAP_EXT_STATE)) { return &k_state; }
    if (!std::strcmp(id, CLAP_EXT_TAIL)) { return &k_tail; }
    if (!std::strcmp(id, CLAP_EXT_LATENCY)) { return &k_latency; }
    return nullptr;
}
}  // namespace
int main() try {
    Counts received;
    const auto noop = [](const clap_host_t*) {};
    const clap_host_t host{.clap_version = CLAP_VERSION,
                           .host_data = &received,
                           .name = "Test",
                           .vendor = "tanh",
                           .url = "",
                           .version = "1",
                           .get_extension = host_extension,
                           .request_restart = [](const clap_host_t* h) { ++counts(h).m_restart; },
                           .request_process = noop,
                           .request_callback = noop};
    const Definition product{.m_id = "org.tanhlab.lifecycle",
                             .m_name = "Lifecycle",
                             .m_vendor = "tanh",
                             .m_version = "1",
                             .m_create = []() -> std::unique_ptr<Processor> {
                                 auto p = std::make_unique<Probe>();
                                 probe = p.get();
                                 return p;
                             }};
    const auto owner = make_clap_factory(product);
    auto* f = static_cast<const clap_plugin_factory_t*>(owner.get());
    auto* p = f->create_plugin(f, &host, product.m_id);
    check(p && p->init(p), "init");
    auto* latency =
        static_cast<const clap_plugin_latency_t*>(p->get_extension(p, CLAP_EXT_LATENCY));
    auto* tail = static_cast<const clap_plugin_tail_t*>(p->get_extension(p, CLAP_EXT_TAIL));
    auto* bridge =
        static_cast<const tanh_auv3::Bridge*>(p->get_extension(p, tanh_auv3::k_bridge_id));
    auto* params = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
    clap_param_info_t info{};
    check(params && params->get_info(p, 0, &info) && info.flags == CLAP_PARAM_IS_STEPPED &&
              !std::strcmp(info.module, "FX"),
          "parameter metadata");
    std::array<char, 32> text{};
    double value = 0;
    check(params->value_to_text(p, 2, 4, text.data(), text.size()) &&
              !std::strcmp(text.data(), "4 ms") &&
              params->text_to_value(p, 2, text.data(), &value) && value == 4 &&
              !params->text_to_value(p, 2, "4 Hz", &value),
          "unit round trip");
    check(p->activate(p, 48000, 1, 128) && p->start_processing(p), "activation");
    probe->m_host->mark_state_dirty();
    probe->m_host->tail_changed();
    p->on_main_thread(p);
    check(tail && tail->get(p) == 24000 && received.m_tail == 1 && received.m_dirty == 1 &&
              probe->m_callbacks == 1,
          "notifications");
    probe->m_latency = 64;
    probe->m_host->request_restart();
    check(received.m_restart == 1 && latency && latency->get(p) == 4 && bridge &&
              bridge->m_latency(p) == 64,
          "live AU vs cached CLAP latency");
    p->reset(p);
    p->stop_processing(p);
    p->deactivate(p);
    check(p->activate(p, 44100, 1, 256) && latency->get(p) == 64 && received.m_latency == 2,
          "reactivation");
    p->deactivate(p);
    check(probe->m_prepares == 2 && probe->m_releases == 2 && probe->m_resets == 1,
          "lifecycle counts");
    p->destroy(p);
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
