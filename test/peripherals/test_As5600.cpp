// As5600 over a fake register file (an I2cRegisters that records every transfer), on every
// platform: the reads, and the CONF filter configuration with the bytes it writes, the fields
// it keeps, the read-back and that no write ever reaches the BURN register (0xFF).
// The expected bits are the ams AS5600 datasheet's, v1-06, Figure 22 (CONF Register).
#include <gtest/gtest.h>
#include <tanh/peripherals/As5600.h>
#include <tanh/peripherals/I2cRegisters.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

using thl::peripherals::As5600;
using thl::peripherals::I2cRegisters;
using FastFilterThreshold = As5600::FastFilterThreshold;
using FilterSettings = As5600::FilterSettings;
using Hysteresis = As5600::Hysteresis;
using ConfigureResult = As5600::ConfigureResult;
using SlowFilter = As5600::SlowFilter;

namespace {

constexpr uint8_t k_conf_high = 0x07;
constexpr uint8_t k_conf_low = 0x08;
constexpr uint8_t k_burn = 0xFF;
// Every CONF bit but SF (bits 9:8), FTH (12:10) and HYST (3:2): what configure_filters() keeps.
constexpr uint16_t k_kept_bits = 0xE0F3;

struct Write {
    uint8_t m_register;
    uint8_t m_value;
    friend bool operator==(const Write&, const Write&) = default;
};

// The device's registers and every transfer made to them. The test keeps it; the sensor owns
// a FakeRegisters that refers to it.
struct FakeDevice {
    std::array<uint8_t, 256> m_registers{};
    std::array<uint8_t, 256> m_writable_bits = [] {
        std::array<uint8_t, 256> bits{};
        bits.fill(0xFF);
        return bits;
    }();
    std::vector<uint8_t> m_reads;  // the first register of every read, failed ones too
    std::vector<Write> m_writes;   // every write, failed ones too
    std::optional<size_t> m_reads_that_succeed;   // nullopt: all
    std::optional<size_t> m_writes_that_succeed;  // nullopt: all
    bool m_released = false;                      // the sensor's FakeRegisters was destroyed

    void set_conf(uint16_t conf) {
        m_registers[k_conf_high] = static_cast<uint8_t>(conf >> 8u);
        m_registers[k_conf_low] = static_cast<uint8_t>(conf & 0xFFu);
    }
    [[nodiscard]] uint16_t conf() const {
        return static_cast<uint16_t>((m_registers[k_conf_high] << 8u) | m_registers[k_conf_low]);
    }
};

class FakeRegisters final : public I2cRegisters {
public:
    explicit FakeRegisters(FakeDevice& device) : m_device(device) {}
    ~FakeRegisters() override { m_device.m_released = true; }
    FakeRegisters(const FakeRegisters&) = delete;
    FakeRegisters& operator=(const FakeRegisters&) = delete;
    FakeRegisters(FakeRegisters&&) = delete;
    FakeRegisters& operator=(FakeRegisters&&) = delete;

    bool read_registers(uint8_t first_register, std::span<uint8_t> out) override {
        m_device.m_reads.push_back(first_register);
        if (m_device.m_reads_that_succeed &&
            m_device.m_reads.size() > *m_device.m_reads_that_succeed) {
            return false;
        }
        for (size_t i = 0; i < out.size(); ++i) {
            out[i] = m_device.m_registers[(first_register + i) % m_device.m_registers.size()];
        }
        return true;
    }

    bool write_register(uint8_t reg, uint8_t value) override {
        m_device.m_writes.push_back({.m_register = reg, .m_value = value});
        if (m_device.m_writes_that_succeed &&
            m_device.m_writes.size() > *m_device.m_writes_that_succeed) {
            return false;
        }
        const uint8_t writable = m_device.m_writable_bits[reg];
        m_device.m_registers[reg] =
            static_cast<uint8_t>((m_device.m_registers[reg] & ~writable) | (value & writable));
        return true;
    }

private:
    FakeDevice& m_device;
};

As5600 sensor_on(FakeDevice& device) {
    return As5600(std::make_unique<FakeRegisters>(device));
}

constexpr std::array k_slow_filters{SlowFilter::X16,
                                    SlowFilter::X8,
                                    SlowFilter::X4,
                                    SlowFilter::X2};
constexpr std::array k_thresholds{FastFilterThreshold::SlowFilterOnly,
                                  FastFilterThreshold::Lsb6,
                                  FastFilterThreshold::Lsb7,
                                  FastFilterThreshold::Lsb9,
                                  FastFilterThreshold::Lsb18,
                                  FastFilterThreshold::Lsb21,
                                  FastFilterThreshold::Lsb24,
                                  FastFilterThreshold::Lsb10};
constexpr std::array k_hystereses{Hysteresis::Off,
                                  Hysteresis::Lsb1,
                                  Hysteresis::Lsb2,
                                  Hysteresis::Lsb3};

}  // namespace

