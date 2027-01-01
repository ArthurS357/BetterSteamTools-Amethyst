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

    // Bounds for operations staged by a single ParseFile run (outside LimitedAlloc).
    inline constexpr std::size_t kMaxStagedOps = std::size_t{1} << 20;
    inline constexpr std::size_t kMaxStagedBytes = std::size_t{16} << 20;

    // v1.8.3: what one staged op costs the host besides its strings (a std::function in the
    // vector is 64 bytes on MSVC x64), counted against kMaxStagedBytes. Without it a flood of
    // string-less ops (addtoken, forcedenuvo) reached kMaxStagedOps x 64 B = 64 MB.
    inline constexpr std::size_t kStagedOpOverheadBytes = 64;

    // Tracks count and bytes (copied strings plus the per-op overhead) staged during one
    // ParseFile run.
    class StagedBudget {
    public:
        constexpr StagedBudget(std::size_t maxOps = kMaxStagedOps,
                               std::size_t maxBytes = kMaxStagedBytes,
                               std::size_t perOpBytes = kStagedOpOverheadBytes) noexcept
            : maxOps_(maxOps), maxBytes_(maxBytes), perOpBytes_(perOpBytes) {}

        [[nodiscard]] constexpr bool TryAdd(std::size_t payloadBytes) noexcept {
            if (ops_ >= maxOps_) return false;
            if (payloadBytes > maxBytes_ || perOpBytes_ > maxBytes_ - payloadBytes) return false;
            const std::size_t cost = payloadBytes + perOpBytes_;
            if (bytes_ > maxBytes_ - cost) return false;
            ++ops_;
            bytes_ += cost;
            return true;
        }

        [[nodiscard]] constexpr std::size_t ops() const noexcept { return ops_; }
        [[nodiscard]] constexpr std::size_t bytes() const noexcept { return bytes_; }

    private:
        std::size_t maxOps_;
        std::size_t maxBytes_;
        std::size_t perOpBytes_;
        std::size_t ops_ = 0;
        std::size_t bytes_ = 0;
    };

    // table.move(a, first, last, t) loops once per element in C, out of the count hook's reach.
    inline constexpr long long kMaxTableMove = 1LL << 20;

    [[nodiscard]] constexpr bool TableMoveTooLong(long long first, long long last) noexcept {
        if (last < first) return false;
        // Unsigned: last - first cannot overflow, whatever the two integers are.
        return static_cast<unsigned long long>(last) - static_cast<unsigned long long>(first)
               >= static_cast<unsigned long long>(kMaxTableMove);
    }

    // A depot key as addappid takes it: exactly 64 hex digits. Anything else would reach
    // GetDecryptionKey, which turns a bad digit into a zero byte without a word.
    [[nodiscard]] constexpr bool IsHexKey64(std::string_view s) noexcept {
        if (s.size() != 64) return false;
        return std::ranges::all_of(s, [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        });
    }

} // namespace LuaLimits
