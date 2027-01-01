# Changelog

## [v1.8.7] - 2027-01-01

Security, Lua sandbox, diagnostics and release hardening (PR #17: `73afda9`, `677cdc9`, `ad9b6ef`). Same config keys; `dwmapi.dll` and `xinput1_4.dll` sources are unchanged since v1.8.4.

### Breaking
- **`seteticketurl` exists only in `manifest.lua`** (`73afda9`). A call to it from any other `.lua` file is now an error.
- **`table.sort` refuses a table with a metatable** (`ad9b6ef`), and one with more than 2^20 elements. It also checks the Lua CPU budget before every comparison, so sorting long strings can no longer hold Steam.
- **Depot key names are parsed strictly** (`73afda9`). `std::from_chars` replaces `std::stoul` inside the hook, and a depot id followed by other characters (`123abc`) is ignored.
- **Table and string bounds.** `table.move` (`73afda9`), `table.insert`, `table.remove` (`677cdc9`) and `table.concat` (`ad9b6ef`) refuse ranges or shifts over 2^20 elements; `string.rep` returns at once when the result would be empty (`73afda9`). Of these, only `insert` and `remove` check the CPU budget again while looping.

### Fixed
- **Privacy default before the first config load** (`677cdc9`): `Config.h` declared `statsEnableApi = true`; it is now `false`, as `stats.enable_api`.
- **Missing critical hooks are reported** (`677cdc9`). A failed Detours attach or transaction, an unresolved `OnAppInfoUpdated` and an IPC handler with no spec now appear in the `Missing Signatures` popup. Release builds write no log, so they were silent.
- **SteamUI** (`73afda9`): `FillInAppOverview` is not hooked when it resolves to the same address as the snapshot builder.
- **NetPacket** (`73afda9`): a manifest request that times out no longer blocks in the `std::future` destructor; `GetUserStats` is rewritten for managed apps only; stats SteamIDs are also rewritten when `sha_schema` is set; the CD key queue holds 2048 and lets the request through when full.
- **Crashes** (`73afda9`): detached threads and the startup Lua parse are wrapped in `try/catch (...)`.
- **Denuvo scan** (`73afda9`): the main `.exe` is scanned even below 80 MB; the floor applies to DLLs only.
- **Encrypted app tickets** (`677cdc9`): the cache is tied to the request nonce, and each `RequestEncryptedAppTicket` drops the previous request's ticket.
- **Manifest donor** (`677cdc9`): waits at most 35 s for a code and then expires the request (`[donate]` stays off by default).

### Build, CI and release
- **Detours is pinned** to `adb07604aa56508448b95bf037c2a6d0d3b6831a` (`73afda9`).
- **Windows CI runs `ctest`** and Linux CI builds six more pure-logic suites (`677cdc9`).
- **`release.ps1`** requires a clean tree, a `-Version` matching `src/CMakeLists.txt`, and `OST_ENABLE_INJECT` / `OST_ENABLE_CLOUD_REDIRECT` off in `CMakeCache.txt` (`677cdc9`); it also refuses a cached `OST_ETICKET_URL` or `OST_TOKEER_URL` (`ad9b6ef`).
- **`build.ps1`** counts `LNK` and `D9025` warnings, fails when `ctest` finds no test and requires exactly one export (`677cdc9`).
- **`.github/workflows/main.yml` is removed** (`677cdc9`); releases are made with `release.ps1`.

### Not changed
- A single long C call, such as a pathological `string.find` pattern, still runs past the Lua CPU budget. The same holds for `table.move` and `table.concat` over a slow `__index` chain.

### Tests
- +15 over v1.8.6, including the privacy defaults and the Lua bounds.
- Verified: 791 tests in Release and Debug (1 skipped locally, `VersionPinDisk.ASymlinkAtTheTargetIsReplacedNotFollowed`), warnings 9/8 C4100 plus 1 `D9025` each, `TokeerUri` the only export of `AmethystTool.dll` at ordinal 1, static `/MT`.
- Live, Debug build before the version bump: downloads and games ran as before, the `Missing Signatures` popup appeared with an incomplete IPC spec, and a `.lua` calling `seteticketurl` was refused. The eticket and donor paths were not exercised.

## [v1.8.6] - 2026-12-30

Fixes lua games failing with "Invalid content configuration" on Steam 11.36.18.21. Same config keys, same Lua sandbox limits; `dwmapi.dll` and `xinput1_4.dll` sources are unchanged since v1.8.4.

### Fixed
- **The ownership index rebuild trigger was not found on steamclient64 11.36.18.21.** Its handler was recompiled (two byte stores, `CUser+0x2408` then `+0x23F8`, instead of one 16-bit store), so the embedded signature matched nothing and the trigger was skipped. On a start with `apps updated 0` the injected apps stayed unowned. The signature now matches both forms, must still match exactly once, and lives in `Hook/IndexRebuildLogic.h`. The two stores add no race: x86 keeps their order, `RunFrame` clears the run flag before the license pass, and the pass clears the rebuild flag before it rebuilds.

### Documentation
- "Invalid content configuration" steps in the three READMEs cover the sharded app info cache (`appcache\appinfo\`, 256 files) as well as the older `appcache\appinfo.vdf`, and move the cache aside instead of deleting it.

### Tests
- +4: `index_rebuild_logic_test.cpp` matches the signature against the old and the 11.36.18.21 handler bytes, and rejects a truncated handler and near variations.
- Verified: 776 tests in Release and Debug (1 skipped, `VersionPinDisk.ASymlinkAtTheTargetIsReplacedNotFollowed`), warnings 9/8 as before (all C4100), `TokeerUri` the only export of `AmethystTool.dll` at ordinal 1, static `/MT`.
- Live, Debug build on Steam 11.36.18.21: a partly downloaded lua game (Bodycam, 2406770) resumed by itself on a start with `apps updated 0`.

## [v1.8.5] - 2026-12-22

Hardening release (PR #16). Same config keys, same Lua sandbox limits; `dwmapi.dll` and `xinput1_4.dll` sources are unchanged since v1.8.4.

### Security
- **Debug logs no longer record secrets.** Depot keys, PICS and package tokens, tickets, CD keys, redemption links, manifest request codes, game command lines and HTTP bodies are logged as sizes, counts or status. URLs go through `Http::Logic::LogUrl`, which drops the query, the fragment and the userinfo. The published Release build still writes no logs.
- **A config that exists but cannot be loaded at startup starts cautious.** `shadow.auto_migrate`, `manifest.failover` and `remote.revalidate` start off and `log.level` is `info`, because the user's opt-outs could not be read. A missing file keeps the normal defaults, and a reload that does not parse still keeps the previous values.

### Fixed
- **A fetched pattern TOML is written through a temp file and renamed** (`RemoteToml` uses `ReplaceCacheFile`). `enable-denuvo-compat.ps1` writes a uniquely named temp and swaps it in with `File.Replace`/`File.Move` instead of `Move-Item -Force`.
- **The config watcher could miss a change.** A buffer overflow now reloads the config, and a watch that cannot be re-armed is reopened.
- **A `.lua` file stayed open while its script ran**, so it could not be replaced or deleted while the script waited on HTTP. It is read into memory and closed first.
- **No teardown on `DLL_PROCESS_DETACH`.** Joining threads and removing hooks under the loader lock could only deadlock. The active image is pinned (`GET_MODULE_HANDLE_EX_FLAG_PIN`), so it cannot be unloaded under its own hooks, and the two watcher threads are never destroyed. CloudRedirect's `CR_Shutdown` is no longer called when Steam exits.

### CI
- The build workflow no longer pushes to an `updates` branch, purges the upstream jsDelivr path or attaches a Debug zip to the release. The delete-version workflow only deletes the release and the tag, and validates its input.

### Not changed
- Low-risk log leftovers: SteamIDs, Lua error text, the redemption server's failure reason, CloudRedirect messages, short UGC/RemoteStorage hex at trace level, secrets embedded in a URL path.
- A broken config still falls back to the built-in `manifest.url` and `url_template`.

### Tests
- +4: `config_load_test.cpp` (1, over the real `Config.cpp`), `http_logic_test.cpp` (+2, `LogUrl`), `luaconfig_concurrency_test.cpp` (+1, a `.lua` can be deleted while its script runs). The stale-temp sweep test also covers the script's temp-file name.
- Verified: 772 tests in Release and Debug (1 skipped, `VersionPinDisk.ASymlinkAtTheTargetIsReplacedNotFollowed`), warnings 9/8 as before (all C4100), `TokeerUri` the only export of `AmethystTool.dll` at ordinal 1, static `/MT`.

## [v1.8.4] - 2026-12-16

Fixes `Failed to load steamui.dll` on Steam 11.34.72.15. Only the `dwmapi.dll` proxy and the build script change; `AmethystTool.dll` is the same code as v1.8.3 (same exports, same engine behaviour, same config and Lua sandbox).

### Fixed
- **`dwmapi.dll` forwarded every export to itself, so any Steam module that imports `dwmapi.dll` failed to load.** The 103 forwarders were written as `DWMAPI.<name>`. `dwmapi` is not a KnownDLL, so Windows resolved that bare name through the normal search order, found the proxy in the Steam root (application directory first) and forwarded to the proxy again. No export ever resolved (`GetProcAddress` failed with error 193) and the loader aborted before any `DllMain` ran. Steam 11.34.72.15 made `steamui.dll` import `DwmSetWindowAttribute` (`bin\vgui2_s.dll` imports it too), so Steam stopped at startup with `Steam - Fatal error: Failed to load steamui.dll`. The forwarders now point at the real system library by absolute path (`C:\Windows\System32\dwmapi.<name>`), names and ordinals unchanged. The path is one macro (`DWMAPI_REAL`); it assumes Windows is installed in `C:\Windows`.
- Checked on a copy of the 11.34.72.15 files: `steamui.dll` and `steamclient64.dll` load with all four files of the payload (`AmethystTool.dll`, `dwmapi.dll`, `xinput1_4.dll` and the LuaTools loader), and with the v1.8.3 `dwmapi.dll` the same copy fails with error 193. Confirmed on a live Steam 11.34.72.15 with the new `dwmapi.dll`.

### Tools
- `build.ps1` checks `dumpbin /exports` of `build\Release\dwmapi.dll` and fails the build if any forwarder is not an absolute path to the system `dwmapi.dll`. The old defect was invisible to the unit tests, the ABI check and the CRT check.

### Not changed
- No pattern files exist yet for `steamclient64.dll` `ab7eded1…` and `steamui.dll` `b14ff6e7…` (Steam 11.34.72.15). They are not needed for Steam to start; `pattern_migrate.exe` is the next step if a hook reports a missing pattern.

### Tests
- No test added (the defect is in the link-time export table, which a unit test cannot see; the new `build.ps1` check covers it).
- Verified: 768/768 in Release and Debug, warnings 9/8 as before (all C4100), `TokeerUri` the only export of `AmethystTool.dll` at ordinal 1, static `/MT`.

## [v1.8.3] - 2026-12-09

Limits for what a `.lua` file can consume, a clean slate for every `manifest.lua` reload, and the dead self-update code gone. Findings from the post-v1.8.1 audit and from the review of the unreleased v1.8.2, which this release replaces (v1.8.2 was never published); the findings that change the engine's contract (v1.9.0) are not in this release.

### Breaking
- **Globals and functions defined by `manifest.lua` no longer persist across reloads.** Each parse of `manifest.lua` runs in a new `_ENV` that replaces the old one only if the parse finishes without an error. Before, `fetch_manifest_code`, a helper, or a counter set by version 1 of the file was still there after you removed it in version 2. A manifest that relied on state surviving a reload (a cache table, a "last gid" variable) starts empty after every edit: keep such state out of the file. A reload that raises an error still keeps the previous working version, functions and globals included.
- **`collectgarbage` and `xpcall` do not exist in any `.lua`.** `collectgarbage("stop")` could switch off the collector for every script, breaking the memory cap, and `xpcall`'s message handler runs while the CPU budget hook is suspended, allowing an infinite loop to freeze Steam. `pcall` remains; a script that calls either function fails at that line.
- **A script that uses more than 128 MB gets Lua's "not enough memory" error** (catchable with `pcall`), and **one call that runs more than 5 s of CPU is stopped with an error** (`script exceeded its CPU budget`), also inside `pcall`. Time spent waiting in `http_get` / `http_post` does not count.
- **`setmetatable` refuses a metatable with `__gc` or `__close`.** Lua runs finalizers with hooks off, so a looping `__gc` would have escaped the CPU budget. `__close` is refused for the same family of escape (see Security); a `__close` added to a metatable afterwards still works for `local x <close>`, except as below.
- **`coroutine.close` and `coroutine.wrap` no longer run the pending `__close` handlers of a coroutine that died of an error.** `coroutine.close` returns `false, "cannot close a coroutine that died of an error"` for one; `coroutine.wrap` still raises the coroutine's error. Everything else about coroutines is unchanged, and `pcall` still runs `__close` handlers when it catches an error.
- **`addappid` stores a decryption key only if it is exactly 64 hex digits.** Before, any 64 characters passed, and a non-hex digit was decoded as a zero byte without a word. A key that fails is ignored (logged, without the key) and the depot is added without it.
- **`http_get` / `http_post` raise an error when their headers total more than 64 KB**, and skip a header whose key or value holds a NUL byte (before, the NUL cut off every header after it). Building the header lines copies them once per entry, in C where the CPU budget cannot interrupt it. (they used to return the first 256 KB as if it were whole), when reading it takes more than 30 s, or when a read fails halfway.
- **One `.lua` file stages at most 16 MB of config, counting 64 bytes per operation** besides its strings, and at most 1 048 576 operations: about 262 000 operations without strings (`addtoken`, `forcedenuvo`, `setManifestid`). A file past the cap is discarded fail-closed.

### Security
- **A `.lua` that never returned froze Steam** (S1). `g_luaMutex` is held while Lua runs, so `while true do end` blocked every thread that asked Lua anything. A count hook (every 10 000 VM instructions) now raises an error once a call has used its CPU budget; past the deadline it fires on every instruction, so a loop wrapped in `pcall` cannot swallow the error and keep going. Not interruptible: one long C function (`string.rep` with a huge count, a pathological pattern). A file that runs out of budget, or stages more than its cap, is discarded fail-closed (even on first load; a reload keeps the previous version).
- **A `__close` handler could escape the CPU budget** (found by the v1.8.2 review, CRITICAL). The budget error is raised from inside Lua's hook dispatch, which leaves a coroutine's hooks switched off when no `pcall` inside it catches the error. `coroutine.close`, and `coroutine.wrap` on error, then ran the coroutine's pending `__close` handlers with hooks still off: a looping handler froze Steam (reproduced). Such a coroutine is no longer closed (see Breaking), nor resumed: resuming it makes Lua allocate an error message on the coroutine, and if that allocation fails at the memory cap the same handlers run through another path. `coroutine.resume` and `coroutine.wrap` answer "cannot resume dead coroutine" for it without touching it, as stock Lua does.
- **A Lua error could unwind C++ frames** (v1.8.2 review, HIGH). Lua is built as C and raises errors with `longjmp`; `http_get`, `http_post` and the case-insensitive global lookup held `std::string`/`std::wstring` objects in frames that call the Lua API, which is undefined behaviour under MSVC `/EHsc`. Those strings now live in non-inlined helpers that never call Lua, and the reply is pushed under `lua_pcall`. Checked on the Release object: no Lua C function has exception-unwind data.
- **A `.lua` could allocate without limit** (S7). The interpreter now uses an allocator with a 128 MB ceiling, plus 8 MB of headroom for the engine's own calls into Lua.
- **A slow server could hold a Lua script forever** (S2). `Http::Execute` bounds the total body read to the longest of 30 s, the per-read timeout, and the time the size cap needs at 1 Mbit/s, never more than 600 s. Lua `http_get`/`http_post` and the mirrors (256 KB cap) stay at 30 s; `ManifestCache` (64 MB) gets up to about 9 minutes, so a 19-64 MB manifest still arrives over a 2-8 Mbit/s line (the v1.8.2 draft gave it 60 s, which failed a 19 MB manifest below about 2.5 Mbit/s). The per-call WinHTTP timeouts only bounded a single stalled read, so a server dripping a byte every few seconds never tripped them.
- **The Lua source download was not verified.** `src/cmake/Lua.cmake` now checks TLS and pins `lua-5.5.0.tar.gz` to the SHA-256 published on lua.org (`57ccc32b…68b3d`); a different file stops the configure.
- **Deleting another `manifest.lua` dropped the working one** (S10), and a second `manifest.lua` in another `[lua].paths` folder silently took over. The env now remembers its file: only that file's deletion drops it, and a second `manifest.lua` is logged.

### Fixed
- **A burst of changes in `stplug-in\` could be missed until restart** (S4). `ReadDirectoryChangesW` reports a full buffer (64 KB) as a zero-byte read or `ERROR_NOTIFY_ENUM_DIR`, and the watcher previously ignored it. It now marks overflow, re-arms the watch if needed, and rescans every Lua directory (`LuaConfig::ReloadDirectories`). When waiting on the watches fails while some are still open, it pauses a second instead of spinning.
- **A response body with a NUL byte reached `manifest.lua` cut at the NUL** (S6): bodies are pushed with their length.
- **Lua errors from `addappid`, `addtoken` and `setlegacycdkey` had an empty message** (H3): they now say what was wrong with which argument.
- **`[manifest] timeout_*_ms` were not range-checked:** a negative value wrapped to about 49 days. `timeout_resolve_ms`, `timeout_connect_ms`, `timeout_send_ms` and `timeout_recv_ms` are clamped to 0-600000 (0 still means no per-read limit, bounded by the failover budget).

### Performance
- **IPC (P1).** `IPCProcessMessage` parsed each request three times and called into steamclient for the pipe and the AppID before checking whether any handler exists, which is almost never. One parse; the handler table is scanned first.
- **Pattern auto-migration (P2, P-7).** The scan jumps with `memchr` between occurrences of the rarest exact byte of the pattern (it used the first one, often a REX.W `0x48` found every few bytes), and the second phase of `MigrateAll` checks the anchors at the address phase 1 found instead of scanning `.text` again. Same matches and verdicts (the tests compare both against the old code); `matches == 1` still decides uniqueness.
- **Manifest overrides (P-5).** Rebuilding a depot's `setManifestid` override looked at every loaded file, so loading many files that pin versions was quadratic. A per-depot index limits it to the files that set that depot; the file parsed last still wins.
- **Large downloads (P-3, P-4).** `ManifestCache` moves the body (up to 64 MB) instead of copying it, and `Http::Execute` allocates the body once from `Content-Length`, never past the cap.
- **Not done: one WinHTTP session for the whole process.** A session fixes one User-Agent (`[http] user_agent` can change it), its timeouts, and a cookie jar that would then be shared between untrusted Lua (`http_get`/`http_post`) and the engine's own requests. Each request keeps its own session.

### Dropped
- **Self-update code (H1).** `AppUpdater` and `Mirror` had been compiled out since the fork (`OST_ENABLE_AUTOUPDATE` was never defined). Deleted, with `Config::GetUpdateEnabled`. An `[update]` table in `amethysttool.toml` is ignored, without a warning.

### Tests
- `luaconfig_concurrency_test.cpp` (+19: `setmetatable` refuses `__gc` and `__close`, and a `__close` handler cannot outrun the CPU budget through `coroutine.wrap` or `coroutine.close`, while resuming a dead coroutine still answers as stock Lua; oversized headers raise before any request, and a header with a NUL is skipped; `xpcall` is removed and cannot bypass the CPU budget; an over-budget reload keeps the previous version; a flood of operations or staged bytes is capped and fails closed even on first load, and the test shows the cap, not the CPU budget, stopped it; `setManifestid` precedence across reload and unload; a doubled path separator; a loop, also inside `pcall` and in a manifest callback, is stopped; time in HTTP does not count; `collectgarbage` is gone; a memory hog hits the cap and is caught; a reload drops what the file no longer defines; a reload with an error keeps the previous manifest; deleting a non-owner `manifest.lua` keeps the env; a NUL in a body; `addappid` keys; descriptive errors; plus per-test manifest cleanup and a scope guard that restores `_G` for single-process runs). The two existing tests that used `collectgarbage()` now churn memory instead.
- `lua_limits_logic_test.cpp` (7, with the per-operation cost), `http_logic_test.cpp` (8, with 19-64 MB at 2-8 Mbit/s and the 600 s cap) — both also registered in `src/tests/linux/CMakeLists.txt` — `directory_watch_test.cpp` (3, against the real `ReadDirectoryChangesW` with a tiny buffer), `legacy_update_table_test.cpp` (3), `pattern_migrate_logic_test.cpp` (+2: memchr scan, now including late rare anchors, and single-scan phase 2 against the old code).

## [v1.8.1] - 2026-12-06

Closes the network hole v1.8.0 left open in the Lua sandbox.

### Breaking
- **`http_get` / `http_post` exist only in `manifest.lua`.** They are no longer globals: every other `.lua` file in `stplug-in\` sees them as `nil` (also through `_G`, `rawget` or a case variant such as `HTTP_GET`). A `manifest.lua` is the file named exactly that (any case, any folder the engine scans); it runs with a private `_ENV` that holds the two functions and falls back to a copy of the standard library and engine functions taken before any script ran (`addappid` and friends, case variants included, work as before). Another file's global is reached only as `_G.name`, which other files control: never pass `http_get` / `http_post` or a `manifest.lua` function to anything read through `_G`.
- **Extending `string` works as `string.x(s)`, no longer as `s:x()`**, in every `.lua`: string methods go through the original library, which no script can reach now. `getmetatable("")` returns `"locked"`.
- **`fetch_manifest_code` / `fetch_manifest_code_ex` are read from `manifest.lua` only.** A copy defined by any other `.lua` is ignored, so it can never run with network access later. Globals that `manifest.lua` assigns now live in its own `_ENV`, not in `_G`: other scripts cannot see them. `http_get` is spelled in lowercase there (the case-insensitive global lookup does not reach it).

### Security
- **Any `.lua` dropped in `stplug-in\` could make HTTP requests from inside `steam.exe`** (v1.8.0 left `http_get` / `http_post` as globals). Closed. A pack named `<appid>.lua` can no longer reach the network; only the one file you wrote for manifest codes can. Still not a boundary against a hostile `manifest.lua`: only keep one you wrote or read.
- Deleting `manifest.lua` while Steam runs now drops its functions and its network access at once (before, they stayed until the restart).
- **A pack could still catch `http_get` by replacing a builtin `manifest.lua` passes it to** (pre-release audit, M1): a pack that set `pcall`, `string.gsub` or `table.sort` in `_G`, or swapped string methods through `getmetatable("").__index`, received `http_get` (or a `manifest.lua` closure) from a call such as `pcall(http_get, url)`. `manifest.lua` now resolves names through the pre-script copy, packs get their own copy of `string`, and the string metatable is hidden (`getmetatable("")` returns `"locked"`).

### Dropped
- Nothing to remove: `ISteamAppList` has no declaration, struct or reference anywhere in the repository. `IClientApps` and the UI hooks are untouched.

### Tests
- `luaconfig_concurrency_test.cpp` (+3: only `manifest.lua` has http, a late pack stays blocked and cannot replace the callbacks, deleting `manifest.lua` drops them, a pack that poisons `pcall` / `string.gsub` / `table.sort` / string methods catches nothing). Existing tests that used `http_get` or the callbacks from other file names now use `manifest.lua`.
- Verified: 726/726 in Release and Debug (1 skipped: a symlink test), warnings 9/8 as before, `TokeerUri` the only export at ordinal 1, static `/MT` (imports: WINHTTP, bcrypt, KERNEL32, USER32, ADVAPI32).

## [v1.8.0] - 2026-12-05

Selective port of upstream v1.1.0/v1.1.1 (P1, P2; security fixes R5, R6; scan R3) and a hardening of everything that could load foreign code. The upstream `dwmapi` proxy rewrite (P3) was dropped.

### Breaking
- **`[[inject]]` and `[cloud]` (CloudRedirect) are compiled out.** Both were off unless set in `amethysttool.toml`, but one toml line was enough to load a third-party DLL into a game or into Steam. A default build now ignores both sections. Build with `-DOST_ENABLE_INJECT=ON` / `-DOST_ENABLE_CLOUD_REDIRECT=ON` to get them back. If you used CloudRedirect, its saves stop syncing after this update.
- **`.lua` files run sandboxed.** Only `base`, `coroutine`, `table`, `string`, `math` and `utf8` are loaded; `dofile`, `loadfile` and `load` are removed. A script that used `os`, `io`, `require`, `package`, `debug` or `load` now fails at that line.

### Fixed
- **Depot guard also rejects all-zero-gid lists** (from upstream `7b4bd63`). `BuildDepotDependency` already failed an empty depot list for a lua app; a list whose rows all carry `ManifestGid == 0` (rows landed before their manifest ids) instant-completed the same way. `ManifestHookLogic::CountUsableDepots` counts rows with a real gid or a lua pin (`setManifestid`, filled in by the override pass right after the guard); a list with at least one goes through, so a single depot without a manifest on the branch, or an all-zero list whose depots are pinned, never blocks an app.
- **Automatic re-eval after a rejected depot list** (from upstream `7b4bd63`). The guard queues the app and the SteamUI `RunFrame` hook fires `MarkAppChange(AppInfoOrConfig)` so Steam rebuilds the config once appinfo settles, instead of waiting for a manual retry. One burst per 3 s, at most 8 per app. Unlike upstream, the per-app counter resets when a usable list lands or after 10 minutes without a re-eval (R5). Rules in `Hook/ReevalLogic.h`.

### Security
- **A `.lua` file could load any DLL, run commands and write files.** The engine opened the full Lua standard library (`luaL_openlibs`), so `package.loadlib`, `require`, `os.execute` and `io.open` ran inside `steam.exe`, bypassing every config switch. Closed by the sandbox above. `http_get` / `http_post` are unchanged: a script can still make network requests, so only use `.lua` files you trust.
- **Loader proxies load `AmethystTool.dll` by absolute path** (R6). `dwmapi.dll` and `xinput1_4.dll` called `LoadLibraryA("AmethystTool.dll")`, which falls back to the current directory and `PATH` when the file is missing next to `steam.exe`. They now build `<proxy dir>\AmethystTool.dll` with the wide API (`ProxyCommon::LoadSiblingDll`) and fail closed if the path cannot be built.

### Dropped
- **P3, upstream's rewritten `dwmapi` proxy (`205d983`): analysed and discarded.** It exports 9 functions. The system `dui70.dll` imports `DwmTetherContact` and `DwmRenderGesture`, which are outside that set, so those imports cannot resolve against it in a process that loads `dui70.dll`. The fork keeps its current proxy. The scan was not run against a beta client.

### Tools
- `tools/r3-dwmapi-imports.ps1`: lists every `dwmapi.dll` function (static and delay-load) imported by the Steam root PEs, optionally by every module of a running `steam.exe` (`-ProcessId`), and checks the set against the 9 exports of upstream's rewritten proxy.

### Tests
- `manifest_hook_logic_test.cpp` (+4, one for pinned all-zero lists), `reeval_logic_test.cpp` (6: throttle, cap, both resets), `sibling_path_test.cpp` (4).
- `luaconfig_concurrency_test.cpp` (+1: scripts cannot reach DLLs, processes or files).

## [v1.7.0] - Unreleased

The four `steamclient` functions the v1.6.0 auto-migration could not move, and top-level `local` in `.lua` files. Measured offline on the real `steamclient64.dll` (sha256 `669fa08e…`): a fingerprint recorded by this version migrates **20 of 20** functions against the same build (v1.6.0: 16 of 20), every RVA identical to the published pattern file. Live on Steam (2026-12-02, Debug build, same build, mirrors blocked): the first start re-recorded the v1.6.0 fingerprint (`engine = 2`, 21 functions: `GetOrAddAppData` had never been recorded); with the cached pattern file removed, the second start logged `steamclient auto-migrated 21 of 21 function(s) in 6264 ms`, all 21 RVAs identical to the published file, and no warning the published file did not also produce. Not run on a real Steam update (an old fingerprint against a newer DLL).

### Fixed
- **Auto-migration: `BBuildAndAsyncSendFrame` and `CUtlMemoryGrow` were fingerprinted from 15 and 34 bytes.** MSVC splits a shrink-wrapped function into a short primary `.pdata` entry (just the prologue) and `UNW_FLAG_CHAININFO` entries for the body; the recorder bounded the prefix by the primary entry alone. The unwind info is now read (`PatternRecorderLogic::ChainedPrimary`, bounds-checked against the file), and a chained entry that starts exactly where its primary ends is folded into it (`RuntimeFunction::chainEnd`). The prefix is bounded by the whole function; the 25% size check still compares the primary entry, so v1.6.0 fingerprints keep their meaning. A chained entry anywhere else (a cold block) stays separate, as before, and is no longer a function begin a match could land on.
- **Auto-migration: `CUtlMemoryGrow` matched 27 places.** Its first 64 bytes are shared by 27 instances of the template. A prefix that is ambiguous in the build it is recorded from now grows by 64 bytes, inside the function's own code, until it is unique or reaches 256 bytes (unique at 192 here). Identical instances stay "ambiguous". `pattern_migrate` and the runtime accept signatures up to 271 bytes; **v1.6.0 refuses a fingerprint file with a signature over 128 bytes**, so a downgrade ignores fingerprints written by this version.
- **Auto-migration: `GetPipeClient` and `GetAppIDForCurrentPipe` are leaf functions** (no unwind entry, so no size to compare) and were always "needs manual". A leaf now migrates when all of these hold, otherwise it stays "needs manual": at least 32 fixed bytes up to its first `ret` (twice the normal minimum; the `int3` padding and the next function the prefix runs into do not count), a prefix that was unique in the recorded build too, a single match in the new one, outside every `.pdata` function (chained parts included), right after `int3` padding or a `ret`. A leaf whose match the new build gives an unwind entry is refused (it changed).
- **Auto-migration no longer accepts a prefix that had a twin in the recorded build** (found by the `/cpp-review` of this change; true since v1.5.0). With the twin elsewhere, a single match in the new build can be the twin, and size and anchors cannot tell them apart. Any function, leaf or not, now needs `matches = 1` in its fingerprint; a file without the key reads as 0 and is refused. Also from that review: a match whose code is shorter than the recorded prefix is a size mismatch; a prefix that reaches past a chained function's primary entry needs the leaf minimum of 32 fixed bytes (the primary is too small for the size check to mean much); overlapping `.pdata` entries (none in a real image) keep only the first. All 20 functions still migrate.
- **Fingerprints written by v1.6.0 are recorded again.** The new file carries `engine = 2` (older readers skip the key). With `[shadow] record = true`, a fingerprint file without that line is replaced, once, the next time Steam starts on the same build; until then it migrates 18 of 20 (the leaf rule applies to old files, the other two need the new prefix).
- **`.lua`: a top-level `local` now survives its own line.** Each statement still runs as its own chunk, so one failing call does not stop the file; but a local lived only as long as its chunk, so `local appid = 12345` followed by `addappid(appid)` on the next line added nothing. From the first statement that starts with `local` (after blanks and comments), the rest of the file is run as one chunk at the end, with plain Lua semantics; the statements before it keep their own chunks. A file without a top-level local behaves exactly as before. The parser was already the real Lua interpreter: loops, conditionals, globals and comments always worked. A runtime error in that held part stops the rest of the file, as in plain Lua, so it counts as incomplete: a reload keeps the previous version (nothing after the failing line is dropped), a first load applies what ran before the error. Error lines are reported from the line where the held part starts, which is where Lua counts from.

### Not changed, by decision
- **No `ISteamApps`/`IClientApps` hook.** Audit: none exists, and DLC and ownership queries from games (`BIsSubscribedApp`, `BIsDlcInstalled`) already resolve through the hooked `CheckAppOwnership`. No wrong status was reproduced, so a new hook (new signatures, a new crash surface) has nothing to fix yet. Needed: the app id, what the library or the game shows, and the log at `trace`.

### Tests
- 24 new: chained unwind (folding, cold blocks, overlapping entries, `ChainedPrimary` bounds, prefix longer than the new code, prefix past the primary with too few bytes), leaf rule (accepted after padding or a `ret`, inside a function or a chain, not after padding, ambiguous in the old build, too few bytes, padding and neighbour not counted), a twin in the recorded build, adaptive prefix (grows to unique, identical instances stay ambiguous, unique stays at 64), engine marker, and five `.lua` cases (locals, loops and conditionals across lines; isolation before the first local; syntax error after it; runtime error after it; a local after a comment on its line). `SigTooLongIsRefused` now follows the new cap; `ALeafWithoutRecordedPdataIsNeverAutoAccepted` became `ALeafWhoseNewMatchHasAPdataEntryIsNotAccepted` (same verdict, new reason).

## [v1.6.0] - Unreleased

Runtime pattern migration, and the four MEDIUM findings of the v1.5.4 audit (M1-M4).

### Added
- **Runtime pattern migration (`[shadow] auto_migrate`, on by default).** When Steam updated and neither the cache nor any mirror has a pattern TOML for the new DLL, `PatternLoader::Load` now migrates one before giving up: a worker thread reads the DLL from disk (SHA-256 re-checked against the hash just computed), runs `tools/pattern_migrate`'s engine against up to 3 fingerprint files the shadow recorder left (`<Steam>\amethysttool\fingerprint\<component>\*.toml`; the current build's own first, then newest), and accepts the first result where at least half of the recorded functions migrated. The file is re-parsed with the loader's own parser (it must load back with exactly the migrated entries), written to `<Steam>\amethysttool\pattern\<component>\<sha256>.toml` with the existing atomic writer and never over an existing file, and the hooks are installed from it in the same start. Steam's init thread waits at most 15 s; after that it carries on as before and the worker's file is used on the next start (the worker starts no new candidate after 60 s). Every exception stops at the worker's edge.
  - The file's first line marks it as auto-migrated. While the cached file carries that marker, `Load` still asks the mirrors on every start, and only a mirror body that parses to a non-empty pattern map replaces it (an HTTP 200 of junk, a captive portal, never does); otherwise the migrated copy is used. The shadow recorder never fingerprints a module running on an auto-migrated file, so unreviewed RVAs never become the base of a later migration.
  - When nothing usable is found, the behaviour is the old one exactly (popup, that DLL's hooks off). `auto_migrate = false` restores it unconditionally.
  - No fingerprint, no migration: fingerprints only exist where `[shadow] record = true` ran on an earlier build. The "Unsupported Steam Version" popup now says so.
  - Pure logic in `Utils/SteamMetadata/RuntimeMigrateLogic.h` (candidate order, threshold, marker, deadline loop, never-overwrite rule), 10 tests, including two stress tests: 3000 damaged fingerprint files never yield an RVA other than the recorded function's, and 8 threads migrating and persisting at once (some with a failing writer) leave the old build's pattern file and the fingerprint byte-identical, the new entry complete, and no temp file. `PatternRecorder::ReadDllVerified` is split out of the recorder and shared.
  - Measured on a real `steamclient64.dll` (sha256 `669fa08e…`, its own fingerprint): 16 of 20 functions migrate in about 1 s (Release), and all 16 entries (key, name, RVA) are identical to the published pattern file for that build. Not yet run on a real Steam update (an old fingerprint against a newer DLL).

### Fixed
- **The DLL now reports its version.** The popup diagnostics said `1.0.0`: `project(VERSION)` had never been bumped, and `OPENSTEAMTOOL_VERSION` was a CMake cache variable that `build.ps1 -Clean` kept, so a bump alone changed nothing. It is no longer cached (`-DOPENSTEAMTOOL_VERSION` still overrides the popup string; an older build directory needs `cmake -U OPENSTEAMTOOL_VERSION` once). `AmethystTool.dll` also had no Windows `VERSIONINFO` resource (file properties showed 0.0.0.0); it now has one, generated from `project(VERSION)` (`src/version.rc.in`). The two proxy DLLs still have none.
- The comments that said nothing reads the shadow fingerprints (the `[shadow]` section of `amethysttool.example.toml` and the header written into each fingerprint file) now say the runtime auto-migration does. Fingerprint files already on disk keep the old header.
- **`pattern_migrate` wrote a file `PatternLoader` could not read.** It emitted `[Name]` tables; the loader only reads tables keyed by the FNV-1a hash of the name (`[0xC37F2D8E]` with `name = "..."`), so a v1.5.0 candidate loaded as empty. It now writes the loader's format, the same file the runtime migration writes.
- **`pattern_migrate --required <old pattern TOML>` took the hash keys for function names** (every function was then "not in the fingerprint file"). It now reads the `name = "..."` lines; a plain `[Name]` header still counts. 2 new tests in `pattern_migrate_cli_test`. Verified: 684/684 tests (668 + 16).
- **M1: the injected package's `AppIdVec` is no longer edited from the `.lua`/config watcher threads.** `NotifyLicenseChanged` only raises a flag; the next `CheckAppOwnership` applies the queued additions/removals on its own (Steam) thread, the place the initial fill has always run. Limit, stated plainly: `CheckAppOwnership` runs on more than one Steam thread and Steam's readers take no lock we can take, so a reader on another Steam thread can still see the vector mid-edit; what is gone is the writer on a thread Steam never schedules against. A `.lua` change now applies on Steam's next ownership query instead of immediately.
- **M2: the appinfo gate's `skip_flag` restore no longer writes through pointers kept across Steam's license pass.** Each raised id is looked up again (`GetOrAddAppData`, look-up only) and the flag is cleared only when Steam still returns the very entry that was raised; an entry Steam freed or replaced is left alone. 4 new tests in `gate_skip_logic_test` (by id, gone, replaced, mixed); the logic test now also runs in the Linux CI.
- **M3: a PackageInfo of package 0 that Steam rebuilt is noticed.** `CheckAppOwnership` asks Steam for package 0 again at most every 2 s; when it gets another object, the injection is re-armed and the configured ids are filled into the new one (and the package marked changed). Diagnostics readers now read the pointer under the same lock. Limit: between a rebuild and the next check (≤ 2 s plus the next ownership query) readers still see the old pointer.
- **M4: `MarkLicenseAsChanged` for a `.lua` reload now runs on the `CheckAppOwnership` thread** (with M1), no longer on the watcher thread.
- Guards added after the `/cpp-review` of this change (no CRITICAL or HIGH found; these were MEDIUM): an exception in the deferred reconcile or the M3 check no longer unwinds out of the `CheckAppOwnership` detour into Steam (the change goes back to pending); the fill, the M3 check and the reconcile never run from a `CheckAppOwnership` nested inside Steam's license pass (whether Steam does that is unproven; the work waits for the next call outside it); the reconcile asks Steam for package 0 right before writing and refills first if the object changed; the gate never raises a flag on an appinfo cache other than the one Restore looks up.

## [v1.5.4] - Hotfix

Replaces the published v1.5.3: same behavior, plus three crash paths found by a read-only audit of it (no CRITICAL or HIGH finding). Only the DLL changes.

### Fixed
- **`CheckAppOwnership` no longer dereferences a null `AppOwnership`.** The lua override is skipped when Steam passes null; the original result is returned.
- **A `.lua` or `.acf` file name with a character outside the ANSI codepage can no longer throw.** `path::string()` throws `system_error` on MSVC in that case (reproduced with ACP 1252). `LuaConfig.cpp` now uses `PathToUtf8`; `VersionPinLogic.h` uses a guarded `PathStr` that falls back to `<unknown>`. In the DLL this only happened in Debug builds (the logging that formatted the name is compiled out of Release); `version_pin` was affected in any build.
- **The `.lua` and config watcher threads can no longer take Steam down.** An exception escaping a `std::thread` body calls `std::terminate`; both bodies now catch everything and log it.
- Verified: 668/668 tests in Release and Debug, warnings 9/8, `TokeerUri` at ordinal 1, static `/MT`. No new test: the `path::string()` throw needs a non-ACP name on Windows, and the logic tests also run on Linux.

## [v1.5.3] - Unreleased

### Fixed
- **A download Steam resumes by itself at startup no longer fails with "Invalid content configuration" for lua apps** (the known issue recorded in v1.5.2). Two separate causes, both found by reading `steamclient64.dll` (sha256 `669fa08e…`; the RVAs below are for that build) and both needed:
  - **The ownership index was never rebuilt after our injection.** `CheckAppOwnership` does not read package 0's `AppIdVec`; it reads a separate appId -> license index in `CUser`, which Steam rebuilds only from its own `RunFrame`, and only when a flag in `CUser` is set. `MarkLicenseAsChanged` never sets it. Steam's handler for "appinfo update finished" (RVA `0xA10BC0`) does, but only when that update reports at least one app: that is why every earlier observation healed only after `apps updated N>0`, and never on a start with `apps updated 0`. Now, after marking package 0 changed, we call that handler (found by an embedded signature that must match exactly once) with `{result 1, apps 1, packages 0}`. It only stores the flag word; Steam then runs `ProcessPendingLicenseUpdates` and the rebuild on its own thread. We no longer call `ProcessPendingLicenseUpdates` ourselves (it also ran on the `.lua` watcher thread, where a rebuild would race the readers of an unlocked tree).
  - **The pass that rebuilds the index stops at an appinfo gate.** It asks for every app of every licensed package and gives up at the first one with an empty SHA and no skip flag. In the test set 243 of 482 ids were depot ids with no appinfo, so the pass never got past them (Steam normally flags them "known unknown" only on its full-data PICS pass, which is part of why it healed only after an update). While that pass runs, and only then, those entries get the skip flag (`GetOrAddAppData` + `ProcessPendingLicenseUpdates` hooks, both optional, in their own detour transaction), and exactly the flags we raised are put back when it returns. Raised for good, a freshly added real Lua game could read as "known unknown", and `MarkLicenseAsChanged` clears the flag for the whole package anyway.
  - **Measured on a live Steam (2026-11-19, Debug build, `log.level = "trace"`, South Park 213670 partly downloaded and left that way when Steam was closed), on starts with `apps updated 0`, the case no earlier build healed:**
    - The trigger alone (no gate hook), 2 starts: 213670 stayed `existInPkgs=0`; one start was watched for 2 min 13 s.
    - With the gate hook, 2 starts: the pass raised the flag on 226 ids, `existInPkgs` went 0 -> 1 about 1.4 s and 1.5 s after the trigger, `BuildDepotDependency` saw 8 depots, and Steam's own auto-resume (`Priority Auto Update`) started the download with no error. 0 error lines in any log.
    - Clearing `appinfo.vdf` (what the GUI's "clear content cache" does) also healed it, by the old route (`apps updated 469`); it was not involved in those two starts.
  - **Limits, stated plainly:** two clean starts is a small sample. That the gate stops at an empty SHA with no flag is read from the disassembly and from the effect, not from Steam's source. The handler signature is embedded for this Steam build family; if it does not match, a warning is logged once, the trigger is skipped, and behavior is as in v1.5.1. If the gate hooks cannot be installed the trigger still fires. Clearing the content cache stays a valid fallback.
  - Pure logic in `Hook/IndexRebuildLogic.h` and `Hook/GateSkipLogic.h`, 7 new tests. `PatternLoader::FindUniqueSignature` is new. The never-enabled `GetOrAddAppData` hook in `Hooks_Misc.cpp` and `CAppData::IsUnresolvedAppInfo` are removed; `bSkipFlag` and `sha1Hash` offsets are pinned by `static_assert`.
- **Not done, by decision:** building `pDepotInfo` ourselves from the `.acf` (the idea left open in v1.5.2). Read against the disassembly it is unsafe (the `.acf` lists only depots already staged, the allocator it needs is not a verified interface) and the real cause was elsewhere.

### Tests
- `CompatAliasFileTest.ConcurrentApplyNeverExposesAPartialAliasOrLeavesTemps` failed about 1 in 10 Release runs (3 of 30 measured). It required one `Apply()` call to report both the DLL and the TOML as written, which does not hold when 8 threads race (the call that writes one can find the other already current). It now requires one reported write per alias; 0 of 200 runs fail. The code was right, the criterion was wrong (PR #9).

## [v1.5.2] - Unreleased

> **Fixed in v1.5.3 (entry above).** What follows is the investigation as it stood at the time.

### Known issue (investigated, not fixed; no code change in this entry)
- **A download Steam resumes by itself at startup can still fail with "Invalid content configuration" for lua apps.** Reproduced on a live Steam on 2026-11-19 (Debug build, `log.level = "trace"`, South Park: The Stick of Truth, app 213670, download paused before closing Steam). `content_log.txt` shows `Failed building depot dependency (Invalid content configuration)`; our log shows `BuildDepotDependency` seeing 0 depots for the app and the empty-list guard rejecting the call, as designed.
  - Measured on that Steam: its raw `CheckAppOwnership` answer for the injected lua apps (213670 and about 450 others) stays "in no package" (`existInPkgs=0`) from startup on. Only apps already native to package 0 (the Steamworks Common Redistributables, 228983 and similar) answer "package 0". `AppIdVec` on our side is correct and sorted (the app is in the injected package, `sorted=true`).
  - What did not help, all measured: (1) repeating `MarkLicenseAsChanged` + `ProcessPendingLicenseUpdates` from a thread of our own, 10 times, 1.5 s apart (about 19 s): no injected app ever turned fresh, two runs. An earlier version that stopped on the first "package 0" answer from any app was wrong too: a native app ended it after one refresh. (2) A refresh after a real change of the vector, from the `.lua` watcher about 1 min 50 s after startup (`NotifyLicenseChanged: 1 added`, a probe `.lua` created while Steam was running): Steam's next attempts at the app, 40 s later and again after a restart, failed the same way.
  - Not understood: why a refresh from the `.lua` watcher 83 s after startup turned the same apps fresh in the first trace of 2026-11-19 (the observation that started this work; a manual Resume 2.5 min after startup then worked), and did not in the later runs. One difference is not ruled out: the first trace ran a v1.5.1 Debug build, the later runs ran the v1.5.2 test build with the extra refresh worker. A control run of the plain v1.5.1 build, repeating the "touch a `.lua` after about 80 s" step, was not done. In the later sessions Steam's own retries of the download also failed, so "click Resume" worked once, after the index had healed, and is not a reliable workaround.
  - The attempt (a worker thread with a per-app latch and a 15 s budget) was not shipped: it does nothing measurable and was removed from this release. It is kept, with its tests, on the branch `v1.5.2-race-fix` (closed PR #7).
  - Idea not tried, to be weighed for v1.5.3: when Steam returns 0 depots for a lua app, build the depot list ourselves from the `.lua` data instead of failing the call. It needs fields we do not have a source for (depot sizes) and the structure layout, so it is risky; it should start from a trace, not from a guess.

## [v1.5.1] - Unreleased

### Fixed
- **"Invalid content configuration" on lua apps: package 0's `AppIdVec` is now kept in ascending order.** The Debug trace of 2026-11-19 measured it unsorted: of 636 ids, Steam's own 196 were in perfect ascending order and the 440 lua ids appended after them (in `unordered_map` order) held 176 inversions, while `BuildDepotDependency` kept returning 0 depots for Undertale (391540 at index 495, its depots at 305, 625 and 626). Steam keeps its own part sorted, so the vector is presumably looked up with a binary search, which misses ids that sit out of place; that mechanism is inferred from the effect, not read from Steam's code. Which ids were out of place depended on the set of `.lua` files (the `unordered_map` order changes as games are added), which is why the failure came and went between sessions and between games.
  - **Result on a live Steam (same install, same `.lua` files, same appinfo; Debug build, 2026-11-19):** before, every attempt was rejected by the empty-depot-list guard; after, 0 rejections and 0 "returned 0 depots" over 85 `BuildDepotDependency` calls for 7 apps. Undertale installed (`finished update, 1 mounted depots (BuildID 4279148) : 391541`, 219 files), Dave the Diver passed the configuration step and began downloading 5.27 GB, South Park: The Stick of Truth (213670, added during the session, which exercised the reconcile path: `AppIdVec after reconcile is sorted. Size: 653`) began downloading. One session; more games to confirm.
  - Initial injection: only ids the vector does not hold yet are appended (no duplicates), then the whole vector is sorted in place (`std::sort` over Steam's own buffer; the vector is never replaced).
  - Reconcile: removals use an order-preserving shift instead of `CUtlVector::FindAndFastRemove` (swap with the last element, which unsorted the vector by itself); the vector is sorted again after additions. `FindAndFastRemove` itself is unchanged in `Steam/Structs.h`.
  - Pure logic in `Hook/InjectedAppIdLogic.h`, 12 tests in `injected_app_id_logic_test`. The order trace now logs before and after the sort.
  - Known limit: Steam's threads read the vector with no lock we can take, so a reader can see it mid-sort, as it could already see it mid-append. Marshalling the edit onto the reading thread is the upgrade path.

### Added (diagnostics only, Debug builds)
- **PICS reply logging** (`pics.log`), to check why a lua app can come back with 0 depots ("Invalid content configuration"). Field test 2026-11-19 (Undertale 391540, Dave the Diver 1868140): the PICS request goes out with `access_token: 0` for every app and the hook logs "no apps need token injection", because Hubcap `.lua` files carry `addappid(id, 1, "<depot key>")` and no `addtoken`, while `BuildDepotDependency` then sees 0 depots for an app whose appinfo is present (`pSteamApp`/`pBuildId` valid). The reply was never logged, so "no token, so no depots" was a hypothesis.
  - `CMsgClientPICSProductInfoResponse` (8904): for each lua-declared app, a trace line with `token_sent`, `missing_token`, `only_public`, buffer size and the depot count read from the appinfo buffer (`n/a` for a binary buffer); a warning when the app came back with `missing_token`, an empty buffer or 0 depots; a warning for a lua app in `unknown_appids`; one debug summary per reply (apps, unknown, missing_token, lua apps, empty lua apps, response_pending, http_host). Other apps are only counted.
  - `CMsgClientPICSAccessTokenResponse` (8906): which lua apps the server granted a token for and which it denied.
  - Pure logic (depot counter for text VDF, "came back empty" decision) in `Hook/PicsDiagnosticsLogic.h`, tested by `pics_diagnostics_logic_test`. The two reply messages are parse-only definitions in `proto/steam_messages.proto` (field numbers from the public Steam protobufs; unverified against a live reply until the first run, where a lua app that never shows up in the trace would point at a wrong number).
- **First field run (2026-11-19) refuted the token hypothesis**, and showed two false alarms in this very logging, both fixed: a `meta_data_only` reply has no buffer by design (the appinfo comes over HTTP from `http_host`), so `buffer=0B` is no longer reported as "no depots"; and `unknown_appids` is only counted, because Steam asks for depot and DLC ids as if they were apps. Facts from that run: the PICS reply for Undertale had `missing_token=false` and a valid change number, Steam's own `appinfo_log.txt` shows "0 received, N denied" for tokens also in sessions where the install worked, and `appcache\appinfo.vdf` already held the full appinfo (4 depots) for Undertale while `BuildDepotDependency` still returned 0.
- **AppIdVec order diagnostics** (trace, Debug builds), for the hypothesis that the injection leaves package 0's `AppIdVec` unsorted (ids appended in `unordered_map` order by `LuaConfig::GetAllDepotIds`; `FindAndFastRemove` swaps the last element into the hole) and that Steam may look ids up in it with a binary search. Observation only, nothing is reordered:
  - `Hooks_Package`: after the initial injection and after each reconcile, one trace line, `AppIdVec after <when> is sorted. Size: N.` or `AppIdVec is NOT sorted (after <when>). Size: N, inversions: K, first at [i]: a > b.`, with the split between Steam's own part and the appended part on the initial injection. Never the ids themselves.
  - `BuildDepotDependency reject` trace lines now carry `AppIdVec pos=<index>/<size>` for the app and each lua id above it (`-/<size>` when absent) and `sorted=`, so a rejected app can be located in the vector.
  - Pure logic in `Hook/AppIdVecOrderLogic.h` (`app_id_vec_order_logic_test`); `luaconfig_concurrency_test` gains a test that `GetAllDepotIds` does not return ascending order (declared ascending and descending, they never both come back ascending), the reason a future fix has to sort explicitly.
- Nothing changes in Release (the handlers are compiled out and the replies are not parsed), and the token injection (`HandleSend`) is unchanged: it still injects only when the `.lua` has `addtoken`. The fork cannot mint a token: PICS access tokens are issued by the server per account, and the injection has been this way since the first commit of the fork (inherited from OpenSteamTool; no bypass for token 0).

## [v1.5.0] - Unreleased

Independence and stability. Scope and rationale: [docs/ROADMAP-v1.5.0.md](docs/ROADMAP-v1.5.0.md).

**Summary.** Four pieces: manifest provider **failover** (on by default, `failover = false` to opt out); **`version_pin`**, an offline tool that pins an installed game version; the shadow **recorder** (`[shadow] record`, off by default) that fingerprints the resolved Steam functions; and **`pattern_migrate`**, an offline tool that finds those functions in a newer Steam DLL. The release package ships both tools in a `tools\` folder (`release.ps1`). CI: clang-tidy now analyses only the v1.5.0 code (`SteamMetadata` and its tests) with the noisy legacy checks off. The recorder and `pattern_migrate` have not run against a real Steam build yet; runtime migration is deferred to v1.5.1. README ES/ZH carry a "translation pending" note; the English README is the reference.

### Added
- **Embedded IPC spec.** The 6 IPC methods in use (`IClientUser` x4, `IClientUtils` x2) are compiled in (`Utils/SteamMetadata/IPCEmbedded.h`). `IPCLoader::Load` now tries the cache by SHA, then the embedded table, then the mirrors. The table is used only if all 12 `funcHash`/`fencepost` constants are found in the loaded `steamclient64.dll` `.text`; otherwise it falls through to the mirrors as before. A Steam update no longer triggers an IPC request when the table verifies.
- **Manifest provider failover (`[manifest] failover`, on by default).** If the configured provider fails, the request code is fetched from the next one (`wudrm` then `steamrun`) within a ~10 s total budget (best effort; Steam's 12 s wait is the hard stop). A provider that gives no answer or answers 5xx is skipped for 5 minutes; a 404, a 429 or an unreadable answer only moves on to the next provider. A code of 0 is not an answer. A `url_template` override is never swapped for a built-in provider. `failover = false` restores the single-provider behaviour.

- **`version_pin`, an offline tool that pins the installed version of a game** (`tools/version_pin`, logic in `Utils/SteamMetadata/VersionPinLogic.h`). It reads `steamapps\appmanifest_<appid>.acf`, takes the `InstalledDepots` manifests and writes `<appid>.pin.lua` with one `setManifestid` per depot into `config\stplug-in`. No hook, no network, not part of the DLL. `--appid <id>` or `--all` (one of the two is required, so running it with no arguments pins nothing), `--steam-dir` (default: registry), `--steamapps` for another library, `--out-dir`, `--dry-run`, `--force`. It never overwrites a file it did not write without `--force`, writes through a temp file and a rename, and warns when another `.lua` pins the same depot to a different manifest (the file parsed last wins). Only digits parsed as numbers and a filtered game name reach the `.lua`, because `.lua` files run as trusted code inside Steam.

### Changed
- `README.md`: `setManifestid`'s third argument was documented as an explicit size; the engine ignores it and always uses 0 (`LuaConfig.cpp`, `lua_setManifestid`).
- `ManifestClient` no longer holds its mutex while it waits on the network or on a Lua `fetch_manifest_code*` call, so concurrent depot requests no longer queue behind each other.
- `RemoteToml::Fetch` is split into `LoadCached` (hash plus cache read, no network) and `FetchOnMiss` (mirror walk). Behaviour is unchanged.
- `IPCLoader::Load` takes the loaded steamclient module as a second argument (for the `.text` check). New `OSTPlatform::Memory::GetModuleSection` reads a PE section range from a loaded module.
- A cached IPC TOML that does not parse, or lists no interface, now falls through to the embedded table and the mirrors instead of ending in the "IPC spec missing" popup.
- **Pattern/IPC mirror chain leads with jsDelivr** (from upstream v1.0.9): jsDelivr madoiscool, then git.lua.tools, then GitHub raw madoiscool, then jsDelivr OpenSteam001, then GitHub raw OpenSteam001. Where `raw.githubusercontent.com` is unreachable it fails only after the connect timeout, and a cache miss runs before the hooks install. Upstream traced "invalid content configuration" to that window (~24 s there, because its loader was network-first). AmethystTool has been cache-first since v1.3.x, so only a cache miss (first launch after a Steam update) was exposed.
- The cache-miss walk (`RemoteToml::FetchOnMiss`, loop now `RemoteTomlLogic::WalkMissMirrors`) uses 2.5 s resolve/connect and 5 s send/recv instead of the 5/5/10/10 s defaults. The corrupt-cache refetch uses the same budget. Not measured on a host with several IPs, where WinHTTP may retry the connect per address.
- The background pattern revalidation skips a mirror that answers with the body already in the cache and tries the next one, so a jsDelivr copy that lags the repo cannot end the check (and start the 24 h throttle) before GitHub raw serves the fix.
- Not taken from upstream v1.0.9: its detached refresh on every launch. It would send the DLL hash on every start and overwrite a working cache without the H-1/H-1b checks.

### Privacy
- With failover on, a manifest `gid` (and depot id for depot-aware providers) is sent to the next provider when the first one fails. Nothing extra is sent while the first provider answers. Set `failover = false` to opt out.
- The embedded IPC table removes the IPC spec request (which carries the `steamclient64.dll` hash) on a Steam update, whenever the table verifies.
- On a cache miss the DLL hash now goes to jsDelivr first instead of GitHub. Same data, different first recipient. No request is added to a launch with a healthy cache.

### Tests
- 519 to 525: `remote_toml_logic_test` checks that jsDelivr precedes GitHub raw for each repo and drives `WalkMissMirrors` through a fake network (unreachable GitHub raw, a repo that lacks the hash, everything down, empty chain), asserting every request gets the 2.5/2.5/5/5 s budget and what a dead host costs. Also in the Linux logic-test job, which was not run locally. The skip-identical-body path in `FetchRemoteOnly` has no unit test (WinHTTP).
- 384 to 519. `version_pin_logic_test` (the VDF parser including every truncation of a real manifest, depot extraction, Lua output with hostile game names, conflict scan, and the write path on disk) and one test in `luaconfig_concurrency_test` that feeds the tool's output to the real `LuaConfig`. `version_pin_logic_test` is also in the Linux logic-test job (ASan + UBSan), which could not be run locally. Earlier in v1.5.0: `ipc_embedded_test` (verification on synthetic buffers; the table must match the registered handlers and the IDL), `module_section_test` (PE section lookup against the test binary and kernel32, plus forged-header cases on a synthetic image next to an unreadable page), `manifest_failover_logic_test` (chain, budget, timeout capping, retry rule, circuit breaker and the whole walk with a fake clock and fake providers). Windows suite only: not yet added to the Linux logic-test job, which could not be run locally.

### Field test (2026-11-18, one Steam install, Debug build)
- **Failover, Atomic Heart (668580):** the download started (`Downloading 162791 chunks for depot 668581`) with no `Access Denied`, where v1.3.x failed 13 times on 2026-10-27. Which provider answered is not known: `manifest.log` is rewritten at every Steam start and was overwritten by the next session.
- **Undertale (391540), worked around:** `Failed building depot dependency (Invalid content configuration)`, produced by the `BuildDepotDependency` empty-list guard (14 rejections in 5 s, over 2 sessions).
  - Ruled out: the `.lua` (3 depots with keys and `setManifestid`), the cached appinfo (has the 3 depots and the same gids, and was not being refreshed: `apps updated 0`), hook timing (hooks were in place 5 s before), and a real license owning the app without depots.
  - The same app installed with 1 mounted depot on 2026-09-25, 10-08, 10-09 and 10-15. Since then both the DLL (pre-v1.3.3 to v1.5.0; no hook change after v1.4.0) and the Steam client (build 1794536281) changed.
  - The guard's "appinfo mid-refresh" wording does not fit here: the list stays empty. Not changed: without the guard Steam records a "0 mounted depots" install, as on 2026-09-13/14.
  - Trace run (00:24, v1.5.0 Debug, appmanifest deleted first): **installed** (`finished update, 1 mounted depots (BuildID 4279148) : 391541`). Every call for 391540 returned 1 depot, both those with `pSteamApp=0x0 pBuildId=0` and those with `pBuildId=4279148`, and the guard never fired. So calls with a null `pSteamApp` do not explain the empty list, and the guard was not changed.
  - At 00:26, with the v1.4.0 DLL, Steam found the files missing, uninstalled, and the reinstall failed again with the same error. The failure is intermittent: v1.5.0 failed at 00:15 and 00:17 and worked at 00:24.
  - Failing trace (00:31, v1.5.0): all 38 calls for 391540 returned 0 depots, including the install calls with a real `pSteamApp` and `pBuildId=4279148`. A retry 3 minutes into the same session failed the same way, so it is not a startup window: the empty list holds for the whole session. In that session other Lua apps (3357650, 4115450, 5072430) got their depots, so the injected license is not broken in general. Cause still open.
  - Ownership trace (00:47, failing session, new trace logging): Steam answered 391540 and its depots 391541/391542/391544 exactly as it answered the Lua apps that got depots in the same session (3357650, 4115450, 5072430, 668580: `result=true pkg=4294967295 existInPkgs=0`, app `releaseState=4`, depots `releaseState=0`). All took the injected branch, and at the rejection the app and all 3 depots were in the injected package and not marked owned. Ownership is ruled out. The difference lies in how Steam builds the list from appinfo and the user config, which this DLL does not see.
  - **Resolved by clearing Steam's app info cache (08:12, v1.5.0 Debug).** With `appcache\appinfo.vdf` and the appmanifest deleted, Steam found no cache (`failed to open file`) and fetched everything again.
    - Access tokens: 51 of 53 granted. Every earlier session logged 73 requested, 0 received.
    - The rebuilt cache held 462 apps; the old one held 1430.
    - Undertale installed (`1 mounted depots ... 391541`) with no rejection: every call returned 1 depot.
    - The EULA flag stayed `"391540_eula_0" "0"`, so the EULA is ruled out.
  - Likely cause: stale local app info. This rests on a single run and was not reproduced; the 00:24 session also installed without clearing the cache.
  - Workaround documented in the README (all three languages) under "Invalid content configuration when installing a Lua-added game". The guard is unchanged.
- Trace logging added for this (Debug + `log.level = "trace"` only, compiled out in Release): Steam's own ownership answer per Lua id in `CheckAppOwnership`, and the ownership state of the app and of the Lua ids just above it when the guard rejects.

### Added (shadow recorder, pillar 4)
- **`[shadow] record` (off by default): the fingerprint recorder.** Once per Steam build, after hook install and only when every required function resolved, a background thread (low priority, every exception caught) works on a copy of the resolved `(name, RVA)` list taken under the existing `PatternLoader` mutex, so it shares no lock with the hooks. It reads `steamclient64.dll` / `steamui.dll` from disk and writes `<Steam>\amethysttool\fingerprint\<component>\<sha256>.toml` through a temp file and an atomic rename (`RemoteToml::ReplaceCacheFile`). Per function: name, RVA, `.pdata` size, the first ~64 bytes of code with call/jump and RIP-relative displacements masked, how many times that prefix matches, and the known functions it calls. Local only, nothing is sent, nothing reads the files yet. Code: `PatternRecorderLogic.h` (decision, PE layout, file text), `PatternRecorder.cpp` (disk side), `PatternLoader::StartShadowRecording`.
- **Read from disk, not from the loaded module** (the roadmap said mapped sections): by the time the recorder runs the hooks are installed, and an inline detour overwrites the first bytes of exactly the functions being fingerprinted. The file on disk keeps the original bytes and is what the SHA-256 in the file name comes from. The file is read once into one buffer and its SHA-256 is compared with the one the file will be named after, so a DLL that Steam replaced after it was hashed is refused instead of being recorded under the old name (the review found this window; "already recorded" would have kept the wrong file forever). Sizes are capped (file 256 MB, `.text` 64 MB, `.pdata` 32 MB) and every range of the PE headers is checked against the file size. Not guarded: the RVAs are the ones the hooks resolved, which come from the pattern TOML RVA-first without a signature check, so a stale TOML RVA would be fingerprinted as it is.
- **Off by default** because the files only matter to someone running `tools/pattern_migrate` and cost a ~20 MB read per Steam build. A maintainer turns it on in their own config before the next Steam update.

### Added (shadow migration tool, pillar 4)
- **`tools/pattern_migrate`, an offline executable that finds the recorded functions in a newer Steam DLL** (not part of the DLL; logic in `Utils/SteamMetadata/PatternMigrateCliLogic.h` over the existing `PatternMigrateLogic.h` engine). `--fingerprint <file.toml>` is a file the recorder wrote, `--dll <steamclient64.dll|steamui.dll>` is the NEW DLL, read from disk and never loaded, `--out <file.toml>` is the candidate pattern file, `--required <A,B,C | old-pattern.toml>` lists the functions that must migrate (a comma list, or an old pattern TOML whose `[Name]` tables are the list), `--force` replaces an existing `--out`.
- **Output.** One report line per function on stdout (`migrated`, `ambiguous`, `not found`, `size mismatch`, `calls mismatch` or `needs manual`, with the reason). The candidate TOML is in the steam-monitor format, `[Name]` with `rva` and `sig`, and holds only the functions that migrated; the others are comments. The `sig` is the recorded masked prefix, which the engine already proved matches the new image exactly once. Exit 0 only when every required function migrated and at least one function did; 1 is bad arguments; 2 is a required function not migrated (the file is still written, so the rest can be reviewed) or nothing migrated (no file); 3 is a file that could not be read, parsed or written.
- **It never writes into a Steam folder.** `--out` is refused when it, or any folder above it, holds `steam.exe`, when it is one of the inputs (`--fingerprint`, `--dll`, or an old pattern TOML given to `--required`), when it is a directory, or when it exists and `--force` was not given. Any file-system error while checking refuses. Paths stay `fs::path` from `wmain` to the file system (a folder name outside the ANSI code page does not throw). The write goes through a temp file and a rename (`CompatAliasLogic`'s, as `version_pin` does). Name the result `<sha256 of the new DLL>.toml`, review it, try it by hand in `<Steam>\amethysttool\pattern\<component>\`, then publish it to a mirror of your own.
- **The fingerprint reader is strict.** It reads exactly what the recorder writes and rejects anything else (a wrong version, a signature it cannot parse, a function without `rva`/`sig`, a name given twice, a function name outside `[A-Za-z0-9_]`, since names become table headers of the output) instead of guessing. `component`, `sha256`, `skipped` and `calls` are validated too (a control byte in them would reach the terminal), a key given twice is an error, and a UTF-8 BOM or CRLF is accepted. Sizes are capped (fingerprint file 8 MB, DLL 256 MB, 512 functions, 256 items per list: every function costs a scan of `.text`).
- Not done: the tool and the recorder have not run against a real Steam build yet; runtime migration is deferred to v1.5.1.

## [v1.4.0] - 2026-11-06

### Added
- **Steam Workshop for Lua-managed apps.** License/access errors on a fixed list of Workshop and RemoteStorage callbacks are rewritten to OK, only for apps added through Lua and only for the game process that made the call (`Hooks_IPC_ISteamUGC.cpp`, decision logic in `UgcLogic`). Log-only `IClientUGC` diagnostics in Debug builds.
- **LuaConfig concurrency tests** against the real `LuaConfig.cpp` and real Lua, with HTTP faked on a latch so the interleavings are deterministic. A new `Linux logic tests` job runs them under ThreadSanitizer and ASan+UBSan with Lua instrumented (`src/tests/linux/luaconfig`), since MSVC has no TSan.

### Fixed
- **LuaConfig data races.** All config state is guarded by one `std::shared_mutex`; accessors return copies. The Lua interpreter is guarded by `g_luaMutex`, with a per-call coroutine so the lock can be released around `http_get`/`http_post`.
- **Reload gap.** A reload no longer unloads a file before parsing it: mutations are staged and committed under one exclusive lock, so readers see the old file or the new one. A file that cannot be opened, is empty or ends mid-statement keeps the loaded version.
- **Injected license list.** This DLL's accesses to `AppIdVec` are serialized, the initial fill runs once, and `NotifyLicenseChanged` reconciles against the current config instead of replaying its queues, which could leave duplicate or stale ids.
- **3 pre-existing crashes:** Lua strict-mode `__index` panic (lookups outside `lua_pcall` are now raw), null pointer on a non-string `http_get`/`http_post` header entry (the entry is skipped), use-after-free when a second license list arrived mid-walk (handed over under a mutex and walked as a private copy).

### Changed
- An emptied `.lua` file no longer unloads its games while Steam runs; delete the file instead, or restart Steam.
- `fetch_manifest_code` and `fetch_manifest_code_ex` must be raw fields of `_G`; defining them behind a custom metatable is no longer seen. Not a security boundary: `.lua` files remain fully trusted code.

### Known limitations
- Steam's own threads read the injected `AppIdVec` without any lock this tool can take, so changing it during a reload can still race with them.

## [v1.3.6] - 2026-11-04

Hotfix. Built from the v1.3.5 tip (the `main` branch predates v1.3.4 and carries neither this changelog nor the Linux CI).

### Removed
- **Family Share bypass** (Steam validates Family Sharing server-side; suppressing its enforcement messages on the client causes logouts). `Hooks_NetPacket.cpp` no longer drops either of the two inbound messages the bypass cleared by replacing their body with an empty one (`Hooks_NetPacket_FamilySharing::ClearBody`, now deleted):
  - `FamilyGroupsClient.NotifyRunningApps#1` (eMsg 147 service job, `HASH_JOB_NotifyRunningApps`),
  - `CMsgClientSharedLibraryStopPlaying` (eMsg 9406).
  Both now reach Steam untouched, so a borrowed library is locked while its owner plays, as Steam intends. There was no TOML key for this, so there is no config default to change and no config migration.

### Kept on purpose
- `AppOwnership::bFamilyShared` (`Steam/Structs.h`) and the `CFamilyGroupsClient_NotifyRunningApps_Notification` / `CMsgClientSharedLibraryStopPlaying` definitions in `proto/steam_messages.proto` are read-only layout/parse definitions and stay, so the struct ABI is unchanged. Nothing ever wrote `bFamilyShared`.
- `CheckAppOwnership` (`Hook/Hooks_Package.cpp`) still sets `bOwnsLicense = true` for Lua-added apps. That is local ownership state (it is what makes DLC of a Lua-added game show as owned) and never leaves the client, so it is not part of this change.

### Changed
- `README.md`, `README_ES.md`, `README_ZH.md`: the "Family Sharing" bullet no longer advertises the bypass.

### Tests
- No test changes. The removal is structural (two `case` labels, one helper and one hash constant deleted from the Windows-only `Hooks_NetPacket.cpp`), so there is no remaining decision to unit-test; the Linux pure-logic suite is untouched (19 files / 259 tests). Needs an MSVC build (`build.ps1`) before release.

## [v1.3.5] - 2026-11-03

Validated locally: 349/349 tests in Release and Debug, warnings 9/8, ABI TokeerUri ordinal 1, CRT /MT.

### Added
- **Denuvo compatibility mode (`[compatibility] denuvo_aliases`, off by default).** The official Denuvo activation flow (TokeerDRM + LuaTools Validator) only recognises the upstream engine by its file names next to `steam.exe`, so fork users got *"Set up your activation engine first"*. When enabled, AmethystTool drops `OpenSteamTool.dll` (byte copy of `AmethystTool.dll`) and `opensteamtool.toml` (copy of `amethysttool.toml` behind a 3-line marker header) at Steam startup. Nothing in AmethystTool reads the aliases; no network or registry access is involved. Policy and file I/O in `Utils/Config/CompatAliasLogic.{h,cpp}`, called from `dllmain.cpp` (`ApplyCompatibilityAliases`) right after `Config::Load`.
  - Never overwrites a file it did not create: an existing `OpenSteamTool.dll` is "ours" only if it contains the `amethysttool.toml` marker string (every fork build has it, upstream never does); an existing `opensteamtool.toml` only if it starts with the marker header. Anything else is left untouched and logged as a warning.
  - Aliases it did create are refreshed when they differ (e.g. after an update), including a hand-renamed older `AmethystTool.dll`.
  - Writes go to a temp file and are renamed into place; every error is logged and init continues (fail-safe). Each call writes its **own** temp (`<alias>.<pid>-<n>-<tick>.amethyst-tmp`) -- see *Fixed* below.
  - `denuvo_aliases = false` stops maintaining the aliases but does not delete them. Read at startup only (not hot-reloaded).
- **`tools/enable-denuvo-compat.ps1`** (shipped in the release ZIP as `enable-denuvo-compat.ps1`): one-shot fallback that creates the same aliases without editing the TOML (Steam path from `HKCU:\Software\Valve\Steam\SteamPath`, overridable with `-SteamPath`), same safety rules and byte-identical marker header as the DLL. `-Remove` deletes only aliases AmethystTool created.
- **Linux CI for the pure-logic tests** (`.github/workflows/linux-logic-tests.yml`, project in `src/tests/linux/`). Every push (any branch) and pull request builds and runs the dependency-light unit tests on `ubuntu-latest` under AddressSanitizer + UndefinedBehaviorSanitizer, with no MSVC: 19 test files / 259 tests today. It complements, and does not replace, the Windows `CI` workflow (real DLL + full test executable). `encoding`, `hash`, `manifest_cache_logic` (need `<windows.h>`), `net_packet_logic`/`license_list_logic` (protobuf + Windows `MemoryQuery`), `donate_config_logic` (toml++) and `numbers` stay Windows-only; `compat_alias_logic_test` uses a Linux stand-in for `Encoding.h` (paths are already UTF-8 there). A status badge was added to `README.md`.

### Changed
- Denuvo Compatibility Mode: field-validated against the official LuaTools Validator (2026-11-03); DLL-generated aliases are recognised as `OpenSteamTool (official)`.
- **One active AmethystTool image per Steam process.** `DllMain` now claims a per-process named mutex (`Local\AmethystTool.Active.<pid>`) before starting the init thread; a second image of the same binary (e.g. the `OpenSteamTool.dll` alias loaded by a leftover upstream proxy) stays inert instead of installing every detour twice. `DLL_PROCESS_DETACH` cleanup runs only in the owning image. Fail-open: if the mutex cannot be created, behaviour is exactly as before.
- **Decision logic split out of `Hooks_NetPacket.cpp`** (no behaviour change; the hooks keep all I/O, locking and `invokeOriginal`):
  - `Hook/AchievementsLogic.{h,cpp}` -- `RequestedAccount`, `ShouldSkipReconstruction` (a friend's page, or nobody logged in, keeps Valve's reply), `ShouldRebuildReply`, `ShouldHoldReply` (reply beat its schema and the queue has room), `ShouldReleaseHeld` (8 s timeout), `ShouldKeepCachedSchema` (a hash_only reply must not wipe a cached schema); owns `kHoldTimeout` / `kMaxHeldUserAch`.
  - `Hook/RichPresenceLogic.{h,cpp}` -- `AppIdFromGameId`, `ShouldTrackAppId`, `DecideTrackAction` (inject / clear / defer-to-server / unchanged -- the "no flicker to Online" rule), `ShouldCaptureRpUpload`, `ShouldInjectRichPresence`, `WithRichPresenceFlag`, and the binary-KV1 parser `ExtractStringKVs` (moved verbatim).
  - Both are registered in `src/CMakeLists.txt` and `src/tests/CMakeLists.txt`. The "ExtractionParity" suites restate the old inline expressions and compare them with the extracted functions over the whole input domain.
  - `ShouldHoldReply` / `ShouldInjectRichPresence` take the parameters the code actually decides on (schema cached + queue size; tracked appid), not the `appId / account / isLuaGame` triple first sketched: the original conditions never consult those, and adding the lua check to the live-push patch path would have changed behaviour.

### Fixed
- **Concurrent `CompatAliasLogic::Apply` calls shared one temp file name.** Two `steam.exe` processes started close together (the main one plus a short-lived `steam://` forwarder or relaunch -- both load the proxies from the Steam folder; the per-process mutex does not span processes) could rename each other's half-written temp into place or find their own already moved. Reproduced with 8 concurrent writers x 60 rounds: 49 failed writes and 7 observations of a partial alias; after the fix, 0 and 0. Each call now writes its own `<alias>.<pid>-<n>-<tick>.amethyst-tmp`, the alias is written from the bytes already inspected (not a second `copy_file`, whose Windows `CopyFileW` also preserves the source's mtime), and orphans left by a process killed mid-write are swept once older than 10 minutes (exact name match, regular files only). A crash or kill can never leave a partial *alias*: only the rename publishes it. The PowerShell fallback is unchanged (one-shot, user-run).
- **H-1b: a pattern TOML could add an out-of-image RVA outside the missing set.** `EntriesAreConsistent` compared only entries the cache already had, and the revalidation only probes the missing *required* functions, so a mirror copy could *add* e.g. an optional function with a wild RVA that the next launch would hook unvalidated. `EntriesAreConsistent` / the map-based `ShouldReplaceCache` now take the module image size and refuse any new entry (outside the missing set) whose RVA is not inside it; signature-only entries are fine, an unknown image size fails closed. 9 tests, 3 of which fail without the check.
- `RemoteToml::FetchRemoteOnly` is now `[[nodiscard]]`.

### Tests
- `compat_alias_logic_test.cpp`: 31 tests (decision matrix, content predicates, file behaviour -- create, idempotent second run, real upstream install untouched, stale own copy refreshed, missing source DLL does not block the TOML alias, directory under the alias name, read-only decide helpers, non-ASCII Steam path through `Utf8ToPath` -- plus temp-name uniqueness/sanitising, deterministic write- and rename-failure injection, 8-writer concurrency, and the stale-temp sweep).
- `achievements_logic_test.cpp` (22) and `rich_presence_logic_test.cpp` (31): happy path / hostile input / false-positive guards for every extracted decision, the KV1 parser (truncation at every length against an exact-size buffer, deep nesting, UTF-8), and the parity suites.
- `pattern_refresh_logic_test.cpp`: +9 for H-1b (existing calls updated for the new `imageSize` argument).

## [v1.3.4] - 2026-11-02

> **Validated locally:** `build.ps1 -Clean` Release + Debug, 256/256 tests per configuration (213 + 43 new), warnings Release 9 / Debug 8 (baseline), `TokeerUri` @ ordinal 1, static `/MT` CRT.

### Added
- **Self-healing pattern cache.** A cached pattern TOML was never re-downloaded, so a mirror fix for an already-cached Steam build (a missing function added, a signature corrected) never reached the user until they deleted `<Steam>\amethysttool\pattern` by hand. Now, when a *required* function from a cached file fails to resolve, `PatternLoader::StartCacheRevalidation` re-checks the mirror chain on a background thread (2 s resolve/connect/send, 3 s recv per mirror; at most once per 24 h per file via a `<sha256>.toml.checked` stamp). The cache is replaced atomically (temp + `MoveFileExW`) only by a TOML that parses, keeps every function key the old file had and resolves at least one missing function; the user is then asked to restart Steam. A healthy cache never triggers a request. Opt out with `[remote] revalidate = false`. Policy in `Utils/SteamMetadata/PatternRefreshLogic.h`.
- **Corrupt cache entry self-repair.** A cached pattern TOML that parses to nothing is now re-downloaded synchronously like a cache miss (instead of failing every launch). Also gated by `[remote] revalidate`.
- If the `.checked` throttle stamp cannot be written, the background revalidation is skipped (otherwise the 24 h limit would degrade to "every launch").

### Fixed
- **Lock-order risk in RichPresence.** `ApplyGameFields` ran under `g_RPMutex` and could call `Hooks_Misc::GetGameNameByAppID`, which on a miss calls into Steam's AppInfo cache (unknown internal locks). The name is now resolved in `TrackSend` *before* taking `g_RPMutex`; under the lock only the new cache-only `TryGetCachedGameName` is used.
- **`g_GameNameCache` data race.** The game-name map was read/written from the send hook (OnlineFix, RichPresence) and the recv hook without a lock; it is now guarded by a leaf mutex that is never held across the Steam call.
- **Forge fallback probes ignored the active account.** Only the localconfig base checked the ticket's SteamID; the fallback probes (appid 7, 228980, seen tickets) could still pick a ticket issued to another account -> error 54. They now use the same check (`ForgeBaseCache::TicketBelongsToAccount`; unknown active account keeps the old behaviour).
- **Forge base ticket cache is now per account.** `AppTicket` cached the forge base for the whole session, so switching Steam accounts (or a Family Sharing session) without restarting Steam reused the old SteamID and caused Denuvo error 54. The cache (`Utils/Tickets/ForgeBaseCache.h`) now remembers which account it was resolved for, re-reads the active user on every call and re-resolves the base when it changes.
- **RichPresence data race (send vs. recv).** The send hook wrote the playing appid, local SteamID, per-app RP KVs and the manufactured inject packet while the recv hook read/wrote the cached self-PersonaState template and delivered the inject packet. All of that state is now guarded by `g_RPMutex`; `TryInject` copies the packet under the lock and calls the original recv outside it.
- **Achievements hardening.** Schema, held-reply and pending-frame state in `Hooks_NetPacket_UserStats` relied on an unenforced "RecvPkt thread only" assumption; it is now guarded by `g_AchMutex` (never held together with `g_JobMutex` or across the original recv call).
- Cosmetic: `RemoteToml.h` comment now describes the real flow (cache first, remote only on miss).
- Cosmetic: `PatternLoader` / `IPCLoader` log `cache hit` for the normal cache-first path and `cache fallback` only when the network failed and the cache was plan B (new `RemoteToml::Result::cacheFallback`, label via `RemoteTomlLogic::DescribeLoadSource`).
- The IPC-spec-missing popup now links to the active mirror `madoiscool/steam-monitor` (was `OpenSteam001`).
- `TokeerBridge.cpp`: added `<system_error>` (clang-tidy `misc-include-cleaner`).

### Security hardening (pre-merge audit, session 36)
- **H-1 — working patterns can no longer be rewritten.** Background revalidation only checked that the candidate TOML kept every function *key*, so a compromised mirror could move the RVA/sig of hooks that work today, as long as it also added a missing function. The candidate must now keep every non-missing entry byte-identical (name + rva + sig) (`PatternRefreshLogic::EntriesAreConsistent`). A candidate RVA counts as resolving a missing function only if it lies inside the loaded module image, and a candidate that carries a *new or changed* entry it cannot resolve for any missing function is refused outright (fail-closed). An entry identical to today's cached one doesn't block a partial fix, because it already installs no hook.
- **M-1 — no `std::terminate` from the revalidation worker.** The worker body and the `std::thread` creation are wrapped in `try`/`catch (...)`, so an exception there can no longer take Steam down.
- **M-4 — revalidation is https-only.** The background revalidation skips any non-`https://` mirror URL (`RemoteTomlLogic::IsHttpsUrl`). The cache-miss path and `[remote] url_template` itself are unchanged.
- L-1: `[[nodiscard]]` on `ReplaceCacheFile`, `TouchStamp`, `AccountKeyedCache::Store`/`HasValue`/`AccountId`.
- L-2: `MoveFileExW` now also uses `MOVEFILE_WRITE_THROUGH`; orphan `<sha256>.toml.<tid>.tmp` files are removed when a pattern module loads.
- L-3: `WIN32_LEAN_AND_MEAN` + `NOMINMAX` before `<windows.h>` in `RemoteToml.cpp`.
- L-4: the corrupt-cache refetch timeouts are named constants (`kCorruptCacheRefetch*TimeoutMs`).
- L-5: `static_assert`s on `AccountKeyedCache<T>` requirements; `ShouldReplaceCache` parameters renamed `existingKeys`/`candidateKeys`.
- L-6: the lock hierarchy is documented once, next to `g_RPMutex` in `Hooks_NetPacket.cpp`.

### Tests
- 43 new tests: `forge_base_cache_test.cpp` (14), `remote_toml_load_source_test.cpp` (6), `pattern_refresh_logic_test.cpp` (23).
- Not covered yet (planned for v1.3.5): I/O integration of `Revalidate` / `ReplaceCacheFile` / `TouchStamp`, and non-ASCII Steam paths in `CachePathFor` (audit M-3, partial).

### Decided
- **`[remote] revalidate = true` by default.** It is the fork's first automatic network behaviour beyond a cache miss, so the default was audited for privacy (v1.3.4 prep, session 34):
  - *Trigger:* only a cached TOML whose required function failed to resolve, the same condition that already shows the "Missing Signatures" popup; or a cached TOML that no longer parses. A healthy cache never makes a request.
  - *Data:* `GET <mirror>/pattern/<component>/<sha256>.toml` with no body, the same fixed `User-Agent` and `Accept-Encoding` as every AmethystTool request, and no cookies, account, path or machine data. The request is identical to the one a cache miss (first run, after a Steam update) already sends, so no new data leaves the machine.
  - *Limits:* at most one attempt per file per 24 h. The stamp mtime is UTC (`file_time_type`), so time-zone or DST changes don't affect it, and it survives restarts. If the stamp can't be written, the check is skipped. It runs on a background thread with 2 s / 3 s timeouts, fails silently and keeps the current cache.
  - *Opt-out:* `[remote] revalidate = false` restores the pre-v1.3.4 network behaviour exactly; the corrupt-cache re-download is gated too.
  - Defaulting to `false` would leave the people who need it (users stuck with a broken signature file) unaware of it, at no privacy gain, because the same request already happens on every Steam update.
- **Pattern refresh: self-healing revalidation, not a per-boot `HEAD` and not a URI.** A per-launch `HEAD`/`If-Modified-Since` would send the installed DLL hash to the mirrors on every Steam start (the exact thing cache-first avoids), add latency to every boot, and be unreliable anyway (jsDelivr caches for days; raw GitHub serves ETags, not dependable `Last-Modified`). A `amethysttool://refreshpatterns` action would be dormant in the default build like the rest of the scheme, so default users would gain nothing. Revalidating only when the cache is provably broken gives the fix automatically with zero cost in the normal case.
- `amethysttool://refreshachievements` stays **dormant** in the default build (the scheme is only registered when built with `-DOST_TOKEER_URL=...`): registering it would expose a web-invocable `rundll32` entry point with no default feature depending on it. Documented in `dllmain.cpp` and the READMEs.

### Not changed
- `[donate]`, `[cache]` and `[manifest] url` defaults; depot-aware → gid-only fallback.
- Upstream `madoiscool/BetterSteamTools` had no commits after 2026-10-30 (already ported in v1.3.3).

### Known limitations
- **The revalidation worker is a detached thread (M-2).** In the worst case it runs about 45 s per pattern module (5 mirrors × 2+2+2+3 s timeouts), plus however long the user leaves the "Signatures Updated" popup open.
  - It does **not** delay Steam's shutdown: at process exit Windows terminates the thread, and the atomic rename means no cache file is ever half-written.
  - The real hazard is unloading `AmethystTool.dll` mid-session (`FreeLibrary`, not a supported path) while the thread runs, which would crash.
  - `SteamDiagnostics` popups already use the same pattern.

### Static analysis
- clang-tidy (Windows, `-misc-include-cleaner`) over the 12 changed `.cpp`: no new defects on v1.3.4 lines; remaining hits are the existing style categories (`misc-const-correctness`, magic numbers, internal linkage). `Hooks_NetPacket.cpp` is analysed only partially: protobuf headers don't parse under the clang frontend (pre-existing).
