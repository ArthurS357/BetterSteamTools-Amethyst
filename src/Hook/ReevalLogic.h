#pragma once

#include <chrono>
#include <cstdint>
#include <set>
#include <unordered_map>
#include <vector>

// Depot-config re-eval queue (ported from upstream 7b4bd63, with R5 fixed).
//
// When the BuildDepotDependency guard (ManifestHookLogic::ShouldRejectEmptyDepotList)
// fails a call, the app is queued here; the SteamUI RunFrame hook drains it and
// fires MarkAppChange(AppInfoOrConfig) so Steam rebuilds the depot config once
// appinfo has settled -- automating the manual "retry download".
//
// Header-only and clock-injected so the throttle/cap rules are unit-testable
// without Steam. NOT thread-safe: Hooks_SteamUI wraps every call in its mutex.
namespace ReevalLogic {

    using Clock = std::chrono::steady_clock;

    // One MarkAppChange burst per kInterval, so each re-eval gets a few seconds
    // of appinfo settling before the guard can re-queue the app.
    inline constexpr auto kInterval    = std::chrono::seconds(3);
    // ponytail: per-app cap of 8 re-evals; a still-unbuildable app (manifest
    // genuinely missing) then stays uninstalled, same as before the port. The
    // counter resets on a usable config (OnSucceeded), after kResetAfter without
    // a re-eval, and on Steam restart (process memory). Upstream never reset it.
    // Upgrade path: surface "gave up on app N" in the UI if users hit the cap.
    inline constexpr int  kMaxAttempts = 8;
    inline constexpr auto kResetAfter  = std::chrono::minutes(10);

    class Queue {
    public:
        // Guard rejected the app's depot list.
        void Push(uint32_t appId) { pending_.insert(appId); }

        // Guard accepted a usable depot list: fresh budget, nothing pending.
        void OnSucceeded(uint32_t appId)
        {
            pending_.erase(appId);
            attempts_.erase(appId);
        }

        // Apps to MarkAppChange now. Empty while throttled (pending kept).
        // Capped apps are dropped; the guard re-queues them if still bad, and
        // they get a new budget once kResetAfter has passed since their last try.
        [[nodiscard]] std::vector<uint32_t> Drain(Clock::time_point now)
        {
            std::vector<uint32_t> fire;
            if (pending_.empty() || (hasFired_ && now - lastFire_ < kInterval))
                return fire;

            for (const uint32_t appId : pending_) {
                auto it = attempts_.find(appId);
                if (it != attempts_.end() && now - it->second.last >= kResetAfter)
                    it->second.count = 0;
                Attempt& a = attempts_[appId];
                if (a.count >= kMaxAttempts) continue;
                ++a.count;
                a.last = now;
                fire.push_back(appId);
            }
            pending_.clear();
            if (!fire.empty()) {
                lastFire_ = now;
                hasFired_ = true;
            }
            return fire;
        }

        [[nodiscard]] int AttemptsFor(uint32_t appId) const
        {
            const auto it = attempts_.find(appId);
            return it == attempts_.end() ? 0 : it->second.count;
        }

    private:
        struct Attempt {
            int               count = 0;
            Clock::time_point last{};
        };
        std::set<uint32_t>                     pending_;
        std::unordered_map<uint32_t, Attempt>  attempts_;
        Clock::time_point                      lastFire_{};
        bool                                   hasFired_ = false;
    };

} // namespace ReevalLogic
