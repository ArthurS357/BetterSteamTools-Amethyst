// Unit tests for ReevalLogic -- the depot-config re-eval queue behind
// Hooks_SteamUI (see Hook/ReevalLogic.h): 3 s throttle, 8-attempt cap, and the
// R5 resets (usable config, 10 min idle) upstream 7b4bd63 did not have.

#include "Hook/ReevalLogic.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <vector>

using ReevalLogic::Clock;
using ReevalLogic::Queue;
using ReevalLogic::kInterval;
using ReevalLogic::kMaxAttempts;
using ReevalLogic::kResetAfter;
using namespace std::chrono_literals;

namespace {

    constexpr uint32_t kApp  = 3293260;   // upstream's observed nCount 1 -> 0 -> 1 app
    constexpr uint32_t kApp2 = 3768760;

    const Clock::time_point t0 = Clock::time_point{} + 1h;

    using Ids = std::vector<uint32_t>;

    TEST(ReevalLogicTest, EmptyQueueFiresNothing) {
        Queue q;
        EXPECT_TRUE(q.Drain(t0).empty());
    }

    TEST(ReevalLogicTest, FirstDrainFiresEveryPendingAppOnce) {
        Queue q;
        q.Push(kApp);
        q.Push(kApp2);
        q.Push(kApp);   // duplicate collapses
        EXPECT_EQ(q.Drain(t0), (Ids{ kApp, kApp2 }));
        EXPECT_TRUE(q.Drain(t0 + kInterval).empty()) << "queue is cleared after firing";
    }

    // 3 s throttle: a re-queue inside the window waits, and is not lost.
    TEST(ReevalLogicTest, ThrottlesToOneBurstPerInterval) {
        Queue q;
        q.Push(kApp);
        ASSERT_EQ(q.Drain(t0), Ids{ kApp });

        q.Push(kApp);
        EXPECT_TRUE(q.Drain(t0 + 1s).empty());
        EXPECT_TRUE(q.Drain(t0 + kInterval - 1ms).empty());
        EXPECT_EQ(q.Drain(t0 + kInterval), Ids{ kApp });
        EXPECT_EQ(q.AttemptsFor(kApp), 2);
    }

    // 8-attempt cap: a persistently bad app stops being re-evaluated.
    TEST(ReevalLogicTest, StopsAfterMaxAttempts) {
        Queue q;
        auto now = t0;
        for (int i = 0; i < kMaxAttempts; ++i, now += kInterval) {
            q.Push(kApp);
            ASSERT_EQ(q.Drain(now), Ids{ kApp }) << "attempt " << i + 1;
        }
        q.Push(kApp);
        EXPECT_TRUE(q.Drain(now).empty());
        EXPECT_EQ(q.AttemptsFor(kApp), kMaxAttempts);

        // A capped app does not starve the others.
        q.Push(kApp);
        q.Push(kApp2);
        EXPECT_EQ(q.Drain(now + kInterval), Ids{ kApp2 });
    }

    // R5: a usable config resets the budget.
    TEST(ReevalLogicTest, SuccessResetsBudgetAndDropsPending) {
        Queue q;
        auto now = t0;
        for (int i = 0; i < kMaxAttempts; ++i, now += kInterval) {
            q.Push(kApp);
            ASSERT_FALSE(q.Drain(now).empty());
        }
        q.Push(kApp);
        q.OnSucceeded(kApp);
        EXPECT_EQ(q.AttemptsFor(kApp), 0);
        EXPECT_TRUE(q.Drain(now).empty()) << "pending entry dropped on success";

        q.Push(kApp);
        EXPECT_EQ(q.Drain(now + kInterval), Ids{ kApp });
    }

    // R5: a capped app gets a fresh budget after kResetAfter without a re-eval.
    TEST(ReevalLogicTest, IdleTimeoutResetsCappedApp) {
        Queue q;
        auto now = t0;
        for (int i = 0; i < kMaxAttempts; ++i, now += kInterval) {
            q.Push(kApp);
            ASSERT_FALSE(q.Drain(now).empty());
        }
        const auto lastTry = now - kInterval;

        q.Push(kApp);
        EXPECT_TRUE(q.Drain(lastTry + kResetAfter - 1s).empty());

        q.Push(kApp);
        EXPECT_EQ(q.Drain(lastTry + kResetAfter), Ids{ kApp });
        EXPECT_EQ(q.AttemptsFor(kApp), 1);
    }

} // namespace
