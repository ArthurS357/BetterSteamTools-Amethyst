// LuaLimits is pure: the allocator accounting and the key check, without a Lua state.
#include "Utils/Config/LuaLimitsLogic.h"

#include <gtest/gtest.h>

#include <string>

using LuaLimits::IsHexKey64;
using LuaLimits::MemoryBudget;

TEST(LuaLimitsLogic, GrowthStopsAtTheCap) {
    MemoryBudget b(100, 10);
    ASSERT_TRUE(b.Allows(0, 100, false));
    b.Apply(0, 100);
    EXPECT_FALSE(b.Allows(0, 1, false));
    EXPECT_TRUE(b.Allows(100, 100, false)) << "same size is not growth";
    EXPECT_TRUE(b.Allows(100, 40, false)) << "shrinking always passes";
    b.Apply(100, 40);
    EXPECT_EQ(b.used(), 40u);
    EXPECT_TRUE(b.Allows(0, 60, false));
}

TEST(LuaLimitsLogic, HostGetsHeadroomAboveTheCapButScriptsDoNot) {
    MemoryBudget b(100, 10);
    b.Apply(0, 100);
    EXPECT_FALSE(b.Allows(0, 8, false));
    EXPECT_TRUE(b.Allows(0, 8, true));
    EXPECT_TRUE(b.Allows(0, 10, true));
    EXPECT_FALSE(b.Allows(0, 11, true));
}

TEST(LuaLimitsLogic, ReallocAccountsOnlyTheDifference) {
    MemoryBudget b(100, 0);
    b.Apply(0, 90);
    EXPECT_TRUE(b.Allows(90, 100, false));
    EXPECT_FALSE(b.Allows(90, 101, false));
    b.Apply(90, 100);
    b.Apply(100, 0);
    EXPECT_EQ(b.used(), 0u);
}

TEST(LuaLimitsLogic, NoOverflowOnHugeRequests) {
    MemoryBudget b(100, 10);
    EXPECT_FALSE(b.Allows(0, static_cast<std::size_t>(-1), true));
    b.Apply(0, 5);
    EXPECT_FALSE(b.Allows(5, static_cast<std::size_t>(-1), false));
}

TEST(LuaLimitsLogic, OnlySixtyFourHexDigitsAreAKey) {
    EXPECT_TRUE(IsHexKey64(std::string(64, 'a')));
    EXPECT_TRUE(IsHexKey64("0123456789abcdefABCDEF" + std::string(42, '0')));
    EXPECT_FALSE(IsHexKey64(std::string(63, 'a')));
    EXPECT_FALSE(IsHexKey64(std::string(65, 'a')));
    EXPECT_FALSE(IsHexKey64(std::string(64, 'g')));
    EXPECT_FALSE(IsHexKey64(std::string(63, 'a') + ' '));
    EXPECT_FALSE(IsHexKey64(std::string(63, 'a') + std::string(1, '\0')));
    EXPECT_FALSE(IsHexKey64(""));
}
