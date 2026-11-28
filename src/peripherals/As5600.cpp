#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/As5600.h>
#include <tanh/peripherals/I2cDevice.h>
#include <tanh/peripherals/I2cRegisters.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

namespace {

// CONF's low byte follows its high byte; BURN (0xFF) is neither.
constexpr uint8_t k_register_conf_low = As5600::k_register_conf + 1;
constexpr uint8_t k_register_burn = 0xFF;
static_assert(As5600::k_register_conf != k_register_burn && k_register_conf_low != k_register_burn);

// CONF's two bytes as the registers hold them: the high byte (bits 15:8, register 0x07)
// first, then the low byte (7:0, 0x08). The only place that splits or joins them.
using ConfBytes = std::array<uint8_t, 2>;

constexpr ConfBytes conf_to_bytes(uint16_t conf) noexcept {
    return {static_cast<uint8_t>(conf >> 8u), static_cast<uint8_t>(conf & 0xFFu)};
}

constexpr uint16_t conf_from_bytes(const ConfBytes& bytes) noexcept {
    return static_cast<uint16_t>((static_cast<uint32_t>(bytes[0]) << 8u) | bytes[1]);
}

static_assert(conf_from_bytes(conf_to_bytes(0xA53C)) == 0xA53C);
static_assert(conf_to_bytes(0x1234) == ConfBytes{0x12, 0x34});

// Reads @p out.size() registers from @p first_register; false when there are no registers
// (the sensor was moved from) or the transfer failed. Every read of an As5600 goes here.
bool read_registers(I2cRegisters* registers, uint8_t first_register, std::span<uint8_t> out) {
    return registers != nullptr && registers->read_registers(first_register, out);
}

// Writes @p conf to CONF's two registers: the only write an As5600 makes.
bool write_configuration(I2cRegisters& registers, uint16_t conf) {
    const ConfBytes bytes = conf_to_bytes(conf);
    return registers.write_register(As5600::k_register_conf, bytes[0]) &&
           registers.write_register(k_register_conf_low, bytes[1]);
}

}  // namespace

As5600::As5600(const std::string& bus_path)
    : m_registers(std::make_unique<I2cDevice>(bus_path, k_address)) {}

As5600::As5600(std::unique_ptr<I2cRegisters> registers) : m_registers(std::move(registers)) {
    if (m_registers == nullptr) { throw std::invalid_argument("As5600: no registers to read"); }
}

std::optional<uint32_t> As5600::read_raw_angle() {
    std::array<uint8_t, 2> bytes{};
    if (!read_registers(m_registers.get(), k_register_raw_angle, bytes)) { return std::nullopt; }
    return raw_angle_from_registers(bytes[0], bytes[1]);
}

As5600::Magnet As5600::read_magnet_status() {
    std::array<uint8_t, 1> status{};
    if (!read_registers(m_registers.get(), k_register_status, status)) { return Magnet::Unknown; }
    return magnet_from_status(status[0]);
}

std::optional<uint16_t> As5600::read_configuration() {
    ConfBytes bytes{};
    if (!read_registers(m_registers.get(), k_register_conf, bytes)) { return std::nullopt; }
    return conf_from_bytes(bytes);
}

As5600::ConfigureResult As5600::configure_filters(const FilterSettings& filters) {
    const std::optional<uint16_t> current = read_configuration();
    if (!current) { return ConfigureResult::TransferFailed; }
    const uint16_t wanted = conf_with_filters(*current, filters);
    // read_configuration() succeeded, so m_registers is set.
    if (!write_configuration(*m_registers, wanted)) { return ConfigureResult::TransferFailed; }
    const std::optional<uint16_t> written = read_configuration();
    if (!written) { return ConfigureResult::TransferFailed; }
    return *written == wanted ? ConfigureResult::Ok : ConfigureResult::Mismatch;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
