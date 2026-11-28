#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/peripherals/I2cDevice.h>

#include <cstdint>
#include <optional>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// The AMS AS5600 12-bit magnetic rotary position sensor on I2C.
///
/// Reads the unscaled angle (RAW ANGLE, registers 0x0C/0x0D, not affected by the ZPOS/MPOS/MANG
/// programming) and the magnet status (STATUS, 0x0B). Positive direction is the sensor's (its
/// DIR pin). Feed the raw angles to an AngleTracker for position, motion and speed. Only on
/// Linux: elsewhere the constructor throws. Not real-time safe (system calls).
class TANH_API As5600 {
public:
    /// What the STATUS register says about the magnet.
    enum class Magnet {
        Ok,           ///< detected, field strength in range
        TooWeak,      ///< ML: too far from the chip (AGC at maximum gain)
        TooStrong,    ///< MH: too close to the chip (AGC at minimum gain)
        NotDetected,  ///< MD clear: no magnet
        Unknown,      ///< the register could not be read
    };

    static constexpr uint8_t k_address = 0x36;             ///< fixed 7-bit I2C address
    static constexpr uint32_t k_counts_per_turn = 4096;    ///< 12 bit
    static constexpr uint8_t k_register_status = 0x0B;     ///< STATUS: MD, ML, MH
    static constexpr uint8_t k_register_raw_angle = 0x0C;  ///< high byte; 0x0D low byte

    /// Opens the I2C bus at @p bus_path (e.g. `/dev/i2c-1`) and selects k_address.
    /// @throws std::runtime_error as I2cDevice does; no transfer is made yet.
    explicit As5600(const std::string& bus_path);

    /// The raw angle, 0 .. k_counts_per_turn - 1, or nullopt if the transfer failed.
    [[nodiscard]] std::optional<uint32_t> read_raw_angle();

    /// The magnet status, Magnet::Unknown if the transfer failed.
    [[nodiscard]] Magnet read_magnet_status();

    /// RAW ANGLE from its two registers: bits 11..8 in @p high, 7..0 in @p low.
    [[nodiscard]] static constexpr uint32_t raw_angle_from_registers(uint8_t high,
                                                                     uint8_t low) noexcept {
        return ((static_cast<uint32_t>(high) & 0x0Fu) << 8u) | static_cast<uint32_t>(low);
    }

    /// The magnet status from a STATUS value: MD bit 5, ML bit 4, MH bit 3.
    [[nodiscard]] static constexpr Magnet magnet_from_status(uint8_t status) noexcept {
        if ((status & 0x20u) == 0) { return Magnet::NotDetected; }
        if ((status & 0x10u) != 0) { return Magnet::TooWeak; }
        if ((status & 0x08u) != 0) { return Magnet::TooStrong; }
        return Magnet::Ok;
    }

private:
    I2cDevice m_device;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
