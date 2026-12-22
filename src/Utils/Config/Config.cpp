#include "Config.h"
#include "OSTPlatform/include/Encoding.h"
#include "OSTPlatform/include/Http.h"
#include "OSTPlatform/include/HttpLogic.h"
#include "Utils/Config/DonateConfigLogic.h"
#include "Utils/Logging/Log.h"
#include "Utils/SteamMetadata/ManifestClient.h"
#include "Utils/SteamMetadata/ManifestUrlLogic.h"

#include <toml++/toml.hpp>

#include <algorithm>
#include <filesystem>
#include <mutex>

namespace Config {
namespace {

    struct Snapshot {
        std::string manifestProvider = std::string(ManifestUrlLogic::kDefaultProviderName);
        // Empty = use manifestProvider's built-in URL. See ManifestClient::SetUrlTemplateOverride.
        std::string manifestUrlTemplate;
        // [manifest] failover. On by default: when the configured provider fails the
        // request code is fetched from the next one (ManifestFailoverLogic.h). The
        // only extra data sent is the manifest gid (and depot id), to that next
        // provider, and only after the first one failed. false = single provider.
        bool manifestFailover = true;
        ManifestTimeouts manifestTimeouts;
        LogLevel logLevel = LogLevel::Debug;
        std::string logDir;
        std::vector<std::string> luaPaths;
        std::vector<std::string> remoteUrlTemplates;
        // revalidate = true by default:
        // - Only triggers when a required pattern is missing from a cached TOML
        //   (the same condition that already shows the "Missing Signatures" popup).
        // - The only data sent is the DLL SHA-256 and component name, which are
        //   already sent when the cache is empty (first run, after Steam update).
        // - Rate-limited to one attempt per 24h per file.
        // - Fails silently: if the network is down, the current cache is used.
        // - Can be disabled with [remote] revalidate = false.
        // (Also gates re-downloading a cached TOML that no longer parses -- the
        // same request as a cache miss. Full rationale: Config.h, PatternRefreshLogic.h.)
        bool remoteRevalidate = true;
        // Empty = OSTPlatform::Http::kDefaultUserAgent ("OpenSteamTool/1.0").
        std::string httpUserAgent;
        // Privacy/independence default (Amethyst fork): OFF.
        //  - statsEnableApi: when true, queries https://stats.opensteamtool.com/{appid}
        //    (upstream telemetry that reveals which apps are launched). Opt-in only.
        bool statsEnableApi = false;
        std::vector<InjectDll> injectDlls;
        CloudSettings cloud;
        // Empty = ManifestCache disabled entirely (no request ever made).
        std::string cacheUrl;
        // enabled=false (struct default) = ManifestDonor disabled entirely:
        // no wanted-list GET, no passive capture, no submit POST.
        DonateSettings donate;
        // [compatibility] denuvo_aliases -- false = no alias files are written.
        bool compatDenuvoAliases = false;
        // [shadow] record -- false = the pattern fingerprint recorder never runs.
        bool shadowRecord = false;
        // [shadow] auto_migrate -- false = no runtime pattern migration, ever.
        bool shadowAutoMigrate = true;
    };

    std::mutex g_mutex;
    bool g_loadedOnce = false;

    const char* ToString(LogLevel level) {
        switch (level) {
        case LogLevel::Trace: return "trace";
        case LogLevel::Debug: return "debug";
        case LogLevel::Info:  return "info";
        case LogLevel::Warn:  return "warn";
        case LogLevel::Error: return "error";
        }
        return "???";
    }