TEST(As5600Registers, ReadsRawAngleAndMagnetStatus) {
    FakeDevice device;
    device.m_registers[0x0C] = 0x0A;
    device.m_registers[0x0D] = 0xBC;
    device.m_registers[0x0B] = 0x20;
    As5600 sensor = sensor_on(device);
    EXPECT_EQ(sensor.read_raw_angle(), std::optional<uint32_t>(0xABC));
    EXPECT_EQ(sensor.read_magnet_status(), As5600::Magnet::Ok);
    EXPECT_EQ(device.m_reads, (std::vector<uint8_t>{0x0C, 0x0B}));
    EXPECT_TRUE(device.m_writes.empty());

    device.m_reads_that_succeed = 2;
    EXPECT_EQ(sensor.read_raw_angle(), std::nullopt);
    EXPECT_EQ(sensor.read_magnet_status(), As5600::Magnet::Unknown);
}

TEST(As5600Registers, ReadsTheConfigurationInOneTransfer) {
    FakeDevice device;
    device.m_registers[k_conf_high] = 0x2A;
    device.m_registers[k_conf_low] = 0x5C;
    As5600 sensor = sensor_on(device);
    EXPECT_EQ(sensor.read_configuration(), std::optional<uint16_t>(0x2A5C));
    EXPECT_EQ(device.m_reads, (std::vector<uint8_t>{k_conf_high}));
    EXPECT_TRUE(device.m_writes.empty());
}

TEST(As5600Registers, ThePowerOnConfigurationHasTheDefaultFilters) {
    // Not programmed bits are zero at power-up (Figure 21, note 2).
    EXPECT_EQ(As5600::filters_from_conf(0x0000), FilterSettings{});
    EXPECT_EQ(As5600::conf_with_filters(0x0000, FilterSettings{}), 0x0000);
}

TEST(As5600Registers, WritesTheBitsOfEachSlowFilter) {
    // SF is CONF bits 9:8, bits 1:0 of register 0x07.
    const std::array<std::pair<SlowFilter, uint8_t>, 4> expected{{
        {SlowFilter::X16, 0x00},
        {SlowFilter::X8, 0x01},
        {SlowFilter::X4, 0x02},
        {SlowFilter::X2, 0x03},
    }};
    for (const auto& [filter, high] : expected) {
        FakeDevice device;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = filter}), ConfigureResult::Ok);
        EXPECT_EQ(device.m_writes,
                  (std::vector<Write>{{.m_register = k_conf_high, .m_value = high},
                                      {.m_register = k_conf_low, .m_value = 0x00}}))
            << "SF code " << static_cast<int>(high);
    }
}

TEST(As5600Registers, WritesTheBitsOfEachFastFilterThreshold) {
    // FTH is CONF bits 12:10, bits 4:2 of register 0x07; 0b111 is 10 LSB.
    const std::array<std::pair<FastFilterThreshold, uint8_t>, 8> expected{{
        {FastFilterThreshold::SlowFilterOnly, 0x00},
        {FastFilterThreshold::Lsb6, 0x04},
        {FastFilterThreshold::Lsb7, 0x08},
        {FastFilterThreshold::Lsb9, 0x0C},
        {FastFilterThreshold::Lsb18, 0x10},
        {FastFilterThreshold::Lsb21, 0x14},
        {FastFilterThreshold::Lsb24, 0x18},
        {FastFilterThreshold::Lsb10, 0x1C},
    }};
    for (const auto& [threshold, high] : expected) {
        FakeDevice device;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_fast_filter_threshold = threshold}),
                  ConfigureResult::Ok);
        EXPECT_EQ(device.m_writes,
                  (std::vector<Write>{{.m_register = k_conf_high, .m_value = high},
                                      {.m_register = k_conf_low, .m_value = 0x00}}))
            << "FTH bits " << static_cast<int>(high);
    }
}

