# ---------------------------------------------------------------------------
# AmethystToolTests — GoogleTest unit suite (A-3).
#
# Scope is deliberately narrow: PURE functions with a clean, dependency-light
# surface that can be tested without refactoring production code — the
# OSTPlatform parsing/encoding/hash utilities plus the header-only FNV hash.
#
# The three OSTPlatform sources under test are compiled DIRECTLY into the test
# binary (a technique cpp-testing endorses) instead of linking the OSTPlatform
# static library. Two reasons:
#   1. Isolation — the unit under test is pulled in without the whole platform
#      layer (Detours, remote-process, injection primitives) riding along.
#   2. It keeps the hooking/injection object code OUT of the test executable, so
#      an on-access AV heuristic doesn't quarantine the freshly linked binary
#      (observed with Kaspersky quarantining the Debug exe when the full
#      OSTPlatform lib — Detours included — was linked in).
#
# OPENSTEAMTOOL_LOGGING_ENABLED is intentionally NOT defined here: it makes
# OSTP_LOG_* no-ops (see Log.h), which drops the Log/spdlog dependency entirely.
# Logging is diagnostic only and does not affect the parse/encode/hash results
# these tests assert, so behaviour under test is identical.
#
# Config::MigrateLegacyConfig, AppTicket::ExtractSteamIdFromTicketBytes, the
# TokeerBridge hex/JSON/URI helpers, and the online-fix AppID-flip decision are
# the exceptions: each was extracted into its own dependency-light TU
# (ConfigMigration.cpp, TicketParsing.cpp, TokeerParsing.cpp, OnlineFixLogic.cpp)
# specifically so it compiles here without pulling in Lua, the hook engine,
# WinHTTP, or MessageBox. The rest of AppTicket/TokeerBridge (credential-store
# I/O, HTTP requests, dialogs), Config::Load itself, and the rest of
# Hooks_Misc.cpp (VEH capture, Detours) remain TU-coupled and are not
# unit-testable without further extraction — tracked as pending in the report,
# not forced here.
#
# http_user_agent_test.cpp only includes OSTPlatform/include/Http.h (not
# Http.cpp): kDefaultUserAgent is a header-only constexpr precisely so this
# regression test needs no WinHTTP link dependency either.
#
# LicenseListLogic.cpp (CMsgClientLicenseList parsing, split out of
# Hooks_NetPacket.cpp the same way OnlineFixLogic.cpp was) is the one unit here
# that genuinely needs protobuf -- it parses a real Steam wire message. That
# pulls the generated steam_messages.pb.cc plus libprotobuf/libprotobuf-lite
# into this executable, same config split as the AmethystTool target itself.
# This is a deliberate, scoped exception to the "no heavy deps" framing above:
# protobuf is a normal, widely-used serialization library (not the
# hooking/injection surface the AV-heuristic note below is about), and testing
# a wire-format parser without constructing real wire bytes would not be a
# meaningful test.
#
# ManifestCacheLogic.cpp (the file/negative-cache/validation logic behind
# ManifestCache, split out of ManifestCache.cpp the same way) needs
# <windows.h> for MoveFileExW/GetCurrentThreadId only -- both are base
# kernel32 exports every Windows executable already links, not part of the
# WinHTTP/Detours surface this file avoids. The archive fetch itself is
# injected (ManifestCacheLogic::Fetcher), so no network call is possible from
# this test binary.
#
# DonateConfigLogic.cpp (the [donate] TOML-parsing/clamping logic behind
# Config::Load, split out of Config.cpp the same way ConfigMigration.cpp was)
# needs only <toml++/toml.hpp> (header-only, linked via tomlplusplus::tomlplusplus
# below) and Config.h -- no Lua/LuaConfig, WinHTTP, or spdlog, so it compiles
# here without the rest of Utils/Config.
#
# ManifestUrlLogic.cpp (the URL-selection/construction logic behind
# ManifestClient::FetchActive, split out the same way) needs only
# Steam/Types.h and <cstdio> for snprintf -- no WinHTTP, Config, or
# LuaConfig, so it compiles here without the rest of ManifestClient.
#
# ManifestProbeLogic.h (the jobid-range predicate behind
# Hooks_NetPacket_ManifestProbe, split out of Hooks_NetPacket.cpp the same
# way) is header-only and constexpr -- <cstdint> only, so it needs no source
# file registered below, just the test that includes it.
#
# ManifestDonorLogic.cpp (the network-gating predicates and wanted-list line
# parser behind ManifestDonor, split out the same way) needs only
# Steam/Types.h and <charconv> -- no OSTPlatform::Http/Thread, Config, or a
# live Steam session, so it compiles here without the rest of ManifestDonor.
#
# NetPacketLogic.cpp (the CM frame splitter and the CNetPacket layout
# probe/resolver behind Hooks_NetPacket.cpp, split out the same way) needs
# Steam/Structs.h, Steam/NetPacket.h and the generated protobuf header (the
# probe parses CMsgProtoBufHeader) -- the protobuf link LicenseListLogic
# already brings, nothing more.
#
# OSTPlatform/Windows/MemoryQuery.cpp (Memory::IsReadable, the VirtualQuery
# walk the layout probe depends on) is compiled directly like the other
# OSTPlatform units. It was deliberately given its own TU instead of living in
# Memory.cpp so this binary does not pick up WriteExecutableByte's RWX
# patching path (see the AV-heuristic note above).
#
# ManifestFailoverLogic.h (the provider chain, ~10 s budget and 5-minute circuit
# breaker behind ManifestClient's failover, v1.5.0) is header-only: the clock and
# the per-provider fetch are injected, so the test fakes both -- no network, no sleep.
#
# VersionPinLogic.h (the appmanifest reader and pin writer behind tools/version_pin,
# v1.5.0) is header-only too. Its one write path reuses CompatAliasLogic's temp-and-
# rename, which is compiled below, so the test also covers the on-disk behaviour.
#
# ManifestHookLogic.h (the decision predicates behind the hooks in
# Hooks_Manifest.cpp, split out the same way) is header-only and constexpr --
# <cstdint> only, so it needs no source file registered below.
#
# RemoteTomlLogic.h (the mirror chain and fall-through policy behind
# RemoteToml::Fetch) is header-only too -- the "HTTP" is an injected callable,
# so no source file is registered and no network call is possible.
#
# PatternLoaderLogic.h (the required/optional "missing signature" policy
# behind PatternLoader::FindPattern / FindPatternOptional) is header-only and
# takes the lookup as a callable -- no TOML, module scan or popup involved.
#
# CompatAliasLogic.cpp (the [compatibility] denuvo_aliases decision + temp-and-
# rename file writes behind dllmain.cpp's ApplyCompatibilityAliases, v1.3.5)
# needs only <filesystem>/<fstream>, the same footprint as ConfigMigration.cpp;
# its non-ASCII-path test also uses Encoding.cpp, already compiled below.
#
# AchievementsLogic.cpp / RichPresenceLogic.cpp (the hold/rebuild/skip and
# track/inject decisions, and the KV1 parser, behind Hooks_NetPacket.cpp) need
# only <cstdint>, <chrono>, <string> and <vector> -- no protobuf, no LuaConfig,
# no CloudRedirectHost. They are also compiled by the Linux CI.
#
# PatternRefreshLogic.h (when a cached pattern TOML may be revalidated and
# whether a downloaded copy may replace it) and Tickets/ForgeBaseCache.h (the
# account-keyed forge base slot + ticket-ownership predicate) are header-only
# and dependency-free as well.
#
# LuaConfig.cpp is the exception to "no Lua": its concurrency contract cannot be
# tested without the interpreter, so luaconfig_concurrency_test.cpp links the real
# lua_static (plain C, not the hooking surface the AV note above is about) and fakes
# Http::Execute, StatsClient and the AppTicket writers at link time.
#
# PackageReconcileLogic.h (what NotifyLicenseChanged changes in the injected
# AppIdVec) is header-only, with the config and the vector passed in as callables.
# IndexRebuildLogic.h (mark-then-flag order and the handler message) likewise.
# GateSkipLogic.h (raise skip_flag only for the license pass, put back what it raised) likewise.
# ---------------------------------------------------------------------------

