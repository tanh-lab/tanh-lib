// The hardware paths on real devices, opt-in: every test skips unless environment variables
// name a device (CI has none). On a Raspberry Pi, see docs/sphinx/peripherals.md, "Testing on
// the hardware":
//
//   TANH_TEST_GPIO_CHIP, TANH_TEST_GPIO_LINE   a line with a switch (or a jumper) to ground
//   TANH_TEST_GPIO_INTERACTIVE=1               also the tests that ask you to flip the switch
//   TANH_TEST_I2C_BUS                          a bus with an AS5600 at 0x36
#include <gtest/gtest.h>
#include <tanh/peripherals/As5600.h>
#include <tanh/peripherals/GpioInput.h>
#include <tanh/peripherals/I2cDevice.h>
#include <tanh/peripherals/ToggleSwitch.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

using thl::peripherals::As5600;
using thl::peripherals::Bias;
using thl::peripherals::GpioInput;
using thl::peripherals::GpioInputSettings;
using thl::peripherals::I2cDevice;
using thl::peripherals::ToggleSwitch;
using namespace std::chrono_literals;

namespace {

constexpr auto k_flip_timeout = 15s;
// AS5600 ZPOS (start position), high and low byte: volatile until burnt, so writing back what
// it holds changes nothing.
constexpr uint8_t k_register_zpos_high = 0x01;
constexpr uint8_t k_register_zpos_low = 0x02;
// Reserved for future purposes by the I2C specification: no device answers it.
constexpr uint8_t k_absent_address = 0x7F;

std::optional<std::string> environment(const char* name) {
    const char* value = std::getenv(name);  // NOLINT(concurrency-mt-unsafe): read before any thread
    if (value == nullptr || *value == '\0') { return std::nullopt; }
    return std::string(value);
}

struct GpioLine {
    std::string m_chip;
    unsigned m_line{0};
};

std::optional<GpioLine> gpio_line() {
    const std::optional<std::string> chip = environment("TANH_TEST_GPIO_CHIP");
    const std::optional<std::string> line = environment("TANH_TEST_GPIO_LINE");
    if (!chip || !line) { return std::nullopt; }
    return GpioLine{.m_chip = *chip, .m_line = static_cast<unsigned>(std::stoul(*line))};
}

bool interactive() {
    return environment("TANH_TEST_GPIO_INTERACTIVE") == std::optional<std::string>("1");
}

/// Waits up to k_flip_timeout for an edge, telling the person at the switch what to do.
std::optional<bool> wait_for_flip(GpioInput& input, const char* what) {
    std::printf("[ ACTION   ] %s within %lld s\n",
                what,
                static_cast<long long>(k_flip_timeout.count()));
    std::fflush(stdout);
    const auto end = std::chrono::steady_clock::now() + k_flip_timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (const std::optional<bool> level = input.wait_for_edge(100ms)) { return level; }
    }
    return std::nullopt;
}

}  // namespace

#define TANH_REQUIRE_GPIO(name)                       \
    const std::optional<GpioLine> name = gpio_line(); \
    if (!(name)) { GTEST_SKIP() << "set TANH_TEST_GPIO_CHIP and TANH_TEST_GPIO_LINE"; }

#define TANH_REQUIRE_I2C(name)                                                \
    const std::optional<std::string> name = environment("TANH_TEST_I2C_BUS"); \
    if (!(name)) { GTEST_SKIP() << "set TANH_TEST_I2C_BUS (a bus with an AS5600)"; }

TEST(PeripheralsDevice, GpioInputReadsTheLine) {
    TANH_REQUIRE_GPIO(device);
    GpioInput input(device->m_chip, device->m_line);
    const bool level = input.read();
    std::printf("line %u of %s reads %s\n",
                device->m_line,
                device->m_chip.c_str(),
                level ? "active" : "inactive");
    EXPECT_EQ(input.read(), level);
    // Nobody touches the switch: no edge, or one that agrees with the line.
    const std::optional<bool> edge = input.wait_for_edge(50ms);
    if (edge) { EXPECT_EQ(*edge, input.read()); }
}