TEST(As5600Registers, WritesTheBitsOfEachHysteresis) {
    // HYST is CONF bits 3:2, in register 0x08.
    const std::array<std::pair<Hysteresis, uint8_t>, 4> expected{{
        {Hysteresis::Off, 0x00},
        {Hysteresis::Lsb1, 0x04},
        {Hysteresis::Lsb2, 0x08},
        {Hysteresis::Lsb3, 0x0C},
    }};
    for (const auto& [hysteresis, low] : expected) {
        FakeDevice device;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_hysteresis = hysteresis}), ConfigureResult::Ok);
        EXPECT_EQ(device.m_writes,
                  (std::vector<Write>{{.m_register = k_conf_high, .m_value = 0x00},
                                      {.m_register = k_conf_low, .m_value = low}}))
            << "HYST bits " << static_cast<int>(low);
    }
}

TEST(As5600Registers, SlowFilter2xAndThreshold6Lsb) {
    // The phonograph's start-up configuration on a chip at its power-on values.
    FakeDevice device;
    As5600 sensor = sensor_on(device);
    EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X2,
                                        .m_fast_filter_threshold = FastFilterThreshold::Lsb6}),
              ConfigureResult::Ok);
    EXPECT_EQ(device.conf(), 0x0700);
    EXPECT_EQ(device.m_reads, (std::vector<uint8_t>{k_conf_high, k_conf_high}));
    EXPECT_EQ(device.m_writes,
              (std::vector<Write>{{.m_register = k_conf_high, .m_value = 0x07},
                                  {.m_register = k_conf_low, .m_value = 0x00}}));
}

TEST(As5600Registers, KeepsEveryOtherFieldOfConf) {
    // Every other bit set: blank 15:14, WD (13), PWMF (7:6), OUTS (5:4), PM (1:0).
    {
        FakeDevice device;
        device.set_conf(0xFFFF);
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X2,
                                            .m_fast_filter_threshold = FastFilterThreshold::Lsb6}),
                  ConfigureResult::Ok);
        EXPECT_EQ(device.m_writes,
                  (std::vector<Write>{{.m_register = k_conf_high, .m_value = 0xE7},
                                      {.m_register = k_conf_low, .m_value = 0xF3}}));
    }
    // Every starting value: only the filter bits change, to the requested ones.
    const FilterSettings filters{.m_slow_filter = SlowFilter::X4,
                                 .m_fast_filter_threshold = FastFilterThreshold::Lsb10,
                                 .m_hysteresis = Hysteresis::Lsb1};
    const uint16_t filter_value = 0x1E04;  // SF 10, FTH 111, HYST 01
    for (uint32_t start = 0; start <= 0xFFFF; ++start) {
        FakeDevice device;
        device.set_conf(static_cast<uint16_t>(start));
        As5600 sensor = sensor_on(device);
        ASSERT_EQ(sensor.configure_filters(filters), ConfigureResult::Ok) << start;
        ASSERT_EQ(device.conf(), (start & k_kept_bits) | filter_value) << start;
    }
}

TEST(As5600Registers, ConfWithFiltersAndFiltersFromConfAgree) {
    for (const uint16_t start : {uint16_t{0x0000}, uint16_t{0xFFFF}, uint16_t{0xA5A5}}) {
        for (const SlowFilter filter : k_slow_filters) {
            for (const FastFilterThreshold threshold : k_thresholds) {
                for (const Hysteresis hysteresis : k_hystereses) {
                    const FilterSettings settings{.m_slow_filter = filter,
                                                  .m_fast_filter_threshold = threshold,
                                                  .m_hysteresis = hysteresis};
                    const uint16_t conf = As5600::conf_with_filters(start, settings);
                    EXPECT_EQ(As5600::filters_from_conf(conf), settings);
                    EXPECT_EQ(conf & k_kept_bits, start & k_kept_bits);
                }
            }
        }
    }
}