include(GTestDep)   # our recipe: GTest::gtest_main / GTest::gmock (/MT)
include(GoogleTest) # CMake builtin: gtest_discover_tests()

set(_ostp "${CMAKE_CURRENT_SOURCE_DIR}/../OSTPlatform")

add_executable(AmethystToolTests
    # Test translation units
    numbers_test.cpp
    encoding_test.cpp
    hash_test.cpp
    fnvhash_test.cpp
    config_migration_test.cpp
    ticket_parsing_test.cpp
    tokeer_parsing_test.cpp
    http_user_agent_test.cpp
    online_fix_logic_test.cpp
    license_list_logic_test.cpp
    manifest_cache_logic_test.cpp
    donate_config_logic_test.cpp
    config_load_test.cpp
    manifest_url_logic_test.cpp
    manifest_probe_logic_test.cpp
    manifest_donor_logic_test.cpp
    net_packet_logic_test.cpp
    manifest_hook_logic_test.cpp
    reeval_logic_test.cpp
    sibling_path_test.cpp
    remote_toml_logic_test.cpp
    pattern_loader_logic_test.cpp
    local_achievements_logic_test.cpp
    remote_toml_load_source_test.cpp
    forge_base_cache_test.cpp
    eticket_cache_logic_test.cpp
    pattern_refresh_logic_test.cpp
    compat_alias_logic_test.cpp
    achievements_logic_test.cpp
    rich_presence_logic_test.cpp
    ugc_logic_test.cpp
    luaconfig_concurrency_test.cpp
    lua_limits_logic_test.cpp
    http_logic_test.cpp
    directory_watch_test.cpp
    legacy_update_table_test.cpp
    package_reconcile_logic_test.cpp
    index_rebuild_logic_test.cpp
    gate_skip_logic_test.cpp
    depot_key_path_logic_test.cpp
    pics_diagnostics_logic_test.cpp
    app_id_vec_order_logic_test.cpp
    injected_app_id_logic_test.cpp
    ipc_embedded_test.cpp
    module_section_test.cpp
    manifest_failover_logic_test.cpp
    version_pin_logic_test.cpp
    pattern_migrate_logic_test.cpp
    pattern_recorder_logic_test.cpp
    pattern_recorder_test.cpp
    pattern_migrate_cli_test.cpp
    runtime_migrate_logic_test.cpp

    # Units under test, compiled directly (no OSTPlatform lib link) — see header.
    "${_ostp}/Numbers.cpp"
    "${_ostp}/Encoding.cpp"
    "${_ostp}/Windows/Hash.cpp"
    # ConfigMigration depends only on <filesystem>; compiled directly so the test
    # stays free of the Lua/toml/WinHTTP coupling of the rest of Utils/Config.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/ConfigMigration.cpp"
    # [compatibility] denuvo_aliases logic; same <filesystem>-only footprint.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/CompatAliasLogic.cpp"
    # Pure parsing logic split out of AppTicket.cpp / TokeerBridge.cpp precisely
    # so it compiles here without Hooks_Decryption/LuaConfig/Http/Dialog.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Tickets/TicketParsing.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Tokeer/TokeerParsing.cpp"
    # Online-fix AppID-flip decision split out of Hooks_Misc.cpp so it compiles
    # here without HookMacros.h's Detour/PatternLoader dependency.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Hook/OnlineFixLogic.cpp"
    # CMsgClientLicenseList parsing split out of Hooks_NetPacket.cpp; needs the
    # generated protobuf message code alongside it (see header comment above).
    "${CMAKE_CURRENT_SOURCE_DIR}/../Hook/LicenseListLogic.cpp"
    "${PROTO_GEN_DIR}/steam_messages.pb.cc"
    # ManifestCache's file/negative-cache/validation logic, split out so it
    # compiles here without OSTPlatform::Http/DynamicLibrary or Config.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/SteamMetadata/ManifestCacheLogic.cpp"
    # Shadow-mode recorder's disk side: std::filesystem + the pure logic only (no Log, no Config).
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/SteamMetadata/PatternRecorder.cpp"
    # [donate] TOML parsing/clamping, split out of Config.cpp so it compiles
    # here without Lua/LuaConfig, WinHTTP, or spdlog (see header comment above).
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/DonateConfigLogic.cpp"
    # The real loader, for config_load_test.cpp (which fakes ManifestClient and the
    # User-Agent setter it calls).
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/Config.cpp"
    # ManifestClient's URL-selection/construction logic, split out so it
    # compiles here without WinHTTP, Config, or LuaConfig.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/SteamMetadata/ManifestUrlLogic.cpp"
    # ManifestDonor's network-gating predicates and wanted-list parser, split
    # out so they compile here without OSTPlatform::Http/Thread, Config, or
    # a live Steam session.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/SteamMetadata/ManifestDonorLogic.cpp"
    # UnpackRaw + CNetPacket layout probe/resolver, split out of
    # Hooks_NetPacket.cpp; IsReadable is the probe's memory check.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Hook/NetPacketLogic.cpp"
    # Achievement hold/rebuild/skip and RichPresence track/inject decisions (plus
    # the binary-KV1 parser), split out of Hooks_NetPacket.cpp; <cstdint>/<chrono>
    # only, so they also build in the Linux CI (see .github/workflows/).
    "${CMAKE_CURRENT_SOURCE_DIR}/../Hook/AchievementsLogic.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../Hook/RichPresenceLogic.cpp"
    # Workshop (UGC) EResult override decision + callback patch, split out of
    # Hooks_IPC_ISteamUGC.cpp; <cstdint>/<span> only, also built by the Linux CI.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/SteamMetadata/UgcLogic.cpp"
    "${_ostp}/Windows/MemoryQuery.cpp"
    # The real ReadDirectoryChangesW wrapper, for directory_watch_test.cpp.
    "${_ostp}/Windows/DirectoryWatch.cpp"
    # Binary-KeyValues schema/stats join behind LocalAchievements::Read, split
    # out so it compiles here without dllmain.h, spdlog or any file IO.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Achievements/LocalAchievementsLogic.cpp"
    # The real thing, for luaconfig_concurrency_test.cpp -- see header.
    "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/LuaConfig.cpp"
)

