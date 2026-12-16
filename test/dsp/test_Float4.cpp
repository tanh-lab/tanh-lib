#include <gtest/gtest.h>
#include <tanh/dsp/utils/Float4.h>

#include <array>
#include <cmath>

using thl::dsp::utils::Float4;
using thl::dsp::utils::Mask4;

namespace {
std::array<float, 4> lanes(Float4 v) {
    return v.lanes();
}
}  // namespace

TEST(Float4, ArithmeticIsPerLane) {
    const Float4 a = Float4::set(1.0f, -2.0f, 3.5f, 8.0f);
    const Float4 b = Float4::set(4.0f, 0.5f, -1.0f, 2.0f);
    EXPECT_EQ(lanes(a + b), (std::array<float, 4>{5.0f, -1.5f, 2.5f, 10.0f}));
    EXPECT_EQ(lanes(a - b), (std::array<float, 4>{-3.0f, -2.5f, 4.5f, 6.0f}));
    EXPECT_EQ(lanes(a * b), (std::array<float, 4>{4.0f, -1.0f, -3.5f, 16.0f}));
    EXPECT_EQ(lanes(a / b), (std::array<float, 4>{0.25f, -4.0f, -3.5f, 4.0f}));
    EXPECT_EQ(lanes(thl::dsp::utils::abs(a)), (std::array<float, 4>{1.0f, 2.0f, 3.5f, 8.0f}));
    EXPECT_EQ(lanes(Float4(0.5f)), (std::array<float, 4>{0.5f, 0.5f, 0.5f, 0.5f}));
}

TEST(Float4, ComparisonsSelectAndMasks) {
    const Float4 a = Float4::set(1.0f, 2.0f, 3.0f, 4.0f);
    const Float4 b = Float4(2.5f);
    const Float4 yes = Float4(1.0f);
    const Float4 no = Float4(0.0f);
    EXPECT_EQ(lanes(select(a < b, yes, no)), (std::array<float, 4>{1, 1, 0, 0}));
    EXPECT_EQ(lanes(select(a <= Float4(2.0f), yes, no)), (std::array<float, 4>{1, 1, 0, 0}));
    EXPECT_EQ(lanes(select(a > b, yes, no)), (std::array<float, 4>{0, 0, 1, 1}));
    EXPECT_EQ(lanes(select(a >= Float4(3.0f), yes, no)), (std::array<float, 4>{0, 0, 1, 1}));
    const Mask4 middle = a > Float4(1.5f) && a < Float4(3.5f);
    EXPECT_EQ(lanes(select(middle, yes, no)), (std::array<float, 4>{0, 1, 1, 0}));
    EXPECT_TRUE(any(middle));
    EXPECT_FALSE(any(a > Float4(10.0f)));
    EXPECT_FALSE(lane(middle, 0));
    EXPECT_TRUE(lane(middle, 1));
    EXPECT_TRUE(lane(middle, 2));
    EXPECT_FALSE(lane(middle, 3));
}

TEST(Float4, LanesAndMulAdd) {
    Float4 v = Float4(0.0f);
    thl::dsp::utils::set_lane(v, 2, 7.0f);
    EXPECT_EQ(thl::dsp::utils::get_lane(v, 2), 7.0f);
    EXPECT_EQ(thl::dsp::utils::get_lane(v, 1), 0.0f);
    // mul_add matches a * b + c on one float, lane by lane.
    const float a = 1.1f;
    const float b = 3.3f;
    const float c = -2.7f;
    EXPECT_EQ(
        thl::dsp::utils::get_lane(thl::dsp::utils::mul_add(Float4(a), Float4(b), Float4(c)), 0),
        thl::dsp::utils::mul_add(a, b, c));
}