TEST(As5600Registers, AnOutOfRangeFilterValueStaysInItsField) {
    // A value cast from outside an enum's codes sets its field from its low bits and no other
    // bit: 4 and 8 are one past SF's / HYST's two bits and FTH's three, 0xFF sets all of them.
    const FilterSettings valid{.m_slow_filter = SlowFilter::X8,
                               .m_fast_filter_threshold = FastFilterThreshold::Lsb18,
                               .m_hysteresis = Hysteresis::Lsb2};
    for (const uint16_t start : {uint16_t{0x0000}, uint16_t{0xFFFF}, uint16_t{0xA5A5}}) {
        for (const uint8_t value : {uint8_t{4}, uint8_t{0xFF}}) {
            FilterSettings slow = valid;
            slow.m_slow_filter = static_cast<SlowFilter>(value);
            FilterSettings expected = valid;
            expected.m_slow_filter = static_cast<SlowFilter>(value & 0b11u);
            uint16_t conf = As5600::conf_with_filters(start, slow);
            EXPECT_EQ(As5600::filters_from_conf(conf), expected) << "SF " << int{value};
            EXPECT_EQ(conf & k_kept_bits, start & k_kept_bits) << "SF " << int{value};

            FilterSettings hysteresis = valid;
            hysteresis.m_hysteresis = static_cast<Hysteresis>(value);
            expected = valid;
            expected.m_hysteresis = static_cast<Hysteresis>(value & 0b11u);
            conf = As5600::conf_with_filters(start, hysteresis);
            EXPECT_EQ(As5600::filters_from_conf(conf), expected) << "HYST " << int{value};
            EXPECT_EQ(conf & k_kept_bits, start & k_kept_bits) << "HYST " << int{value};
        }
        for (const uint8_t value : {uint8_t{8}, uint8_t{0xFF}}) {
            FilterSettings threshold = valid;
            threshold.m_fast_filter_threshold = static_cast<FastFilterThreshold>(value);
            FilterSettings expected = valid;
            expected.m_fast_filter_threshold = static_cast<FastFilterThreshold>(value & 0b111u);
            const uint16_t conf = As5600::conf_with_filters(start, threshold);
            EXPECT_EQ(As5600::filters_from_conf(conf), expected) << "FTH " << int{value};
            EXPECT_EQ(conf & k_kept_bits, start & k_kept_bits) << "FTH " << int{value};
        }
    }
}

TEST(As5600Registers, ReportsAReadBackMismatch) {
    {
        // The low byte ignores writes: the hysteresis does not take.
        FakeDevice device;
        device.m_writable_bits[k_conf_low] = 0x00;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_hysteresis = Hysteresis::Lsb2}),
                  ConfigureResult::Mismatch);
        // Asking for what it holds is no mismatch.
        EXPECT_EQ(sensor.configure_filters({}), ConfigureResult::Ok);
    }
    {
        // One bit of the slow filter is stuck at 0.
        FakeDevice device;
        device.m_writable_bits[k_conf_high] = 0xFE;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X2}),
                  ConfigureResult::Mismatch);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X4}), ConfigureResult::Ok);
    }
}

TEST(As5600Registers, ReportsAFailedTransfer) {
    {
        // The first read fails: nothing is written, so no field is overwritten blindly.
        FakeDevice device;
        device.set_conf(0x2033);
        device.m_reads_that_succeed = 0;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X2}),
                  ConfigureResult::TransferFailed);
        EXPECT_TRUE(device.m_writes.empty());
        EXPECT_EQ(device.conf(), 0x2033);
    }
    for (size_t writes = 0; writes < 2; ++writes) {
        // A write fails.
        FakeDevice device;
        device.m_writes_that_succeed = writes;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X2}),
                  ConfigureResult::TransferFailed);
        EXPECT_EQ(device.m_writes.size(), writes + 1);  // stops at the failed one
    }
    {
        // The read-back fails.
        FakeDevice device;
        device.m_reads_that_succeed = 1;
        As5600 sensor = sensor_on(device);
        EXPECT_EQ(sensor.configure_filters({.m_slow_filter = SlowFilter::X2}),
                  ConfigureResult::TransferFailed);
        EXPECT_EQ(device.m_writes.size(), 2u);
    }
}

