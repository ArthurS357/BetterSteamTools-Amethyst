#pragma once

#include <cstddef>
#include <cstdint>

// CheckAppOwnership does not read the injected package's AppIdVec. It reads a
// separate appId -> license index in CUser that Steam rebuilds only from its own
// RunFrame, and only when CUser's "rebuild index" flag is set. MarkLicenseAsChanged
// never sets that flag; Steam's handler for its "appinfo update finished" callback
// does, whenever the update reports at least one app. Calling that handler with
// appsUpdated = 1 is the whole trigger: it stores the flags and returns, and the
// rebuild then runs on Steam's own thread. RE notes (handler RVA, CUser flags):
//   669fa08e    0xA10BC0  one 16-bit store: +0x22A0 = 0x0101 (22A0 run, 22A1 rebuild)
//   11.36.18.21 0xAD6260  two byte stores: +0x2408 (rebuild), then +0x23F8 (run)
namespace IndexRebuildLogic {

    // The upstream pattern TOML does not list the handler, so its signature lives here.
    // It must match exactly once in steamclient64. It stops at the `ret` of the "nothing
    // updated" path, the last bytes both builds share.
    //
    //   669fa08e     ... 75 12 ... 75 09 ... 74 11 C6 81 <run> 01 C3
    //                66 C7 81 <run> 01 01 C3
    //   11.36.18.21  83 7A 04 00 77 29 83 7A 08 00 77 23 80 B9 9D 23 00 00 00 75 21
    //                80 B9 9E 23 00 00 00 75 18 83 B9 38 26 00 00 00 74 16
    //                C6 81 F8 23 00 00 01 C3
    //                C6 81 08 24 00 00 01 C6 81 F8 23 00 00 01 C3
    //
    // Wildcards: the four 32-bit CUser field offsets (they move between builds), and the
    // jne / je distances, which jump over the "apps updated" stores and so follow their
    // size. The two `ja` distances stay literal: they only span bytes matched here.
    inline constexpr const char* kOnAppInfoUpdatedSig =
        "83 7A 04 00 77 29 83 7A 08 00 77 23 80 B9 ?? ?? ?? ?? 00 75 ?? 80 B9 ?? ?? ?? ?? 00 "
        "75 ?? 83 B9 ?? ?? ?? ?? 00 74 ?? C6 81 ?? ?? ?? ?? 01 C3";

    // Payload of that callback as the handler reads it (rdx+0 / +4 / +8).
    struct AppInfoUpdateMsg {
        uint32_t result;
        uint32_t appsUpdated;
        uint32_t packagesUpdated;
    };
    static_assert(sizeof(AppInfoUpdateMsg) == 12);
    static_assert(offsetof(AppInfoUpdateMsg, appsUpdated) == 4);
    static_assert(offsetof(AppInfoUpdateMsg, packagesUpdated) == 8);

    // result = OK, one app updated: the branch that sets both flags.
    inline constexpr AppInfoUpdateMsg kRebuildMsg{1, 1, 0};

    // Steam's own license-change order: mark the package, then raise the flags.
    template <class Mark, class Trigger>
    bool MarkAndRequestRebuild(void* user, Mark mark, Trigger trigger) {
        if (!user) return false;
        mark(user);
        AppInfoUpdateMsg msg = kRebuildMsg;
        trigger(user, &msg);
        return true;
    }

} // namespace IndexRebuildLogic
