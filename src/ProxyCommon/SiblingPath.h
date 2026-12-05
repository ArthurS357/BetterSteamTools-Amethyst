#pragma once

// Shared by the loader-hijack proxies (dwmapi, xinput1_4): load AmethystTool.dll
// from the proxy's OWN directory by absolute path, never by bare name. A bare
// LoadLibrary("AmethystTool.dll") falls back to the current directory and PATH
// when the file is missing next to steam.exe -- a DLL-hijack vector (R6).
// Header-only: the proxies are standalone DLLs that link nothing of ours.

#include <string>
#include <string_view>

namespace ProxyCommon {

    // modulePath's directory (with its trailing separator) + fileName.
    // Empty when modulePath has no directory part: the caller must not fall
    // back to a bare-name load.
    [[nodiscard]] inline std::wstring SiblingPath(std::wstring_view modulePath,
                                                  std::wstring_view fileName)
    {
        const auto slash = modulePath.find_last_of(L"\\/");
        if (slash == std::wstring_view::npos || fileName.empty()) return {};
        std::wstring out(modulePath.substr(0, slash + 1));
        out.append(fileName);
        return out;
    }

} // namespace ProxyCommon

#ifdef _WIN32
#include <windows.h>

namespace ProxyCommon {

    // LoadLibraryW(<directory of self>\fileName). nullptr on any failure,
    // including a module path that does not fit the buffer (never truncated).
    // Wide API end to end, so a non-ASCII Steam path works.
    // Runs in DllMain: no exception may escape under the loader lock, so an
    // allocation failure is just another nullptr.
    [[nodiscard]] inline HMODULE LoadSiblingDll(HMODULE self, std::wstring_view fileName) noexcept
    {
        try {
            std::wstring modulePath(32768, L'\0');   // NT path limit
            const DWORD n = GetModuleFileNameW(self, modulePath.data(),
                                               static_cast<DWORD>(modulePath.size()));
            if (n == 0 || n >= modulePath.size()) return nullptr;
            modulePath.resize(n);

            const std::wstring path = SiblingPath(modulePath, fileName);
            return path.empty() ? nullptr : LoadLibraryW(path.c_str());
        } catch (...) {
            return nullptr;
        }
    }

} // namespace ProxyCommon
#endif