    Snapshot MakeDefaultSnapshot(const std::string& configPath) {
        Snapshot snapshot;
        // configPath is UTF-8 (built from OSTPlatform::DynamicLibrary::GetCurrentDirectoryPath()
        // in dllmain.cpp); std::filesystem::path(std::string) would decode it via the host's
        // ANSI codepage on MSVC, mangling any non-ASCII Steam install path. logDir stays
        // .string() (ANSI codepage) on purpose: it flows into Log.cpp's spdlog file sinks,
        // which open files by narrow name without UTF-8 awareness (no SPDLOG_WCHAR_FILENAMES),
        // so it must match the codepage those sinks expect -- only the decode of configPath
        // itself needed fixing.
        std::filesystem::path p = OSTPlatform::Encoding::Utf8ToPath(configPath);
        snapshot.logDir = (p.parent_path() / "amethysttool").string();
        return snapshot;
    }

    void ApplySnapshot(const Snapshot& snapshot) {
        manifestTimeoutResolve = snapshot.manifestTimeouts.resolve;
        manifestTimeoutConnect = snapshot.manifestTimeouts.connect;
        manifestTimeoutSend    = snapshot.manifestTimeouts.send;
        manifestTimeoutRecv    = snapshot.manifestTimeouts.recv;
        logLevel               = snapshot.logLevel;
        logDir                 = snapshot.logDir;
        luaPaths               = snapshot.luaPaths;
        remoteUrlTemplates     = snapshot.remoteUrlTemplates;
        remoteRevalidate       = snapshot.remoteRevalidate;
        httpUserAgent          = snapshot.httpUserAgent;
        statsEnableApi         = snapshot.statsEnableApi;
        injectDlls             = snapshot.injectDlls;
        cloudEnabled           = snapshot.cloud.enabled;
        cloudLibrary           = snapshot.cloud.library;
        cacheUrl               = snapshot.cacheUrl;
        donate                 = snapshot.donate;
        compatDenuvoAliases    = snapshot.compatDenuvoAliases;
        shadowRecord           = snapshot.shadowRecord;
        shadowAutoMigrate      = snapshot.shadowAutoMigrate;
    }

    void ApplyManifestProvider(const std::string& provider) {
        if (!ManifestClient::SetProvider(provider)) {
            LOG_WARN("Unknown manifest.url \"{}\", keeping default", OSTPlatform::Http::Logic::LogUrl(provider));
            ManifestClient::SetProvider(ManifestUrlLogic::kDefaultProviderName);
        }
    }

    void ApplyHttpUserAgent(const std::string& userAgent) {
        if (userAgent.empty()) {
            OSTPlatform::Http::SetUserAgent(nullptr);
            return;
        }
        const std::wstring wide = OSTPlatform::Encoding::Utf8ToWide(userAgent);
        OSTPlatform::Http::SetUserAgent(wide.c_str());
    }

    LoadResult ApplySnapshotLocked(const Snapshot& snapshot) {
        std::lock_guard lock(g_mutex);
        LoadResult result;
        result.luaPathsChanged = luaPaths != snapshot.luaPaths;
        ApplySnapshot(snapshot);
        g_loadedOnce = true;
        result.applied = true;
        return result;
    }

} // namespace