// faressc/phonograph-mim#42: after a cold boot a switch on a line still at its power-on
// pull-down read on although it was open, because the debouncer started from the level before
// the pull-up. A request with the pull-down just before stands in for the boot. Whether that
// pull-down outlives the release is up to the GPIO controller; on GPIO21 of a Raspberry Pi 5
// the power-on bias is a pull-down as well. The switch must be open: closed, the line is at
// ground whatever the bias, and the test skips.
//
// To see it fail without the fix, build it against the single request of eeccf49 (bias, edges
// and debounce at once) on the Pi:
//   git checkout eeccf49 -- include/tanh/peripherals/GpioInput.h src/peripherals/GpioInput.cpp
// then this test, and `git checkout HEAD --` the two files again. It is a race, so the old
// request should read active, as after the cold boot, but need not on every run.
TEST(PeripheralsDevice, GpioInputReadsTheLevelOfItsBiasNotOfTheOneBefore) {
    TANH_REQUIRE_GPIO(device);
    bool settled = false;
    {
        const GpioInput input(device->m_chip, device->m_line);
        std::this_thread::sleep_for(100ms);  // far past the settle time and the debounce
        settled = input.read();
    }
    if (settled) {
        GTEST_SKIP() << "line " << device->m_line << " of " << device->m_chip
                     << " reads active with the pull-up: the switch is closed, so every request "
                        "reads active and the test shows nothing; open it";
    }
    const GpioInputSettings pull_down{.m_bias = Bias::PullDown, .m_debounce_us = 0};
    {
        const GpioInput pulled_down(device->m_chip, device->m_line, pull_down);
        std::this_thread::sleep_for(10ms);
    }
    {
        GpioInput input(device->m_chip, device->m_line);
        EXPECT_FALSE(input.read()) << "the level of the pull-down before, not of the pull-up";
        // An edge right after the request would be the change from the old bias to the new.
        const std::optional<bool> edge = input.wait_for_edge(50ms);
        EXPECT_FALSE(edge.has_value());
    }
    // The switch, which reads the line once at construction, starts off too.
    {
        const GpioInput pulled_down(device->m_chip, device->m_line, pull_down);
        std::this_thread::sleep_for(10ms);
    }
    const ToggleSwitch toggle(device->m_chip, device->m_line);
    EXPECT_FALSE(toggle.is_on());
}

TEST(PeripheralsDevice, GpioInputHoldsTheLineUntilItsLastOwnerIsDestroyed) {
    TANH_REQUIRE_GPIO(device);
    std::optional<GpioInput> first;
    first.emplace(device->m_chip, device->m_line);
    // A requested line is busy for everyone else.
    EXPECT_THROW(static_cast<void>(GpioInput(device->m_chip, device->m_line)), std::system_error);

    GpioInput moved(std::move(*first));
    first.reset();  // the moved-from input is destroyed: the line must stay requested
    EXPECT_THROW(static_cast<void>(GpioInput(device->m_chip, device->m_line)), std::system_error);
    EXPECT_NO_THROW(static_cast<void>(moved.read()));

    std::optional<GpioInput> assigned;
    assigned.emplace(std::move(moved));
    // The moved-from state is what is tested here.
    // NOLINTBEGIN(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_THROW(static_cast<void>(moved.read()), std::runtime_error);
    EXPECT_FALSE(moved.wait_for_edge(10ms).has_value());
    // NOLINTEND(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    assigned.reset();  // the last owner: the line is free again
    EXPECT_NO_THROW(static_cast<void>(GpioInput(device->m_chip, device->m_line)));
}

TEST(PeripheralsDevice, ToggleSwitchStartsAtTheLinesLevelAndStopsItsWatcher) {
    TANH_REQUIRE_GPIO(device);
    bool level = false;
    {
        const GpioInput input(device->m_chip, device->m_line);
        level = input.read();
    }
    const auto created = std::chrono::steady_clock::now();
    {
        const ToggleSwitch toggle(device->m_chip, device->m_line);
        EXPECT_TRUE(toggle.is_hardware());
        EXPECT_EQ(toggle.is_on(), level);
        std::this_thread::sleep_for(50ms);
    }  // stops and joins the watcher, which waits for edges 100 ms at a time
    EXPECT_LT(std::chrono::steady_clock::now() - created, 500ms);
    // ... and releases the line.
    EXPECT_NO_THROW(static_cast<void>(GpioInput(device->m_chip, device->m_line)));
}

TEST(PeripheralsDevice, AFlipIsAnEdgeAndAToggleSwitchCallback) {
    TANH_REQUIRE_GPIO(device);
    if (!interactive()) { GTEST_SKIP() << "set TANH_TEST_GPIO_INTERACTIVE=1 and flip the switch"; }

    bool after_first_flip = false;
    {
        GpioInput input(device->m_chip, device->m_line);
        const bool before = input.read();
        const std::optional<bool> edge = wait_for_flip(input, "Flip the switch");
        ASSERT_TRUE(edge.has_value()) << "no edge";
        EXPECT_EQ(*edge, !before);
        std::this_thread::sleep_for(100ms);  // past the debounce
        after_first_flip = input.read();
        EXPECT_EQ(after_first_flip, *edge);
    }

    std::atomic<int> calls{0};
    std::atomic<bool> last{after_first_flip};
    const ToggleSwitch toggle(device->m_chip, device->m_line, [&](bool on) {
        last = on;
        calls.fetch_add(1);
    });
    EXPECT_EQ(toggle.is_on(), after_first_flip);
    std::printf("[ ACTION   ] Flip it back within %lld s\n",
                static_cast<long long>(k_flip_timeout.count()));
    std::fflush(stdout);
    const auto end = std::chrono::steady_clock::now() + k_flip_timeout;
    while (calls.load() == 0 && std::chrono::steady_clock::now() < end) {
        std::this_thread::sleep_for(10ms);
    }
    ASSERT_GT(calls.load(), 0) << "no callback";
    EXPECT_EQ(last.load(), !after_first_flip);
    EXPECT_EQ(toggle.is_on(), last.load());
}

