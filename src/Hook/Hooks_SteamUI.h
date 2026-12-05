#pragma once

#include "dllmain.h"

// Hooks targeting steamui.dll:

namespace Hooks_SteamUI {
    void Install();
    void Uninstall();

    // Queues an appId for removal from the library UI
    void QueueRemoval(AppId_t appId);
    // Cancels a queued removal when the app is added again before the UI drains it.
    void CancelRemoval(AppId_t appId);

    // Depot-config re-eval (ReevalLogic.h): the BuildDepotDependency guard
    // queues an app whose depot list came back unusable; the UI thread fires
    // MarkAppChange for it, throttled and capped. ReevalSucceeded resets the
    // app's budget once a usable list lands. Safe from any thread.
    void QueueReeval(AppId_t appId);
    void ReevalSucceeded(AppId_t appId);
}
