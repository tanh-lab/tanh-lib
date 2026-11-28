#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/As5600.h>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

As5600::As5600(const std::string& bus_path) : m_device(bus_path, k_address) {}

std::optional<uint32_t> As5600::read_raw_angle() {
    std::array<uint8_t, 2> bytes{};
    if (!m_device.read_registers(k_register_raw_angle, bytes)) { return std::nullopt; }
    return raw_angle_from_registers(bytes[0], bytes[1]);
}

As5600::Magnet As5600::read_magnet_status() {
    std::array<uint8_t, 1> status{};
    if (!m_device.read_registers(k_register_status, status)) { return Magnet::Unknown; }
    return magnet_from_status(status[0]);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
