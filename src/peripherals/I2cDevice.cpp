#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/I2cDevice.h>
#include <tanh/peripherals/detail/FileDescriptor.h>

#include <array>
#include <cstdint>
#include <span>
#include <string>

#if defined(THL_PLATFORM_LINUX)
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <system_error>
#else
#include <stdexcept>
#endif

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

#if defined(THL_PLATFORM_LINUX)

I2cDevice::I2cDevice(const std::string& bus_path, uint8_t address)
    : m_fd(::open(bus_path.c_str(), O_RDWR | O_CLOEXEC)), m_address(address) {
    if (!m_fd.is_open()) {
        const int error = errno;
        throw std::system_error(error,
                                std::generic_category(),
                                "I2cDevice: could not open " + bus_path);
    }
    // Fails with EBUSY when a kernel driver owns the address. A throw here closes m_fd.
    if (::ioctl(m_fd.get(), I2C_SLAVE, static_cast<unsigned long>(address)) < 0) {
        const int error = errno;
        throw std::system_error(
            error,
            std::generic_category(),
            "I2cDevice: could not select address " + std::to_string(address) + " on " + bus_path);
    }
}

bool I2cDevice::read_registers(uint8_t first_register, std::span<uint8_t> out) {
    if (!m_fd.is_open()) { return false; }
    if (::write(m_fd.get(), &first_register, 1) != 1) { return false; }
    if (out.empty()) { return true; }
    return ::read(m_fd.get(), out.data(), out.size()) == static_cast<ssize_t>(out.size());
}

bool I2cDevice::write_register(uint8_t reg, uint8_t value) {
    if (!m_fd.is_open()) { return false; }
    const std::array<uint8_t, 2> bytes{reg, value};
    return ::write(m_fd.get(), bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
}

#else

I2cDevice::I2cDevice(const std::string& /*bus_path*/, uint8_t address) : m_address(address) {
    throw std::runtime_error("I2cDevice: i2c-dev is only available on Linux");
}

bool I2cDevice::read_registers(uint8_t /*first_register*/, std::span<uint8_t> /*out*/) {
    return false;
}

bool I2cDevice::write_register(uint8_t /*reg*/, uint8_t /*value*/) {
    return false;
}

#endif

// The bus is the descriptor's: a move moves it, the address goes with it.
I2cDevice::~I2cDevice() = default;
I2cDevice::I2cDevice(I2cDevice&& other) noexcept = default;
I2cDevice& I2cDevice::operator=(I2cDevice&& other) noexcept = default;

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
