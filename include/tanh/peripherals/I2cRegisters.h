#pragma once

#include <tanh/core/AbiNamespace.h>
#include <tanh/core/Exports.h>

#include <cstdint>
#include <span>

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

/// Register access on one I2C device: the seam between a sensor class (As5600) and the bus.
///
/// I2cDevice is the implementation on an i2c-dev bus; tests pass a fake that records what is
/// written. Not real-time safe; used from one thread at a time.
class TANH_API I2cRegisters {
public:
    virtual ~I2cRegisters() = default;

    /// Reads `out.size()` consecutive registers from @p first_register on. False if the
    /// transfer failed; @p out is then unspecified. An empty @p out makes no transfer.
    virtual bool read_registers(uint8_t first_register, std::span<uint8_t> out) = 0;

    /// Writes @p value to register @p reg. False if the transfer failed.
    virtual bool write_register(uint8_t reg, uint8_t value) = 0;
};

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
