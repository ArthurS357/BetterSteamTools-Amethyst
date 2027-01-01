#include "Utils/Tickets/EticketCacheLogic.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

TEST(EticketCacheLogic, ANewNonceNeedsANewMint) {
    using EticketCacheLogic::NonceAllowsReuse;
    const std::vector<std::uint8_t> first{1, 2, 3}, second{1, 2, 4}, none;

    EXPECT_TRUE(NonceAllowsReuse(first, first));
    EXPECT_FALSE(NonceAllowsReuse(first, second));
    EXPECT_FALSE(NonceAllowsReuse(none, first)) << "minted by the nonce-less ownership path";
    EXPECT_TRUE(NonceAllowsReuse(first, none)) << "the ownership path shares the eticket's mint";
}
