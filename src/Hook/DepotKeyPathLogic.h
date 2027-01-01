#pragma once

// Pure parsing behind the ConfigStoreGetBinary hook (Hooks_Decryption.cpp), header-only
// so the unit tests can use it without the hook engine.

#include "Steam/Types.h"

#include <charconv>
#include <cstddef>
#include <optional>
#include <string_view>

namespace DepotKeyPathLogic {

    // ".../<DepotId>\DecryptionKey" -> DepotId; nullopt for any other shape.
    // from_chars, not stoul: this runs inside a Steam hook, where an exception
    // takes the process down.
    [[nodiscard]] inline std::optional<AppId_t> DepotIdFromKeyName(std::string_view name) noexcept {
        const std::size_t last = name.find("\\DecryptionKey");
        if (last == std::string_view::npos || last == 0) return std::nullopt;
        const std::size_t start = name.rfind('\\', last - 1);
        if (start == std::string_view::npos) return std::nullopt;

        const char* const first = name.data() + start + 1;
        const char* const end = name.data() + last;
        AppId_t depotId = 0;
        const auto [parsed, ec] = std::from_chars(first, end, depotId);
        if (ec != std::errc{} || parsed != end) return std::nullopt;
        return depotId;
    }

} // namespace DepotKeyPathLogic
