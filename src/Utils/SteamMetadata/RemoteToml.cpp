// L-3: trim <windows.h> and keep its min/max macros out of this TU. Defined
// before ANY include so they also apply if a header pulls windows.h in first.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "RemoteToml.h"
#include "OSTPlatform/include/Encoding.h"
#include "OSTPlatform/include/Http.h"
#include "OSTPlatform/include/HttpLogic.h"
#include "Utils/Config/Config.h"
#include "Utils/Logging/Log.h"
#include "Utils/SteamMetadata/RemoteTomlLogic.h"
#include "Utils/SteamMetadata/SteamDiagnostics.h"

#include <windows.h> // MoveFileExW, GetCurrentThreadId (ReplaceCacheFile)

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace RemoteToml {

namespace {
    // Mirror order and its rationale live in RemoteTomlLogic::kDefaultTemplates.
    static std::vector<std::string> BuildUrlTemplates()
    {
        const std::vector<std::string> configured = Config::GetRemoteUrlTemplates();
        if (configured.empty())
            return { RemoteTomlLogic::kDefaultTemplates.begin(), RemoteTomlLogic::kDefaultTemplates.end() };

        // A configured list REPLACES the built-ins; keep only valid entries.
        std::vector<std::string> out;
        for (const std::string& tmpl : configured) {
            if (RemoteTomlLogic::IsValidTemplate(tmpl))
                out.push_back(tmpl);
            else
                LOG_WARN("RemoteToml: remote.url_template entry missing "
                         "{{channel}}/{{component}}/{{sha256}}, skipping: {}", OSTPlatform::Http::Logic::LogUrl(tmpl));
        }
        if (out.empty())
            LOG_WARN("RemoteToml: no valid remote.url_template entries; remote fetch disabled");
        return out;
    }
} // namespace

Result LoadCached(const Request& request)
{
    namespace fs = std::filesystem;
    Result out;

    // 1. SHA-256 of the DLL.
    const auto hashStart = std::chrono::steady_clock::now();
    out.sha256 = SteamDiagnostics::Sha256Of(request.dllPath);
    [[maybe_unused]] const auto hashMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - hashStart).count();

    if (out.sha256.empty()) {
        LOG_WARN("RemoteToml({}/{}): Sha256OfFile failed for {} ({} ms)",
                 request.channel, request.component, request.dllPath, hashMs);
        return out;
    }
    LOG_INFO("RemoteToml({}/{}): sha256 = {} ({} ms)",
             request.channel, request.component, out.sha256, hashMs);

    // 2. Cache path & dir. request.dllPath is UTF-8 (SteamUIPath/SteamclientPath, built
    // from OSTPlatform::DynamicLibrary::GetCurrentDirectoryPath() in dllmain.cpp), so it
    // goes through Utf8ToPath rather than the ANSI-codepage path(std::string) constructor.
    const fs::path cachePath = CachePathFor(request, out.sha256);
    // Log-only text -- the actual I/O below (fs::exists/ifstream) uses the cachePath
    // fs::path object directly, so this narrowing never touches disk.
    const std::string cachePathText = OSTPlatform::Encoding::PathToUtf8(cachePath);

    // 3. Cache-first (Amethyst fork): a pattern/IPC TOML is keyed by the DLL's exact
    // SHA-256, so a cached entry for this hash is authoritative and never goes stale
    // for this DLL version. Prefer it and skip the network entirely. This keeps
    // startup offline in the common case (nothing changed) and avoids a per-launch
    // request to the upstream mirrors, which would otherwise reveal the installed
    // Steam DLL hash. A remote fetch happens only on a cache miss — e.g. the first
    // run after a Steam update changes the DLL. Point [remote] url_template at your
    // own infra to stay fully independent even on cache misses.
    if (fs::exists(cachePath)) {
        std::ifstream ifs(cachePath, std::ios::binary);
        if (ifs) {
            std::string buf((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
            if (!buf.empty()) {
                LOG_INFO("RemoteToml({}/{}): cache hit {}; skipping remote fetch",
                         request.channel, request.component, cachePathText);
                out.body = std::move(buf);
                out.ok = true;
                out.fromCache = true;
                return out;
            }
            LOG_WARN("RemoteToml({}/{}): cache file empty, will try remote: {}",
                     request.channel, request.component, cachePathText);
        }
    }

    // Miss: ok = false, sha256 set. Whether to walk the mirrors is the caller's call
    // (Fetch does; IPCLoader tries its embedded table first).
    return out;
}

Result FetchOnMiss(const Request& request, const std::string& sha256)
{
    namespace fs = std::filesystem;
    Result out;
    out.sha256 = sha256;

    const fs::path cachePath = CachePathFor(request, sha256);
    const fs::path cacheDir  = cachePath.parent_path();
    const std::string cachePathText = OSTPlatform::Encoding::PathToUtf8(cachePath);

    std::error_code mkdirEc;
    fs::create_directories(cacheDir, mkdirEc);
    if (mkdirEc) {
        LOG_WARN("RemoteToml({}/{}): could not create cache dir {} ({})",
                 request.channel, request.component, OSTPlatform::Encoding::PathToUtf8(cacheDir), mkdirEc.message());
    }

    // 4. Cache miss — try remote (mirror chain; order in RemoteTomlLogic).
    const std::vector<std::string> urls = RemoteTomlLogic::BuildMirrorUrls(
        BuildUrlTemplates(), request.channel, request.component, out.sha256);
    // Mirrors are independent repos with possibly different coverage, so a 404
    // (or any non-200) on one does NOT imply the others lack the file — the walk
    // always falls through to the next mirror.
    std::string lastUrl;
    OSTPlatform::Http::Result http = RemoteTomlLogic::WalkMissMirrors<OSTPlatform::Http::Result>(
        urls,
        [&](const std::string& url, uint32_t resolveMs, uint32_t connectMs,
            uint32_t sendMs, uint32_t recvMs) {
            LOG_INFO("RemoteToml({}/{}): downloading {}",
                     request.channel, request.component, OSTPlatform::Http::Logic::LogUrl(url));
            OSTPlatform::Http::Result r = OSTPlatform::Http::Execute(
                L"GET", url.c_str(), nullptr, 0, nullptr, resolveMs, connectMs, sendMs, recvMs);
            if (!RemoteTomlLogic::IsMirrorHit(r.ok, r.status))
                LOG_WARN("RemoteToml({}/{}): mirror failed ({} ok={} HTTP={})",
                         request.channel, request.component, OSTPlatform::Http::Logic::LogUrl(url), r.ok, r.status);
            return r;
        },
        lastUrl);

    // 5. Remote OK → write cache, return body.
    if (RemoteTomlLogic::IsMirrorHit(http.ok, http.status) && !http.body.empty()) {
        // Atomic: a crash or a full disk must not leave a truncated TOML under this DLL's
        // hash, which the cache-first path would trust on every later start.
        if (ReplaceCacheFile(cachePath, http.body)) {
            LOG_INFO("RemoteToml({}/{}): cached to {}",
                     request.channel, request.component, cachePathText);
        } else {
            LOG_WARN("RemoteToml({}/{}): could not write {}",
                     request.channel, request.component, cachePathText);
        }
        out.body = std::move(http.body);
        out.ok = true;
        return out;
    }

    // 6. Remote failed → fall back to whatever is cached for this exact SHA. Covers
    //    two cases: a cache file that was empty at step 3, and — the reason this
    //    read-back is not redundant — a cache file that existed but could not be
    //    opened at step 3 (e.g. a transient share/lock on Windows: fs::exists() was
    //    true but the ifstream failed to open, so emptiness was never confirmed) yet
    //    is readable now. Recovering a readable non-empty cache keeps startup working
    //    in degraded mode when the network is unavailable.
    if (fs::exists(cachePath)) {
        LOG_WARN("RemoteToml({}/{}): remote failed (last URL {} HTTP {}); "
                 "falling back to local cache {}",
                 request.channel, request.component,
                 lastUrl.empty() ? "<none>" : OSTPlatform::Http::Logic::LogUrl(lastUrl), http.status, cachePathText);

        std::ifstream ifs(cachePath, std::ios::binary);
        if (ifs) {
            std::string buf((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
            if (!buf.empty()) {
                out.body = std::move(buf);
                out.ok = true;
                out.fromCache = true;
                out.cacheFallback = true;
                return out;
            }
            LOG_WARN("RemoteToml({}/{}): cache file empty: {}",
                     request.channel, request.component, cachePathText);
        } else {
            LOG_WARN("RemoteToml({}/{}): could not open cache file: {}",
                     request.channel, request.component, cachePathText);
        }
    }

    // 7. Total failure — caller handles popup / degraded mode.
    LOG_WARN("RemoteToml({}/{}): no source available (last URL: {} HTTP {})",
             request.channel, request.component,
             lastUrl.empty() ? "<none>" : OSTPlatform::Http::Logic::LogUrl(lastUrl), http.status);
    return out;
}

Result Fetch(const Request& request)
{
    Result out = LoadCached(request);
    if (out.ok || out.sha256.empty()) return out;   // hit, or the DLL could not be hashed
    return FetchOnMiss(request, out.sha256);
}

std::filesystem::path CachePathFor(const Request& request, const std::string& sha256)
{
    // request.dllPath is UTF-8 -> Utf8ToPath, never the ANSI path(std::string) ctor.
    const std::filesystem::path steamRoot =
        OSTPlatform::Encoding::Utf8ToPath(request.dllPath).parent_path();
    return steamRoot / "amethysttool" / request.channel / request.component / (sha256 + ".toml");
}

RemoteBody FetchRemoteOnly(const Request& request, const std::string& sha256,
                           uint32_t timeoutMs, uint32_t recvTimeoutMs, bool requireHttps,
                           std::string_view skipBody)
{
    RemoteBody out;
    if (sha256.empty()) return out;

    const std::vector<std::string> urls = RemoteTomlLogic::BuildMirrorUrls(
        BuildUrlTemplates(), request.channel, request.component, sha256);

    for (const std::string& url : urls) {
        if (requireHttps && !RemoteTomlLogic::IsHttpsUrl(url)) {
            LOG_WARN("RemoteToml({}/{}): revalidation skips non-https mirror {}",
                     request.channel, request.component, OSTPlatform::Http::Logic::LogUrl(url));
            continue;
        }
        out.url = url;
        OSTPlatform::Http::Result http = OSTPlatform::Http::Execute(
            L"GET", url.c_str(), nullptr, 0, nullptr,
            timeoutMs, timeoutMs, timeoutMs, recvTimeoutMs);
        if (RemoteTomlLogic::IsMirrorHit(http.ok, http.status) && !http.body.empty()) {
            // A CDN copy can lag the repo by hours (jsDelivr caches branch paths), so
            // a body identical to the caller's cache says nothing: try the next mirror.
            if (!skipBody.empty() && http.body == skipBody) {
                LOG_DEBUG("RemoteToml({}/{}): {} serves the cached body, trying next mirror",
                          request.channel, request.component, OSTPlatform::Http::Logic::LogUrl(url));
                continue;
            }
            out.ok = true;
            out.body = std::move(http.body);
            return out;
        }
        LOG_DEBUG("RemoteToml({}/{}): revalidate mirror miss ({} ok={} HTTP={})",
                  request.channel, request.component, OSTPlatform::Http::Logic::LogUrl(url), http.ok, http.status);
    }
    return out;
}

bool ReplaceCacheFile(const std::filesystem::path& cachePath, const std::string& body)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(cachePath.parent_path(), ec);

    // Temp file beside the target (same volume, so the rename is atomic), named
    // per thread so two writers never share it. Native wide paths throughout.
    const fs::path tmp = fs::path(cachePath).concat(
        L"." + std::to_wstring(::GetCurrentThreadId()) + L".tmp");
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return false;
        ofs.write(body.data(), static_cast<std::streamsize>(body.size()));
        ofs.flush();
        if (!ofs) {
            ofs.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    // WRITE_THROUGH (L-2): the call returns only after the rename is flushed to
    // disk, so a power loss can't leave the directory entry pointing nowhere.
    if (!::MoveFileExW(tmp.c_str(), cachePath.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

} // namespace RemoteToml
