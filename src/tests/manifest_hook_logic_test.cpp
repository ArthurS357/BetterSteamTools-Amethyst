// Unit tests for ManifestHookLogic -- the pure predicates behind the hooks in
// Hooks_Manifest.cpp (see Hook/ManifestHookLogic.h), extracted so they are
// testable without the hook engine, LuaConfig or a live Steam.

#include "Hook/ManifestHookLogic.h"

#include <gtest/gtest.h>

#include <cstdint>

using ManifestHookLogic::CountUsableDepots;
using ManifestHookLogic::ShouldPreseedOnManifestLoad;
using ManifestHookLogic::ShouldRejectEmptyDepotList;

namespace {

    constexpr uint32_t kLuaApp = 3768760;   // seen locally finishing with "0 mounted depots"

    // ── BuildDepotDependency empty-list guard ────────────────────────────

    TEST(ManifestHookLogicTest, RejectsEmptyOrMissingOwnListForLuaApp) {
        EXPECT_TRUE(ShouldRejectEmptyDepotList(kLuaApp, /*hasOwnList=*/true,  0, /*lua=*/true));
        EXPECT_TRUE(ShouldRejectEmptyDepotList(kLuaApp, /*hasOwnList=*/false, 0, /*lua=*/true));
    }

    // False-positive guard: a healthy lua app, and a non-lua app that genuinely
    // has no depots, must both go through untouched.
    TEST(ManifestHookLogicTest, LeavesNonEmptyListsAndNonLuaAppsAlone) {
        EXPECT_FALSE(ShouldRejectEmptyDepotList(kLuaApp, true, 1, /*lua=*/true));
        EXPECT_FALSE(ShouldRejectEmptyDepotList(kLuaApp, true, 0, /*lua=*/false));
        EXPECT_FALSE(ShouldRejectEmptyDepotList(kLuaApp, false, 0, /*lua=*/false));
    }

    TEST(ManifestHookLogicTest, NeverRejectsAppIdZero) {
        EXPECT_FALSE(ShouldRejectEmptyDepotList(0, true, 0, /*lua=*/true));
    }

    // ── Zero-gid rows (upstream 7b4bd63) ────────────────────────────

    struct Row { uint32_t DepotId; uint64_t ManifestGid; };

    constexpr auto kNoPins = [](uint32_t) { return false; };

    TEST(ManifestHookLogicTest, CountsOnlyRowsWithAManifest) {
        const Row rows[] = { {1, 0}, {2, 0x11}, {3, 0}, {4, 0x22} };
        EXPECT_EQ(CountUsableDepots(rows, 4, kNoPins), 2u);
        EXPECT_EQ(CountUsableDepots(rows, 1, kNoPins), 0u);
        EXPECT_EQ(CountUsableDepots(rows, 0, kNoPins), 0u);
        EXPECT_EQ(CountUsableDepots(static_cast<const Row*>(nullptr), 5, kNoPins), 0u);
    }

    // Rows present but every gid 0: as useless as no row, so rejected.
    TEST(ManifestHookLogicTest, RejectsListWhoseRowsAllLackAManifest) {
        const Row rows[] = { {1, 0}, {2, 0}, {3, 0} };
        EXPECT_TRUE(ShouldRejectEmptyDepotList(kLuaApp, true, CountUsableDepots(rows, 3, kNoPins), /*lua=*/true));
    }

    // One depot without a manifest on this branch is normal: a set with any
    // real gid must still go through, or the app could never install.
    TEST(ManifestHookLogicTest, AcceptsMixedListWithAtLeastOneManifest) {
        const Row rows[] = { {1, 0}, {2, 0x1234}, {3, 0} };
        EXPECT_FALSE(ShouldRejectEmptyDepotList(kLuaApp, true, CountUsableDepots(rows, 3, kNoPins), /*lua=*/true));
    }

    // Regression guard (review #1): all gids 0 but a lua pins the depots. The
    // override pass fills the gids in after the guard, so v1.7.0 installed this
    // app; the zero-gid guard must not start rejecting it.
    TEST(ManifestHookLogicTest, AcceptsAllZeroListWhenTheDepotsArePinned) {
        const Row rows[] = { {3768761, 0}, {3768762, 0} };
        const auto pinned = [](uint32_t depot) { return depot == 3768761 || depot == 3768762; };
        EXPECT_EQ(CountUsableDepots(rows, 2, pinned), 2u);
        EXPECT_FALSE(ShouldRejectEmptyDepotList(kLuaApp, true, CountUsableDepots(rows, 2, pinned), /*lua=*/true));

        const auto onePinned = [](uint32_t depot) { return depot == 3768762; };
        EXPECT_EQ(CountUsableDepots(rows, 2, onePinned), 1u);
    }

    static_assert(CountUsableDepots(static_cast<const Row*>(nullptr), 0, kNoPins) == 0);

    // ── YldLoadDepotManifest pre-seed gate ───────────────────────────

    constexpr uint32_t kDepot = 3768761;
    constexpr uint64_t kGid   = 0x1234'5678'9ABC'DEF0ull;

    // Phase B regression: without [cache] url nothing may reach the network,
    // whatever the lua state -- pinned, declared, unowned, all of it.
    TEST(ManifestHookLogicTest, PreseedNeverFiresWithoutCacheUrl) {
        for (const bool pinned : { false, true })
            for (const bool lua : { false, true })
                for (const bool owned : { false, true })
                    EXPECT_FALSE(ShouldPreseedOnManifestLoad(/*cacheConfigured=*/false, kDepot, kGid, pinned, lua, owned))
                        << "pinned=" << pinned << " lua=" << lua << " owned=" << owned;
    }

    TEST(ManifestHookLogicTest, PreseedsLuaDeclaredUnownedDepot) {
        EXPECT_TRUE(ShouldPreseedOnManifestLoad(true, kDepot, kGid, /*pinned=*/false, /*luaDeclaresDepot=*/true, /*owned=*/false));
    }

    // A pin states the gid Steam will request; it is pre-seeded even when owned
    // (same policy as the PreseedDepots sweep it replaces).
    TEST(ManifestHookLogicTest, PreseedsPinnedDepotEvenWhenOwned) {
        EXPECT_TRUE(ShouldPreseedOnManifestLoad(true, kDepot, kGid, /*pinned=*/true, /*luaDeclaresDepot=*/true,  /*owned=*/true));
        EXPECT_TRUE(ShouldPreseedOnManifestLoad(true, kDepot, kGid, /*pinned=*/true, /*luaDeclaresDepot=*/false, /*owned=*/false));
    }

    // Owned, unpinned content gets working request codes from Steam itself.
    TEST(ManifestHookLogicTest, LeavesOwnedOrNonLuaDepotsToSteam) {
        EXPECT_FALSE(ShouldPreseedOnManifestLoad(true, kDepot, kGid, false, /*luaDeclaresDepot=*/true,  /*owned=*/true));
        EXPECT_FALSE(ShouldPreseedOnManifestLoad(true, kDepot, kGid, false, /*luaDeclaresDepot=*/false, /*owned=*/false));
    }

    TEST(ManifestHookLogicTest, PreseedRejectsZeroDepotOrGid) {
        EXPECT_FALSE(ShouldPreseedOnManifestLoad(true, 0, kGid, true, true, false));
        EXPECT_FALSE(ShouldPreseedOnManifestLoad(true, kDepot, 0, true, true, false));
    }

} // namespace
