// Http::Execute's receive-loop decisions (v1.8.2), without WinHTTP: how much to read next,
// when the cap proves the body was cut, when the 30 s budget is gone.
#include "OSTPlatform/include/HttpLogic.h"

#include <gtest/gtest.h>

using namespace std::chrono_literals;
using namespace OSTPlatform::Http::Logic;

TEST(HttpLogic, ReadsEverythingAvailableWhileUnderTheCap) {
    EXPECT_EQ(NextReadSize(100, 0, 1000), 100u);
    EXPECT_EQ(NextReadSize(100, 800, 1000), 100u);
}

TEST(HttpLogic, AsksForOneByteMorePastTheCapSoATruncationIsProvable) {
    EXPECT_EQ(NextReadSize(500, 800, 1000), 201u) << "cap + 1 - have";
    EXPECT_EQ(NextReadSize(500, 1000, 1000), 1u) << "full at the cap: one probe byte";
    EXPECT_EQ(NextReadSize(500, 1001, 1000), 0u);
}

TEST(HttpLogic, ABodyOfExactlyTheCapIsNotTruncated) {
    EXPECT_FALSE(ExceededCap(1000, 1000));
    EXPECT_TRUE(ExceededCap(1001, 1000));
    EXPECT_FALSE(ExceededCap(0, 0));
    EXPECT_TRUE(ExceededCap(1, 0));
}

TEST(HttpLogic, NoOverflowWithTheLargestCap) {
    const std::size_t cap = 0xFFFFFFFFu;
    EXPECT_EQ(NextReadSize(65536, 0, cap), 65536u);
    EXPECT_EQ(NextReadSize(65536, cap, cap), 1u);
}

TEST(HttpLogic, TheReadBudgetIsThirtySeconds) {
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(DeadlinePassed(t0, t0));
    EXPECT_FALSE(DeadlinePassed(t0, t0 + 29s));
    EXPECT_TRUE(DeadlinePassed(t0, t0 + 30s));
    EXPECT_TRUE(DeadlinePassed(t0, t0 + 31s));
    EXPECT_TRUE(DeadlinePassed(t0, t0 + 2s, 1s));
}

TEST(HttpLogic, TotalReadBudgetFloorsAtThirtySecondsAndHonorsLargerRecvTimeout) {
    constexpr std::uint32_t kDefaultCap = 256 * 1024;   // http_get/http_post, mirrors
    EXPECT_EQ(TotalReadBudget(0, kDefaultCap), 30s);
    EXPECT_EQ(TotalReadBudget(10000, kDefaultCap), 30s);
    EXPECT_EQ(TotalReadBudget(30000, kDefaultCap), 30s);
    EXPECT_EQ(TotalReadBudget(60000, kDefaultCap), 60s);
}

// v1.8.2 regression: ManifestCache (64 MB cap, 60 s recv) got 60 s in total, so a 19 MB
// manifest failed under ~2.5 Mbit/s and a 64 MB one under ~8.9 Mbit/s.
TEST(HttpLogic, TotalReadBudgetLetsALargeBodyArriveOverASlowLine) {
    constexpr std::uint32_t kMb = 1024 * 1024;
    const auto secondsAt = [](std::uint64_t bytes, std::uint64_t bitsPerSecond) {
        return std::chrono::milliseconds(bytes * 8 * 1000 / bitsPerSecond);
    };
    for (const std::uint32_t size : {19 * kMb, 32 * kMb, 64 * kMb}) {
        const auto budget = TotalReadBudget(60000, 64 * kMb);
        EXPECT_GT(budget, secondsAt(size, 2'000'000)) << size;
        EXPECT_GT(budget, secondsAt(size, 8'000'000)) << size;
    }
}

TEST(HttpLogic, TotalReadBudgetIsCapped) {
    EXPECT_EQ(TotalReadBudget(0xFFFFFFFFu, 256 * 1024), kMaxTotalReadBudget);
    EXPECT_EQ(TotalReadBudget(0, 0xFFFFFFFFu), kMaxTotalReadBudget);
}

// Every URL a log prints goes through LogUrl: nothing after '?' or '#', no userinfo.
// The values below are made up.
TEST(HttpLogicLogUrl, DropsQueryFragmentAndUserinfo) {
    EXPECT_EQ(LogUrl("https://host.example/a/b?key=FAKEKEY&ticket=FAKETICKET"), "https://host.example/a/b");
    EXPECT_EQ(LogUrl("https://host.example/a#code=FAKECODE"), "https://host.example/a");
    EXPECT_EQ(LogUrl("http://user:FAKEPASS@host.example:8080/p"), "http://host.example:8080/p");
    EXPECT_EQ(LogUrl("https://user:p@FAKEPASS@host.example"), "https://host.example");
    EXPECT_EQ(LogUrl("https://host.example?token=FAKETOKEN"), "https://host.example");
}

TEST(HttpLogicLogUrl, KeepsWhatCarriesNoSecret) {
    EXPECT_EQ(LogUrl("https://host.example/pattern/steamui/abc.toml"),
              "https://host.example/pattern/steamui/abc.toml");
    EXPECT_EQ(LogUrl("https://host.example/users/a@b"), "https://host.example/users/a@b");
    EXPECT_EQ(LogUrl("opensteamtool"), "opensteamtool") << "a manifest.url provider name";
    EXPECT_EQ(LogUrl(""), "");
}
