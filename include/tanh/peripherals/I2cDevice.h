#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/peripherals/I2cRegisters.h>
#include <tanh/peripherals/detail/FileDescriptor.h>

#include <cstdint>
#include <span>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// One device address on a Linux i2c-dev bus (`/dev/i2c-N`).
///
/// Register access as most I2C sensors expect it, each access one combined transfer (I2C_RDWR):
/// the register address is written, then after a repeated start the registers are read (the
/// device advances its address pointer over consecutive registers), so no other user of the
/// bus can come between the two. Needs an adapter with plain I2C transfers (I2C_FUNC_I2C; the
/// Raspberry Pi's has them). It is the I2cRegisters a sensor class (As5600) uses on the
/// hardware. Only on Linux: elsewhere the constructor throws. Not real-time safe (system
/// calls); an I2cDevice is used from one thread at a time.
class TANH_API I2cDevice final : public I2cRegisters {
public:
    /// Opens the bus at @p bus_path and selects the 7-bit @p address.
    /// @throws std::system_error (a std::runtime_error, with the errno as its code) if the bus
    /// cannot be opened, the address not be selected (EBUSY: a kernel driver owns it) or the
    /// adapter has no plain I2C transfers (EOPNOTSUPP); std::runtime_error on every platform
    /// other than Linux.
    I2cDevice(const std::string& bus_path, uint8_t address);
    ~I2cDevice() override;  ///< Closes the bus.

    /// Takes over the bus of @p other, which is left without one.
    I2cDevice(I2cDevice&& other) noexcept;
    /// Closes this bus and takes over the bus of @p other, which is left without one.
    I2cDevice& operator=(I2cDevice&& other) noexcept;
    I2cDevice(const I2cDevice&) = delete;
    I2cDevice& operator=(const I2cDevice&) = delete;

    /// Reads `out.size()` consecutive registers from @p first_register on. False if the
    /// transfer failed (the device did not answer) or @p out is longer than 65535 bytes; @p out
    /// is then unspecified. An empty @p out makes no transfer.
    bool read_registers(uint8_t first_register, std::span<uint8_t> out) override;

    /// Writes @p value to register @p reg. False if the transfer failed.
    bool write_register(uint8_t reg, uint8_t value) override;

private:
    detail::FileDescriptor m_fd;
    [[maybe_unused]] uint8_t m_address{0};  // used by the transfers, which only Linux has
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
