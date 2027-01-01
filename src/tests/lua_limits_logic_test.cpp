// LuaLimits is pure: the allocator accounting and the key check, without a Lua state.
#include "Utils/Config/LuaLimitsLogic.h"

#include <gtest/gtest.h>

#include <climits>
#include <cstddef>
#include <string>

using LuaLimits::IsHexKey64;
using LuaLimits::MemoryBudget;
using LuaLimits::StagedBudget;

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

TEST(LuaLimitsLogic, StagedBudgetCapsOpsAndCopiedBytesWithoutOverflow) {
    StagedBudget byOps(2, 100, 0);
    EXPECT_TRUE(byOps.TryAdd(10));
    EXPECT_TRUE(byOps.TryAdd(10));
    EXPECT_FALSE(byOps.TryAdd(0));
    EXPECT_EQ(byOps.ops(), 2u);
    EXPECT_EQ(byOps.bytes(), 20u);

    StagedBudget byBytes(100, 16, 0);
    EXPECT_TRUE(byBytes.TryAdd(10));
    EXPECT_FALSE(byBytes.TryAdd(7));
    EXPECT_TRUE(byBytes.TryAdd(6));
    EXPECT_EQ(byBytes.ops(), 2u);
    EXPECT_EQ(byBytes.bytes(), 16u);
    EXPECT_FALSE(byBytes.TryAdd(static_cast<std::size_t>(-1)));
}

// v1.8.3 (P-2): every op costs its fixed overhead too, so ops without strings run into the
// byte cap long before kMaxStagedOps.
TEST(LuaLimitsLogic, StagedBudgetCountsAFixedCostPerOp) {
    StagedBudget budget(100, 200, 64);
    EXPECT_TRUE(budget.TryAdd(0));
    EXPECT_TRUE(budget.TryAdd(10));
    EXPECT_EQ(budget.bytes(), 138u);
    EXPECT_FALSE(budget.TryAdd(0)) << "138 + 64 > 200";
    EXPECT_EQ(budget.ops(), 2u);
    EXPECT_FALSE(StagedBudget(100, 200, 64).TryAdd(static_cast<std::size_t>(-1) - 10)) << "overflow";

    StagedBudget defaults;
    std::size_t accepted = 0;
    while (defaults.TryAdd(0)) ++accepted;
    EXPECT_EQ(accepted, LuaLimits::kMaxStagedBytes / LuaLimits::kStagedOpOverheadBytes);
}

TEST(LuaLimitsLogic, TableMoveLengthIsBoundedWithoutOverflow) {
    constexpr long long kMax = LuaLimits::kMaxTableMove;
    EXPECT_FALSE(LuaLimits::TableMoveTooLong(1, 0));
    EXPECT_FALSE(LuaLimits::TableMoveTooLong(1, kMax));
    EXPECT_TRUE(LuaLimits::TableMoveTooLong(1, kMax + 1));
    EXPECT_TRUE(LuaLimits::TableMoveTooLong(LLONG_MIN, LLONG_MAX));
    EXPECT_FALSE(LuaLimits::TableMoveTooLong(LLONG_MAX, LLONG_MIN));
}