# LuaConfig.cpp and Config.cpp have non-ASCII comments, as AmethystTool compiles it with /utf-8.
if(MSVC)
    set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/LuaConfig.cpp"
                                "${CMAKE_CURRENT_SOURCE_DIR}/../Utils/Config/Config.cpp"
        PROPERTIES COMPILE_OPTIONS "/utf-8")
endif()

# src/ root for production-style header spellings ("Utils/Support/FnvHash.h",
# "OSTPlatform/include/Numbers.h"); OSTPlatform dir for the units' own
# "include/..." spelling (e.g. Numbers.cpp -> #include "include/Encoding.h");
# PROTO_GEN_DIR for the generated steam_messages.pb.h LicenseListLogic.cpp and
# the test both include; generated/ for the ost_log_macros.h that LuaConfig.cpp
# reaches through dllmain.h -> Log.h.
target_include_directories(AmethystToolTests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/..
    ${_ostp}
    "${PROTO_GEN_DIR}"
    "${CMAKE_BINARY_DIR}/generated"
)

# ipc_embedded_test.cpp reads Hook/Hooks_IPC_ISteam*.cpp and Steam/IPCMessages.steamd to
# keep IPCEmbedded::kEntries in step with the registered handlers and the IDL.
target_compile_definitions(AmethystToolTests PRIVATE
    AMETHYST_SRC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/.."
)