TEST(PeripheralsDevice, As5600ReadsAngleAndMagnet) {
    TANH_REQUIRE_I2C(bus);
    As5600 sensor(*bus);
    for (int i = 0; i < 20; ++i) {
        const std::optional<uint32_t> raw = sensor.read_raw_angle();
        ASSERT_TRUE(raw.has_value()) << "read " << i;
        EXPECT_LT(*raw, As5600::k_counts_per_turn);
    }
    const As5600::Magnet magnet = sensor.read_magnet_status();
    EXPECT_NE(magnet, As5600::Magnet::Unknown);
    std::printf("magnet status %d (0 ok, 1 too weak, 2 too strong, 3 not detected)\n",
                static_cast<int>(magnet));
}

TEST(PeripheralsDevice, As5600ConfiguresItsFiltersAndPutsThemBack) {
    TANH_REQUIRE_I2C(bus);
    As5600 sensor(*bus);
    const std::optional<uint16_t> before = sensor.read_configuration();
    ASSERT_TRUE(before.has_value());
    std::printf("CONF reads 0x%04x\n", static_cast<unsigned>(*before));

    // Every transfer first, CONF put back last, and only then the checks: a failed ASSERT
    // returns, and must not leave the chip with other filters than it had.
    const As5600::FilterSettings fast{
        .m_slow_filter = As5600::SlowFilter::X2,
        .m_fast_filter_threshold = As5600::FastFilterThreshold::Lsb6,
    };
    const As5600::ConfigureResult configured = sensor.configure_filters(fast);
    const std::optional<uint16_t> after = sensor.read_configuration();
    // The datasheet gives a new configuration at least 1 ms to reach the output.
    std::this_thread::sleep_for(2ms);
    std::array<std::optional<uint32_t>, 20> raws{};
    for (std::optional<uint32_t>& raw : raws) { raw = sensor.read_raw_angle(); }
    // What it held (only until power-off anyway: CONF is not burnt).
    const As5600::ConfigureResult restored =
        sensor.configure_filters(As5600::filters_from_conf(*before));
    const std::optional<uint16_t> restored_conf = sensor.read_configuration();

    EXPECT_EQ(configured, As5600::ConfigureResult::Ok);
    EXPECT_EQ(after, std::optional<uint16_t>(As5600::conf_with_filters(*before, fast)));
    EXPECT_EQ(restored, As5600::ConfigureResult::Ok);
    EXPECT_EQ(restored_conf, before);
    for (size_t i = 0; i < raws.size(); ++i) {
        ASSERT_TRUE(raws[i].has_value()) << "read " << i;
        EXPECT_LT(*raws[i], As5600::k_counts_per_turn);
    }
}

TEST(PeripheralsDevice, I2cDeviceReadsAndWritesRegisters) {
    TANH_REQUIRE_I2C(bus);
    I2cDevice device(*bus, As5600::k_address);
    std::array<uint8_t, 2> zpos{};
    ASSERT_TRUE(device.read_registers(k_register_zpos_high, zpos));
    ASSERT_TRUE(device.write_register(k_register_zpos_low, zpos[1]));  // the value it holds
    std::array<uint8_t, 1> low{};
    ASSERT_TRUE(device.read_registers(k_register_zpos_low, low));
    EXPECT_EQ(low[0], zpos[1]);
    // Several registers in one transfer agree with the sensor class.
    std::array<uint8_t, 2> raw{};
    ASSERT_TRUE(device.read_registers(As5600::k_register_raw_angle, raw));
    EXPECT_LT(As5600::raw_angle_from_registers(raw[0], raw[1]), As5600::k_counts_per_turn);
    EXPECT_TRUE(device.read_registers(As5600::k_register_status, std::span<uint8_t>{}));
}

TEST(PeripheralsDevice, I2cDeviceMovesItsBus) {
    TANH_REQUIRE_I2C(bus);
    I2cDevice first(*bus, As5600::k_address);
    I2cDevice second(std::move(first));
    std::array<uint8_t, 1> status{};
    EXPECT_TRUE(second.read_registers(As5600::k_register_status, status));
    // The moved-from state is what is tested here: no bus, no transfer.
    // NOLINTBEGIN(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_FALSE(first.read_registers(As5600::k_register_status, status));
    EXPECT_FALSE(first.write_register(k_register_zpos_low, 0));
    // NOLINTEND(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    I2cDevice third(*bus, k_absent_address);
    third = std::move(second);  // closes the bus of the absent device, takes the sensor's
    EXPECT_TRUE(third.read_registers(As5600::k_register_status, status));
}

TEST(PeripheralsDevice, I2cDeviceReportsADeviceThatDoesNotAnswer) {
    TANH_REQUIRE_I2C(bus);
    I2cDevice absent(*bus, k_absent_address);
    std::array<uint8_t, 1> value{};
    EXPECT_FALSE(absent.read_registers(0x00, value));
    EXPECT_FALSE(absent.write_register(0x00, 0x00));
}