TEST(As5600Registers, NeverWritesTheBurnRegister) {
    FakeDevice device;
    As5600 sensor = sensor_on(device);
    for (const uint16_t start : {uint16_t{0x0000}, uint16_t{0xFFFF}}) {
        for (const SlowFilter filter : k_slow_filters) {
            for (const FastFilterThreshold threshold : k_thresholds) {
                for (const Hysteresis hysteresis : k_hystereses) {
                    device.set_conf(start);
                    EXPECT_EQ(sensor.configure_filters({.m_slow_filter = filter,
                                                        .m_fast_filter_threshold = threshold,
                                                        .m_hysteresis = hysteresis}),
                              ConfigureResult::Ok);
                    static_cast<void>(sensor.read_raw_angle());
                    static_cast<void>(sensor.read_magnet_status());
                    static_cast<void>(sensor.read_configuration());
                }
            }
        }
    }
    // A failing device: whatever stops early, nothing else is written.
    device.m_reads_that_succeed = device.m_reads.size() + 1;
    static_cast<void>(sensor.configure_filters({.m_slow_filter = SlowFilter::X2}));
    device.m_reads_that_succeed.reset();
    device.m_writes_that_succeed = device.m_writes.size();
    static_cast<void>(sensor.configure_filters({.m_slow_filter = SlowFilter::X2}));

    ASSERT_EQ(device.m_writes.size(), 2u * 2u * 4u * 8u * 4u + 2u + 1u);
    for (const Write& write : device.m_writes) {
        EXPECT_NE(write.m_register, k_burn);
        EXPECT_TRUE(write.m_register == k_conf_high || write.m_register == k_conf_low)
            << "write to register " << static_cast<int>(write.m_register);
    }
}

TEST(As5600Registers, WithoutRegistersThrows) {
    EXPECT_THROW(As5600(std::unique_ptr<I2cRegisters>{}), std::invalid_argument);
}

TEST(As5600Registers, AMovedFromSensorMakesNoTransfer) {
    FakeDevice device;
    device.m_registers[0x0D] = 0x12;
    As5600 first = sensor_on(device);
    As5600 second(std::move(first));
    EXPECT_EQ(second.read_raw_angle(), std::optional<uint32_t>(0x12));
    // The moved-from state is what is tested here.
    // NOLINTBEGIN(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_EQ(first.read_raw_angle(), std::nullopt);
    EXPECT_EQ(first.read_magnet_status(), As5600::Magnet::Unknown);
    EXPECT_EQ(first.read_configuration(), std::nullopt);
    EXPECT_EQ(first.configure_filters({}), ConfigureResult::TransferFailed);
    // NOLINTEND(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_EQ(device.m_reads.size(), 1u);
    EXPECT_TRUE(device.m_writes.empty());
    EXPECT_FALSE(device.m_released);
}

TEST(As5600Registers, MoveAssignmentReleasesTheTargetsRegisters) {
    FakeDevice old_device;
    FakeDevice new_device;
    new_device.m_registers[0x0D] = 0x34;
    As5600 target = sensor_on(old_device);
    As5600 source = sensor_on(new_device);
    target = std::move(source);
    EXPECT_TRUE(old_device.m_released);
    EXPECT_FALSE(new_device.m_released);
    EXPECT_EQ(target.read_raw_angle(), std::optional<uint32_t>(0x34));
    // The moved-from state is what is tested here.
    // NOLINTBEGIN(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_EQ(source.read_raw_angle(), std::nullopt);
    EXPECT_EQ(source.read_magnet_status(), As5600::Magnet::Unknown);
    EXPECT_EQ(source.read_configuration(), std::nullopt);
    EXPECT_EQ(source.configure_filters({}), ConfigureResult::TransferFailed);
    // NOLINTEND(bugprone-use-after-move,clang-analyzer-cplusplus.Move)
    EXPECT_TRUE(old_device.m_reads.empty());
    EXPECT_TRUE(old_device.m_writes.empty());
    EXPECT_EQ(new_device.m_reads, (std::vector<uint8_t>{0x0C}));
    EXPECT_TRUE(new_device.m_writes.empty());
}