# Both license_list_logic_test.cpp and this build's copy of LicenseListLogic.cpp
# only #include steam_messages.pb.h; neither is itself an OUTPUT of the proto
# custom command, so without this, their first-ever compile can race ahead of
# this config's pb.h regeneration (see GenerateProtoHeaders in ../CMakeLists.txt
# for why OBJECT_DEPENDS was not used here instead).
add_dependencies(AmethystToolTests GenerateProtoHeaders)

# BCrypt backs Hash::Sha256OfBuffer. libprotobuf(-lite) backs the generated
# steam_messages.pb.cc that LicenseListLogic.cpp depends on -- same Debug/
# Release split as the AmethystTool target, so the test binary always matches
# whichever variant (full Message vs. lite MessageLite) that config generated.
target_link_libraries(AmethystToolTests PRIVATE
    GTest::gtest_main
    GTest::gmock
    Bcrypt
    lua_static
    tomlplusplus::tomlplusplus
    $<$<CONFIG:Debug>:libprotobuf>
    $<$<CONFIG:Release>:libprotobuf-lite>
)

# Register every TEST() with CTest. PRE_TEST defers enumeration to test time,
# which suits Ninja Multi-Config.
gtest_discover_tests(AmethystToolTests
    DISCOVERY_MODE PRE_TEST
)
