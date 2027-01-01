#pragma once

// Pure rule behind EticketClient's per-app ticket cache. No Windows, no network:
// eticket_cache_logic_test.cpp checks it on its own.

#include <algorithm>
#include <cstdint>
#include <span>

namespace EticketCacheLogic {

    // May tickets minted for `cached` answer a caller that passes `asked`? A game's new nonce
    // needs a new mint (a stale eticket is rejected with 88500012). An empty `asked` is the
    // ownership-ticket path, which has no nonce and must share the eticket's mint so both
    // come from the same account.
    [[nodiscard]] inline bool NonceAllowsReuse(std::span<const std::uint8_t> cached,
                                               std::span<const std::uint8_t> asked) noexcept {
        return asked.empty() || std::ranges::equal(cached, asked);
    }

} // namespace EticketCacheLogic
