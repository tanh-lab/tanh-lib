// The hardware classes without hardware: a missing device (and a device that is not a GPIO
// chip or an I2C bus) throws, on every platform. The register decoding of the AS5600 is pure.
#include <gtest/gtest.h>
#include <tanh/peripherals/As5600.h>
#include <tanh/peripherals/GpioInput.h>
#include <tanh/peripherals/I2cDevice.h>
#include <tanh/peripherals/ToggleSwitch.h>

#include <stdexcept>

using thl::peripherals::As5600;
using thl::peripherals::GpioInput;
using thl::peripherals::I2cDevice;
using thl::peripherals::ToggleSwitch;

namespace {

constexpr const char* k_missing_device = "/dev/tanh-test-no-such-device";
// Exists on Linux and macOS, but answers neither the GPIO nor the I2C ioctls.
constexpr const char* k_not_a_device = "/dev/null";

}  // namespace

TEST(PeripheralsHardware, GpioInputOnAMissingChipThrows) {
    EXPECT_THROW(GpioInput(k_missing_device, 0), std::runtime_error);
    EXPECT_THROW(GpioInput(k_not_a_device, 0), std::runtime_error);
}

TEST(PeripheralsHardware, I2cDeviceOnAMissingBusThrows) {
    EXPECT_THROW(I2cDevice(k_missing_device, 0x36), std::runtime_error);
    EXPECT_THROW(I2cDevice(k_not_a_device, 0x36), std::runtime_error);
}

TEST(PeripheralsHardware, As5600OnAMissingBusThrows) {
    EXPECT_THROW(As5600{k_missing_device}, std::runtime_error);
}

TEST(PeripheralsHardware, ToggleSwitchOnAMissingChipThrows) {
    EXPECT_THROW(ToggleSwitch(k_missing_device, 21), std::runtime_error);
}

TEST(PeripheralsHardware, As5600RawAngleFromRegisters) {
    EXPECT_EQ(As5600::raw_angle_from_registers(0x00, 0x00), 0u);
    EXPECT_EQ(As5600::raw_angle_from_registers(0x0A, 0xBC), 0xABCu);
    EXPECT_EQ(As5600::raw_angle_from_registers(0xFF, 0xFF), 4095u);  // bits 15..12 unused
    EXPECT_EQ(As5600::k_counts_per_turn, 4096u);
    EXPECT_EQ(As5600::k_address, 0x36);
}

TEST(PeripheralsHardware, As5600MagnetFromStatus) {
    using Magnet = As5600::Magnet;
    EXPECT_EQ(As5600::magnet_from_status(0x00), Magnet::NotDetected);
    EXPECT_EQ(As5600::magnet_from_status(0x10), Magnet::NotDetected);  // ML without MD
    EXPECT_EQ(As5600::magnet_from_status(0x20), Magnet::Ok);
    EXPECT_EQ(As5600::magnet_from_status(0x30), Magnet::TooWeak);
    EXPECT_EQ(As5600::magnet_from_status(0x28), Magnet::TooStrong);
    EXPECT_EQ(As5600::magnet_from_status(0x27), Magnet::Ok);  // other bits ignored
}
