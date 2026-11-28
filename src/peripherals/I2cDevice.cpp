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
#include <linux/i2c.h>
#include <sys/ioctl.h>

#include <cerrno>
#include <limits>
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
    // Register access is one combined transfer (I2C_RDWR), which an SMBus-only adapter lacks.
    unsigned long functions = 0;
    if (::ioctl(m_fd.get(), I2C_FUNCS, &functions) < 0) {
        const int error = errno;
        throw std::system_error(error,
                                std::generic_category(),
                                "I2cDevice: could not query " + bus_path);
    }
    if ((functions & I2C_FUNC_I2C) == 0) {
        throw std::system_error(
            EOPNOTSUPP,
            std::generic_category(),
            "I2cDevice: " + bus_path + " has no plain I2C transfers (I2C_FUNC_I2C)");
    }
}

bool I2cDevice::read_registers(uint8_t first_register, std::span<uint8_t> out) {
    if (!m_fd.is_open() || out.size() > std::numeric_limits<uint16_t>::max()) { return false; }
    if (out.empty()) { return true; }
    // The register address, a repeated start and the read: one transfer, so no other user of
    // the bus can come between the two halves.
    std::array<i2c_msg, 2> messages{{
        {.addr = m_address, .flags = 0, .len = 1, .buf = &first_register},
        {.addr = m_address,
         .flags = I2C_M_RD,
         .len = static_cast<uint16_t>(out.size()),
         .buf = out.data()},
    }};
    i2c_rdwr_ioctl_data transfer{.msgs = messages.data(), .nmsgs = messages.size()};
    return ::ioctl(m_fd.get(), I2C_RDWR, &transfer) == static_cast<int>(messages.size());
}

bool I2cDevice::write_register(uint8_t reg, uint8_t value) {
    if (!m_fd.is_open()) { return false; }
    std::array<uint8_t, 2> bytes{reg, value};
    i2c_msg message{.addr = m_address, .flags = 0, .len = bytes.size(), .buf = bytes.data()};
    i2c_rdwr_ioctl_data transfer{.msgs = &message, .nmsgs = 1};
    return ::ioctl(m_fd.get(), I2C_RDWR, &transfer) == 1;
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
