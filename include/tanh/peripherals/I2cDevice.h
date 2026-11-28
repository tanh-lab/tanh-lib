#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>
#include <tanh/peripherals/detail/FileDescriptor.h>

#include <cstdint>
#include <span>
#include <string>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// One device address on a Linux i2c-dev bus (`/dev/i2c-N`).
///
/// Register access as most I2C sensors expect it: a write of the register address, then the
/// read (the device advances its address pointer over consecutive registers). Only on Linux:
/// elsewhere the constructor throws. Not real-time safe (system calls); an I2cDevice is used
/// from one thread at a time.
class TANH_API I2cDevice {
public:
    /// Opens the bus at @p bus_path and selects the 7-bit @p address.
    /// @throws std::system_error (a std::runtime_error, with the errno as its code) if the bus
    /// cannot be opened or the address not be selected (EBUSY: a kernel driver owns it);
    /// std::runtime_error on every platform other than Linux.
    I2cDevice(const std::string& bus_path, uint8_t address);
    ~I2cDevice();  ///< Closes the bus.

    /// Takes over the bus of @p other, which is left without one.
    I2cDevice(I2cDevice&& other) noexcept;
    /// Closes this bus and takes over the bus of @p other, which is left without one.
    I2cDevice& operator=(I2cDevice&& other) noexcept;
    I2cDevice(const I2cDevice&) = delete;
    I2cDevice& operator=(const I2cDevice&) = delete;

    /// Reads `out.size()` consecutive registers from @p first_register on. False if the
    /// transfer failed (the device did not answer); @p out is then unspecified.
    bool read_registers(uint8_t first_register, std::span<uint8_t> out);

    /// Writes @p value to register @p reg. False if the transfer failed.
    bool write_register(uint8_t reg, uint8_t value);

    /// The 7-bit address given to the constructor.
    [[nodiscard]] uint8_t address() const noexcept { return m_address; }

private:
    detail::FileDescriptor m_fd;
    uint8_t m_address{0};
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
