#include <tanh/core/AbiNamespace.h>
#include <tanh/peripherals/I2cDevice.h>

#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#if defined(THL_PLATFORM_LINUX)
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace thl::inline THL_ABI_NAMESPACE::peripherals {

#if defined(THL_PLATFORM_LINUX)

namespace {

std::string describe_errno(const std::string& what) {
    return "I2cDevice: " + what + ": " + std::strerror(errno);
}

}  // namespace

I2cDevice::I2cDevice(const std::string& bus_path, uint8_t address) : m_address(address) {
    m_fd = ::open(bus_path.c_str(), O_RDWR | O_CLOEXEC);
    if (m_fd < 0) { throw std::runtime_error(describe_errno("could not open " + bus_path)); }
    if (::ioctl(m_fd, I2C_SLAVE, static_cast<unsigned long>(address)) < 0) {
        const std::string error = describe_errno("could not select address " +
                                                 std::to_string(address) + " on " + bus_path);
        ::close(m_fd);
        m_fd = -1;
        throw std::runtime_error(error);
    }
}

I2cDevice::~I2cDevice() {
    if (m_fd >= 0) { ::close(m_fd); }
}

bool I2cDevice::read_registers(uint8_t first_register, std::span<uint8_t> out) {
    if (m_fd < 0) { return false; }
    if (::write(m_fd, &first_register, 1) != 1) { return false; }
    if (out.empty()) { return true; }
    return ::read(m_fd, out.data(), out.size()) == static_cast<ssize_t>(out.size());
}

bool I2cDevice::write_register(uint8_t reg, uint8_t value) {
    if (m_fd < 0) { return false; }
    const std::array<uint8_t, 2> bytes{reg, value};
    return ::write(m_fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size());
}

#else

I2cDevice::I2cDevice(const std::string& /*bus_path*/, uint8_t address) : m_address(address) {
    throw std::runtime_error("I2cDevice: i2c-dev is only available on Linux");
}

I2cDevice::~I2cDevice() = default;

bool I2cDevice::read_registers(uint8_t /*first_register*/, std::span<uint8_t> /*out*/) {
    return false;
}

bool I2cDevice::write_register(uint8_t /*reg*/, uint8_t /*value*/) {
    return false;
}

#endif

I2cDevice::I2cDevice(I2cDevice&& other) noexcept
    : m_fd(std::exchange(other.m_fd, -1)), m_address(other.m_address) {}

I2cDevice& I2cDevice::operator=(I2cDevice&& other) noexcept {
    if (this != &other) {
        const I2cDevice released(std::move(*this));
        m_fd = std::exchange(other.m_fd, -1);
        m_address = other.m_address;
    }
    return *this;
}

}  // namespace thl::inline THL_ABI_NAMESPACE::peripherals
