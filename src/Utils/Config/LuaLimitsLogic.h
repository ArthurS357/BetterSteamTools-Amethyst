#pragma once

// Pure limits for the Lua sandbox (v1.8.2). No Lua, no Windows: LuaConfig.cpp wires these
// into the interpreter, lua_limits_logic_test.cpp checks them on their own.

#include <algorithm>
#include <cstddef>
#include <string_view>

namespace LuaLimits {

    // Live memory a script may hold. A pack that grows past it gets Lua's "not enough memory"
    // error (catchable with pcall) instead of eating steam.exe's address space.
    inline constexpr std::size_t kMemoryCap = std::size_t{128} << 20;

    // Extra room for LuaConfig's own API calls (lua_newthread, luaL_ref, pushes), which run
    // outside any pcall: an allocation failure there would abort Steam through the panic function.
    inline constexpr std::size_t kHostHeadroom = std::size_t{8} << 20;

    // CPU a single LuaCall may use, HTTP time excluded.
    inline constexpr unsigned kScriptBudgetMs = 5000;

    // Accounting for the allocator behind lua_newstate. Not thread-safe by itself: Lua only
    // allocates while its caller holds g_luaMutex.
    class MemoryBudget {
    public:
        constexpr MemoryBudget(std::size_t cap, std::size_t hostHeadroom) noexcept
            : cap_(cap), headroom_(hostHeadroom) {}

        // May an allocation go from oldSize to newSize? Shrinking and freeing always may.
        // `host` lets our own calls use the headroom above the cap; script work does not.
        [[nodiscard]] constexpr bool Allows(std::size_t oldSize, std::size_t newSize, bool host) const noexcept {
            if (newSize <= oldSize) return true;
            const std::size_t limit = host ? cap_ + headroom_ : cap_;
            return used_ <= limit && newSize - oldSize <= limit - used_;
        }

        // Call once the allocation really happened (realloc can still fail after Allows).
        constexpr void Apply(std::size_t oldSize, std::size_t newSize) noexcept {
            used_ = used_ - std::min(oldSize, used_) + newSize;
        }

        [[nodiscard]] constexpr std::size_t used() const noexcept { return used_; }

    private:
        std::size_t cap_;
        std::size_t headroom_;
        std::size_t used_ = 0;
    };

    // A depot key as addappid takes it: exactly 64 hex digits. Anything else would reach
    // GetDecryptionKey, which turns a bad digit into a zero byte without a word.
    [[nodiscard]] constexpr bool IsHexKey64(std::string_view s) noexcept {
        if (s.size() != 64) return false;
        return std::ranges::all_of(s, [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        });
    }

} // namespace LuaLimits
