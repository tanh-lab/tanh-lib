#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/peripherals/I2cRegisters.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// The AMS AS5600 12-bit magnetic rotary position sensor on I2C.
///
/// Reads the unscaled angle (RAW ANGLE, registers 0x0C/0x0D, not affected by the ZPOS/MPOS/MANG
/// programming) and the magnet status (STATUS, 0x0B), and sets the angle filters in the CONF
/// register (0x07/0x08, configure_filters()). Positive direction is the sensor's (its DIR pin).
/// Feed the raw angles to an AngleTracker for position, motion and speed.
///
/// CONF is 16 bits, the high byte (bits 15:8) in register 0x07 and the low byte (7:0) in 0x08
/// (datasheet Figure 22): PM 1:0 (power mode), HYST 3:2 (hysteresis), OUTS 5:4 (output stage),
/// PWMF 7:6 (PWM frequency), SF 9:8 (slow filter), FTH 12:10 (fast filter threshold), WD 13
/// (watchdog); bits 15:14 are unused (blank in the datasheet). configure_filters() sets SF,
/// FTH and HYST and writes every other bit back as it read it.
///
/// The only registers it writes are CONF's two, which the chip keeps until power-off. It
/// cannot issue the BURN commands (register 0xFF), which program the one-time-programmable
/// memory permanently and only a limited number of times. Register values and figures here are
/// from the ams AS5600 datasheet, revision v1-06 (2018-Jun-20).
///
/// Only on Linux when opened by bus path: elsewhere that constructor throws. Not real-time safe
/// (system calls); an As5600 is used from one thread at a time.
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

    /// The slow filter (SF, CONF bits 9:8): a linear filter over the angle, whose step
    /// response delay trades against the output noise (datasheet Figure 31: the delay, which
    /// is also the maximum settling time of Figure 10, and the maximum RMS noise, 1 sigma, in
    /// degrees; 0.015° is 0.17 of a count of 4096 per turn, 0.043° is 0.49). The values are
    /// the bit codes. In a low power mode (PM other than NOM) the chip runs the 16x filter
    /// whatever SF holds (Figure 22, note 1).
    enum class SlowFilter : uint8_t {
        X16 = 0b00,  ///< 2.2 ms step response, 0.015° RMS noise; the power-on value
        X8 = 0b01,   ///< 1.1 ms, 0.021°
        X4 = 0b10,   ///< 0.55 ms, 0.030°
        X2 = 0b11,   ///< 0.286 ms, 0.043°
    };

    /// The fast filter's threshold (FTH, CONF bits 12:10), in LSB (counts of 4096 per turn).
    ///
    /// An input variation larger than the slow-to-fast threshold switches the output to the
    /// fast filter: after a step it is within an error band two sampling periods later (at
    /// most 150 µs each, Figure 10) and settles to its final value as the slow filter does.
    /// Below the fast-to-slow threshold the slow filter alone is in charge again (Figures 33
    /// and 34). The values are the bit codes, which are not in threshold order: 0b111 is
    /// 10 LSB.
    enum class FastFilterThreshold : uint8_t {
        SlowFilterOnly = 0b000,  ///< no fast filter; the power-on value
        Lsb6 = 0b001,            ///< 6 LSB slow-to-fast, 1 LSB fast-to-slow
        Lsb7 = 0b010,            ///< 7 LSB, back below 1 LSB
        Lsb9 = 0b011,            ///< 9 LSB, back below 1 LSB
        Lsb18 = 0b100,           ///< 18 LSB, back below 2 LSB
        Lsb21 = 0b101,           ///< 21 LSB, back below 2 LSB
        Lsb24 = 0b110,           ///< 24 LSB, back below 2 LSB
        Lsb10 = 0b111,           ///< 10 LSB, back below 4 LSB
    };

    /// The output hysteresis (HYST, CONF bits 3:2), in LSB. The datasheet gives only the codes
    /// (Figure 22), not which outputs it applies to. The values are the bit codes.
    enum class Hysteresis : uint8_t {
        Off = 0b00,   ///< the power-on value
        Lsb1 = 0b01,  ///< 1 LSB
        Lsb2 = 0b10,  ///< 2 LSB
        Lsb3 = 0b11,  ///< 3 LSB
    };

    /// The filter fields of CONF that configure_filters() sets. The defaults are the chip's
    /// power-on values (CONF reads 0 unless it was burnt).
    struct FilterSettings {
        SlowFilter m_slow_filter{SlowFilter::X16};
        FastFilterThreshold m_fast_filter_threshold{FastFilterThreshold::SlowFilterOnly};
        Hysteresis m_hysteresis{Hysteresis::Off};

        friend bool operator==(const FilterSettings&, const FilterSettings&) = default;
    };

    /// What configure_filters() found.
    enum class ConfigureResult {
        Ok,  ///< written, and CONF read back as written
        /// A transfer failed. When it was the first read, nothing is written. When it was a
        /// later one, CONF may be partly written: the new high byte in 0x07 without the new
        /// low byte in 0x08, or both, unverified, when only the read-back failed.
        /// read_configuration() shows what it holds.
        TransferFailed,
        Mismatch,  ///< written, but CONF read back with other values than were written
    };

    static constexpr uint8_t k_address = 0x36;             ///< fixed 7-bit I2C address
    static constexpr uint32_t k_counts_per_turn = 4096;    ///< 12 bit
    static constexpr uint8_t k_register_conf = 0x07;       ///< CONF high byte; 0x08 low byte
    static constexpr uint8_t k_register_status = 0x0B;     ///< STATUS: MD, ML, MH
    static constexpr uint8_t k_register_raw_angle = 0x0C;  ///< high byte; 0x0D low byte

    /// Opens the I2C bus at @p bus_path (e.g. `/dev/i2c-1`) and selects k_address.
    /// @throws std::runtime_error as I2cDevice does; no transfer is made yet.
    explicit As5600(const std::string& bus_path);

    /// Reads and writes the sensor through @p registers (a fake in tests), which it owns.
    /// @throws std::invalid_argument if @p registers is null.
    explicit As5600(std::unique_ptr<I2cRegisters> registers);

    /// The raw angle, 0 .. k_counts_per_turn - 1, or nullopt if the transfer failed.
    [[nodiscard]] std::optional<uint32_t> read_raw_angle();

    /// The magnet status, Magnet::Unknown if the transfer failed.
    [[nodiscard]] Magnet read_magnet_status();

    /// CONF, bits 15:8 from 0x07 and 7:0 from 0x08 in one transfer, or nullopt if the transfer
    /// failed. filters_from_conf() decodes its filter fields.
    [[nodiscard]] std::optional<uint16_t> read_configuration();

    /// Sets the slow filter, the fast filter's threshold and the hysteresis.
    ///
    /// Reads CONF, replaces the three fields and writes both bytes back (0x07, then 0x08), so
    /// the power mode, the output stage, the PWM frequency, the watchdog and bits 15:14 (blank
    /// in the datasheet, which asks to write them back as read) keep what they held; then
    /// reads CONF again and compares it with what was written. Nothing is burnt: the chip
    /// returns to its programmed values at power-up, so call this at every start, after the
    /// constructor, from the same control thread. The datasheet gives a new configuration at
    /// least 1 ms to reach the output.
    [[nodiscard]] ConfigureResult configure_filters(const FilterSettings& filters);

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

    /// @p conf with SF (bits 9:8), FTH (12:10) and HYST (3:2) set from @p filters and every
    /// other bit as it was. Each field takes only as many low bits of its value as it has, so
    /// a value cast from outside its enum's codes cannot reach another field.
    [[nodiscard]] static constexpr uint16_t conf_with_filters(
        uint16_t conf,
        const FilterSettings& filters) noexcept {
        const auto kept = static_cast<uint32_t>(conf) & ~k_filter_bits;
        const uint32_t sf = (static_cast<uint32_t>(filters.m_slow_filter) & k_sf_mask)
                            << k_sf_shift;
        const uint32_t fth = (static_cast<uint32_t>(filters.m_fast_filter_threshold) & k_fth_mask)
                             << k_fth_shift;
        const uint32_t hyst = (static_cast<uint32_t>(filters.m_hysteresis) & k_hyst_mask)
                              << k_hyst_shift;
        return static_cast<uint16_t>(kept | sf | fth | hyst);
    }

    /// The filter fields of a CONF value.
    [[nodiscard]] static constexpr FilterSettings filters_from_conf(uint16_t conf) noexcept {
        return FilterSettings{
            .m_slow_filter = static_cast<SlowFilter>((conf >> k_sf_shift) & k_sf_mask),
            .m_fast_filter_threshold =
                static_cast<FastFilterThreshold>((conf >> k_fth_shift) & k_fth_mask),
            .m_hysteresis = static_cast<Hysteresis>((conf >> k_hyst_shift) & k_hyst_mask),
        };
    }

private:
    // Each filter field's width (as a mask of its low bits) and position in CONF.
    static constexpr uint32_t k_sf_mask = 0b11u;
    static constexpr uint32_t k_fth_mask = 0b111u;
    static constexpr uint32_t k_hyst_mask = 0b11u;
    static constexpr uint32_t k_sf_shift = 8;
    static constexpr uint32_t k_fth_shift = 10;
    static constexpr uint32_t k_hyst_shift = 2;
    static constexpr uint32_t k_filter_bits =
        (k_sf_mask << k_sf_shift) | (k_fth_mask << k_fth_shift) | (k_hyst_mask << k_hyst_shift);

    std::unique_ptr<I2cRegisters> m_registers;  // null only after a move
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