    LoadResult Load(const std::string& configPath) {
        Snapshot snapshot = MakeDefaultSnapshot(configPath);
        if (!std::filesystem::exists(OSTPlatform::Encoding::Utf8ToPath(configPath))) {
            LOG_INFO("Config file not found, using defaults");
            ApplyManifestProvider(snapshot.manifestProvider);
            ManifestClient::SetUrlTemplateOverride(snapshot.manifestUrlTemplate);
            ManifestClient::SetFailoverEnabled(snapshot.manifestFailover);
            ApplyHttpUserAgent(snapshot.httpUserAgent);
            LoadResult result = ApplySnapshotLocked(snapshot);
            LOG_INFO("Config loaded: manifest.url={} log.level={} lua.paths={} stats.enable_api={} remote.url_templates={}",
                     ManifestClient::ActiveProviderName(),
                     ToString(GetLogLevel()),
                     (uint32_t)GetLuaPaths().size(),
                     GetStatsEnableApi(),
                     (uint32_t)GetRemoteUrlTemplates().size());
            return result;
        }

        try {
            auto tbl = toml::parse_file(configPath);

            // [manifest]
            if (auto manifest = tbl["manifest"].as_table()) {
                if (auto val = (*manifest)["url"].value<std::string>()) {
                    snapshot.manifestProvider = *val;
                }
                // Independent of `url` above: when set (and containing "{gid}"), this
                // overrides the built-in provider table entirely. Empty (the default)
                // leaves the `url`-selected provider in effect -- see
                // ManifestClient::SetUrlTemplateOverride.
                if (auto val = (*manifest)["url_template"].value<std::string>()) {
                    snapshot.manifestUrlTemplate = *val;
                }
                // A non-boolean value is ignored and the default (true) stays.
                if (auto val = (*manifest)["failover"].value<bool>()) {
                    snapshot.manifestFailover = *val;
                }
                // v1.8.3: clamped to 0-600000, so a negative value cannot wrap to ~49 days.
                // 0 keeps its meaning (no limit; ManifestFailoverLogic::CapTimeouts bounds it).
                const auto readTimeout = [&](const char* key, uint32_t& out) {
                    if (auto val = (*manifest)[key].value<int64_t>())
                        out = static_cast<uint32_t>(std::clamp<int64_t>(*val, 0, 600000));
                };
                readTimeout("timeout_resolve_ms", snapshot.manifestTimeouts.resolve);
                readTimeout("timeout_connect_ms", snapshot.manifestTimeouts.connect);
                readTimeout("timeout_send_ms", snapshot.manifestTimeouts.send);
                readTimeout("timeout_recv_ms", snapshot.manifestTimeouts.recv);
            }

            // [log]
            if (auto log = tbl["log"].as_table()) {
                if (auto val = (*log)["level"].value<std::string>()) {
                    if (*val == "trace")           snapshot.logLevel = LogLevel::Trace;
                    else if (*val == "debug")       snapshot.logLevel = LogLevel::Debug;
                    else if (*val == "info")        snapshot.logLevel = LogLevel::Info;
                    else if (*val == "warn")        snapshot.logLevel = LogLevel::Warn;
                    else if (*val == "error")       snapshot.logLevel = LogLevel::Error;
                }
            }

            // [lua]
            if (auto lua = tbl["lua"].as_table()) {
                if (auto arr = (*lua)["paths"].as_array()) {
                    for (auto& elem : *arr) {
                        if (auto str = elem.value<std::string>()) {
                            snapshot.luaPaths.push_back(*str);
                        }
                    }
                }
            }

            // [remote] — url_template may be a single string or an array of strings.
            if (auto remote = tbl["remote"].as_table()) {
                if (auto arr = (*remote)["url_template"].as_array()) {
                    for (auto& elem : *arr) {
                        if (auto str = elem.value<std::string>()) {
                            snapshot.remoteUrlTemplates.push_back(*str);
                        }
                    }
                } else if (auto val = (*remote)["url_template"].value<std::string>()) {
                    snapshot.remoteUrlTemplates.push_back(*val);
                }
                if (auto val = (*remote)["revalidate"].value<bool>()) {
                    snapshot.remoteRevalidate = *val;
                }
            }

            // [http]
            if (auto http = tbl["http"].as_table()) {
                if (auto val = (*http)["user_agent"].value<std::string>()) {
                    snapshot.httpUserAgent = *val;
                }
            }

            // [stats]
            if (auto stats = tbl["stats"].as_table()) {
                if (auto val = (*stats)["enable_api"].value<bool>()) {
                    snapshot.statsEnableApi = *val;
                }
            }

            // [update] (self-update, removed in v1.8.2) is not read: an old config that still
            // has the table loads as before.

            // [[inject]]
            if (auto arr = tbl["inject"].as_array()) {
                // Both configPath and the TOML "path" value below are UTF-8 (TOML is
                // UTF-8 by spec; configPath per the note in MakeDefaultSnapshot), so they
                // go through Utf8ToPath rather than the ANSI-codepage path(std::string)
                // constructor.
                std::filesystem::path steamDir = OSTPlatform::Encoding::Utf8ToPath(configPath).parent_path();
                for (auto& node : *arr) {
                    auto t = node.as_table();
                    if (!t) continue;
                    auto path = (*t)["path"].value<std::string>();
                    if (!path || path->empty()) continue;

                    // Bare names resolve next to steam.exe.
                    std::filesystem::path full = OSTPlatform::Encoding::Utf8ToPath(*path);
                    if (full.is_relative()) full = steamDir / full;
                    if (!std::filesystem::exists(full)) {
                        LOG_WARN("inject dll not found: {}", OSTPlatform::Encoding::PathToUtf8(full));
                        continue;
                    }

                    InjectDll dll;
                    // dll.path is UTF-8 (PathToUtf8, not the ANSI-codepage .string()):
                    // it crosses into Pipe/Features/Injection/Injection.cpp, which decodes
                    // it back via Utf8ToPath before handing it to RemoteProcess::InjectLibrary
                    // (WriteProcessMemory + remote LoadLibraryW). Both ends must agree on
                    // encoding or injection silently targets the wrong (usually nonexistent)
                    // path; see the matching comment in Injection.cpp.
                    dll.path = OSTPlatform::Encoding::PathToUtf8(full);
                    if (auto val = (*t)["when_cmdline"].value<std::string>()) dll.whenCmdline = *val;
                    if (auto val = (*t)["all_games"].value<bool>())           dll.allGames   = *val;
                    if (auto ids = (*t)["when_appids"].as_array())
                        for (auto& id : *ids)
                            if (auto v = id.value<int64_t>()) dll.whenAppids.insert(static_cast<AppId_t>(*v));
                    snapshot.injectDlls.push_back(std::move(dll));
                }
            }

            // [cloud]
            if (auto cloud = tbl["cloud"].as_table()) {
                if (auto val = (*cloud)["enabled"].value<bool>())
                    snapshot.cloud.enabled = *val;
                if (auto val = (*cloud)["library"].value<std::string>())
                    snapshot.cloud.library = *val;
            }

            // [cache] — empty (default) leaves ManifestCache fully off.
            if (auto cache = tbl["cache"].as_table()) {
                if (auto val = (*cache)["url"].value<std::string>())
                    snapshot.cacheUrl = *val;
            }

            // [donate] — enabled=false (struct default) leaves ManifestDonor
            // fully off: absence of the section, or absence of "enabled"
            // within it, changes nothing. Parsing itself lives in
            // DonateConfigLogic (pure, unit-tested) so this stays a thin
            // apply-and-log wrapper. Local name "donateSection" (not "donate")
            // to avoid hiding the Config::donate global via ADL/C4459.
            if (auto donateSection = tbl["donate"].as_table()) {
                for ([[maybe_unused]] const auto& w : DonateConfigLogic::Apply(*donateSection, snapshot.donate))
                    LOG_WARN("[donate] {} = {} out of range [{}, {}], keeping {}",
                             w.key, w.value, w.lo, w.hi, w.kept);
            }

            // [compatibility] -- denuvo_aliases=false (default) writes nothing.
            if (auto compat = tbl["compatibility"].as_table()) {
                if (auto val = (*compat)["denuvo_aliases"].value<bool>())
                    snapshot.compatDenuvoAliases = *val;
            }

            // [shadow] -- record=false (default) never starts the recorder.
            if (auto shadow = tbl["shadow"].as_table()) {
                if (auto val = (*shadow)["record"].value<bool>())
                    snapshot.shadowRecord = *val;
                if (auto val = (*shadow)["auto_migrate"].value<bool>())
                    snapshot.shadowAutoMigrate = *val;
            }

            ApplyManifestProvider(snapshot.manifestProvider);
            ManifestClient::SetUrlTemplateOverride(snapshot.manifestUrlTemplate);
            ManifestClient::SetFailoverEnabled(snapshot.manifestFailover);
            ApplyHttpUserAgent(snapshot.httpUserAgent);
            LoadResult result = ApplySnapshotLocked(snapshot);
            LOG_INFO("Config loaded: manifest.url={} log.level={} lua.paths={} stats.enable_api={} remote.url_templates={}",
                     ManifestClient::ActiveProviderName(),
                     ToString(snapshot.logLevel),
                     (uint32_t)snapshot.luaPaths.size(),
                     snapshot.statsEnableApi,
                     (uint32_t)snapshot.remoteUrlTemplates.size());
            return result;

        } catch ([[maybe_unused]] const toml::parse_error& e) {
            LOG_WARN("Config parse error: {}", e.what());
        } catch (...) {
            LOG_WARN("Config load failed");
        }
        bool shouldApplyDefault = false;
        {
            std::lock_guard lock(g_mutex);
            shouldApplyDefault = !g_loadedOnce;
        }
        if (shouldApplyDefault) {
            // The file exists (a missing one returned above) but could not be loaded, so
            // the user's opt-outs are unknown: start with the cautious value of each.
            snapshot.shadowAutoMigrate = false;
            snapshot.manifestFailover  = false;
            snapshot.remoteRevalidate  = false;
            snapshot.logLevel          = LogLevel::Info;
            LOG_WARN("Config unreadable at startup: auto_migrate, failover and revalidate off, log.level=info");
            ApplyManifestProvider(snapshot.manifestProvider);
            ManifestClient::SetUrlTemplateOverride(snapshot.manifestUrlTemplate);
            ManifestClient::SetFailoverEnabled(snapshot.manifestFailover);
            ApplyHttpUserAgent(snapshot.httpUserAgent);
            std::lock_guard lock(g_mutex);
            const bool luaChanged = luaPaths != snapshot.luaPaths;
            ApplySnapshot(snapshot);
            g_loadedOnce = true;
            return {true, luaChanged};
        }
        return {};
    }

