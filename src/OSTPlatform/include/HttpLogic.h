#pragma once

// Pure decisions of Http::Execute's receive loop (v1.8.2), kept apart from WinHTTP so
// http_logic_test.cpp can run them without a network.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace OSTPlatform::Http::Logic {

    // Wall-clock budget for reading one response body. The per-call WinHTTP timeouts only
    // bound a single stalled read: a server dripping a byte every few seconds never trips
    // them and would hold the caller (a Lua script, with g_luaMutex released but its thread
    // parked) forever.
    inline constexpr std::chrono::seconds kTotalReadBudget{30};

    // Callers that request a longer per-read timeout (e.g. ManifestCache's 60 s cold-origin
    // fetch up to 64 MB) get at least that much total read time; everyone else stays at 30 s.
    [[nodiscard]] constexpr std::chrono::milliseconds TotalReadBudget(std::uint32_t timeoutRecvMs) noexcept {
        const auto floorBudget = std::chrono::duration_cast<std::chrono::milliseconds>(kTotalReadBudget);
        const std::chrono::milliseconds recv{timeoutRecvMs};
        return recv > floorBudget ? recv : floorBudget;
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
