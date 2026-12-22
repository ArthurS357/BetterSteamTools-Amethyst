#pragma once

// Pure decisions of Http::Execute's receive loop (v1.8.2), kept apart from WinHTTP so
// http_logic_test.cpp can run them without a network.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace OSTPlatform::Http::Logic {

    // What a log may say about a URL: scheme, host and path. The query and fragment carry
    // keys, tickets and codes, and userinfo carries a password. Text that is not a URL (a
    // provider name) only loses what follows '?' or '#'.
    [[nodiscard]] inline std::string LogUrl(std::string_view url) {
        url = url.substr(0, url.find_first_of("?#"));
        const std::size_t scheme = url.find("://");
        if (scheme == std::string_view::npos) return std::string(url);
        const std::size_t host = scheme + 3;
        const std::size_t at = url.substr(0, url.find('/', host)).rfind('@');
        if (at == std::string_view::npos || at < host) return std::string(url);
        return std::string(url.substr(0, host)).append(url.substr(at + 1));
    }

    // Wall-clock budget for reading one response body. The per-call WinHTTP timeouts only
    // bound a single stalled read: a server dripping a byte every few seconds never trips
    // them and would hold the caller (a Lua script, with g_luaMutex released but its thread
    // parked) forever.
    inline constexpr std::chrono::seconds kTotalReadBudget{30};

    // v1.8.3: a large body gets the time it needs at kMinBytesPerSecond (1 Mbit/s), so a 64 MB
    // manifest still arrives over a 2 Mbit/s line; a caller with a longer per-read timeout gets
    // at least that. Never under 30 s, never over kMaxTotalReadBudget. The default 256 KB cap
    // (http_get/http_post, mirrors) stays at 30 s.
    inline constexpr std::uint64_t kMinBytesPerSecond = 125'000;
    inline constexpr std::chrono::seconds kMaxTotalReadBudget{600};

    [[nodiscard]] constexpr std::chrono::milliseconds TotalReadBudget(std::uint32_t timeoutRecvMs,
                                                                      std::uint32_t maxBodyBytes) noexcept {
        using std::chrono::milliseconds;
        const milliseconds bySize{static_cast<std::int64_t>(maxBodyBytes * 1000ull / kMinBytesPerSecond)};
        const milliseconds wanted = std::max({milliseconds(kTotalReadBudget), milliseconds(timeoutRecvMs), bySize});
        return std::min(wanted, milliseconds(kMaxTotalReadBudget));
    }

    // How many bytes to ask WinHTTP for next. One past the cap on purpose: a body of exactly
    // maxBodyBytes ends cleanly, one byte more proves the body was cut. 0 = stop reading.
    [[nodiscard]] constexpr std::size_t NextReadSize(std::size_t available, std::size_t have,
                                                     std::size_t maxBodyBytes) noexcept {
        if (have > maxBodyBytes) return 0;
        return std::min(available, maxBodyBytes + 1 - have);
    }

    // The body did not fit under the cap: the caller must not treat what it holds as complete.
    [[nodiscard]] constexpr bool ExceededCap(std::size_t have, std::size_t maxBodyBytes) noexcept {
        return have > maxBodyBytes;
    }

    [[nodiscard]] inline bool DeadlinePassed(std::chrono::steady_clock::time_point start,
                                             std::chrono::steady_clock::time_point now,
                                             std::chrono::milliseconds budget = kTotalReadBudget) noexcept {
        return now - start >= budget;
    }

} // namespace OSTPlatform::Http::Logic