    ManifestTimeouts GetManifestTimeouts() {
        std::lock_guard lock(g_mutex);
        return {
            manifestTimeoutResolve,
            manifestTimeoutConnect,
            manifestTimeoutSend,
            manifestTimeoutRecv,
        };
    }

    LogLevel GetLogLevel() {
        std::lock_guard lock(g_mutex);
        return logLevel;
    }

    std::string GetLogDir() {
        std::lock_guard lock(g_mutex);
        return logDir;
    }

    std::vector<std::string> GetLuaPaths() {
        std::lock_guard lock(g_mutex);
        return luaPaths;
    }

    std::vector<std::string> GetRemoteUrlTemplates() {
        std::lock_guard lock(g_mutex);
        return remoteUrlTemplates;
    }

    bool GetRemoteRevalidate() {
        std::lock_guard lock(g_mutex);
        return remoteRevalidate;
    }

    std::string GetHttpUserAgent() {
        std::lock_guard lock(g_mutex);
        return httpUserAgent;
    }

    bool GetStatsEnableApi() {
        std::lock_guard lock(g_mutex);
        return statsEnableApi;
    }

    CloudSettings GetCloudSettings() {
        std::lock_guard lock(g_mutex);
        return {
            cloudEnabled,
            cloudLibrary,
        };
    }

    CacheSettings GetCacheSettings() {
        const std::lock_guard lock(g_mutex);
        return {cacheUrl};
    }

    DonateSettings GetDonateSettings() {
        const std::lock_guard lock(g_mutex);
        return donate;
    }

    bool GetShadowRecord() {
        const std::lock_guard lock(g_mutex);
        return shadowRecord;
    }

    bool GetShadowAutoMigrate() {
        const std::lock_guard lock(g_mutex);
        return shadowAutoMigrate;
    }

    bool GetCompatDenuvoAliases() {
        const std::lock_guard lock(g_mutex);
        return compatDenuvoAliases;
    }

}
