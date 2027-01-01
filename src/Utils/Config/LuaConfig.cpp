#include "dllmain.h"
#include "OSTPlatform/include/Encoding.h"
#include "OSTPlatform/include/Http.h"
#include "OSTPlatform/include/Numbers.h"
#include "Utils/Config/LuaConfig.h"
#include "Utils/Config/LuaLimitsLogic.h"
#include "Utils/SteamMetadata/StatsClient.h"
#include "Utils/Tickets/AppTicket.h"

#include <lua.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <new>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

extern "C" {
    struct lua_State;
}

#if defined(_MSC_VER)
#define OST_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define OST_NOINLINE __attribute__((noinline))
#else
#define OST_NOINLINE
#endif

namespace LuaConfig{
    // ── Concurrency contract ─────────────────────────────────────
    // Lock order, acquire left to right and never the reverse:
    //   g_luaMutex -> g_stateMutex
    //   Hooks_Package's g_appIdVecMutex -> g_stateMutex
    // g_luaMutex and g_appIdVecMutex never nest with each other.
    // ManifestClient's g_mutex used to sit before g_luaMutex; since v1.5.0 it is held
    // only to copy settings and is never held across a Lua call, so it is not in the order.
    //
    // g_stateMutex: everything below is mutated at runtime (Lua config hot-reload
    // on the LuaFileWatcher / ConfigFileWatcher threads, MarkOwned from the
    // CheckAppOwnership hook) while Steam's IPC / netpacket / pipe threads read
    // it on every message. It guards ALL file-scope config state:
    //   * readers take std::shared_lock, mutators std::unique_lock;
    //   * critical sections are short and touch containers only (plus logging,
    //     which never re-enters LuaConfig). NEVER hold it across Lua
    //     (lua_pcall can run http_get/http_post for seconds), StatsClient/HTTP,
    //     or any hook/callback -- that would stall every IPC message;
    //   * never lock recursively: a public function must not call another
    //     public function that locks (HasDepot uses IsOwnedLocked);
    //   * no luaL_error (longjmp, skips destructors) while the lock is held;
    //   * accessors return copies, never references into the containers.
    //
    // g_luaMutex: the interpreter is not thread-safe, and its global state (GC,
    // string table) is shared by every coroutine. Every Lua API call runs inside
    // a LuaCall, which holds this mutex. The only place it is released mid-call
    // is LuaMutexRelease, around blocking HTTP in http_get/http_post, which no
    // Lua API may be called from.
    //
    // Reload is atomic: while ParseFile runs a script, the lua_* callbacks only
    // record their mutations (t_staged). The commit then swaps the file's old
    // contribution for the new one under one exclusive g_stateMutex section, so a
    // reader sees the old file or the new one, never a gap or a partial parse.
    static std::shared_mutex g_stateMutex;
    static std::mutex g_luaMutex;

    static lua_State* g_lua_state = nullptr;

    // Registry ref of the private _ENV table of manifest.lua, the only script that gets
    // http_get/http_post (v1.8.1). LUA_NOREF until the first manifest.lua parse. Read and
    // written only inside a LuaCall (g_luaMutex).
    static int g_manifestEnvRef = LUA_NOREF;

    // Registry ref of what manifest.lua's _ENV falls back to: copies of _G and of each
    // library table, taken in Initialize before any script ran (audit M1). Falling back to
    // the live _G let a pack replace pcall, string.gsub, ... and catch http_get when
    // manifest.lua passed it along. Set once, under g_luaMutex.
    static int g_manifestBaseRef = LUA_NOREF;

    // Path of the manifest.lua whose env is g_manifestEnvRef (v1.8.2). With several
    // [lua].paths the one parsed last wins; deleting another manifest.lua leaves the env be.
    // Read and written only under g_luaMutex.
    static std::string g_manifestOwner;

    // v1.8.2 limits. The interpreter runs inside steam.exe with g_luaMutex held, so a script
    // that never returns would stall every Steam thread that asks Lua anything.
    //  * CPU: a count hook (every kHookStep VM instructions) raises an error once the LuaCall
    //    has used its budget. lua_newthread copies the hook, so every LuaCall coroutine, and
    //    any coroutine a script creates, has it. HTTP time does not count: LuaMutexRelease
    //    pushes the deadline out by the time spent there. Past the deadline the hook fires on
    //    every instruction, so a loop wrapped in pcall cannot swallow the error and go on.
    //    Not interruptible: one long C function (a pathological pattern). string.rep and
    //    table.move/insert/remove/concat/sort are guarded (v1.8.7, GuardedStringRep and
    //    below). The table guards bound element counts, not time: a long __index chain makes
    //    each element of move or concat expensive. sort also checks the deadline before
    //    every comparison (GuardedSortCompare).
    //    __gc is refused for the same reason: Lua runs finalizers with hooks off.
    //  * Memory: LimitedAlloc below; see LuaLimits::kMemoryCap / kHostHeadroom.
    using LuaClock = std::chrono::steady_clock;
    static constexpr int kHookStep = 10000;
    static std::atomic<unsigned> g_scriptBudgetMs{LuaLimits::kScriptBudgetMs};
    static thread_local LuaClock::time_point t_deadline = LuaClock::time_point::max();
    // True while Lua runs script code (lua_pcall / luaL_loadstring); false for our own API calls.
    static thread_local bool t_inScript = false;
    // Set when this LuaCall ran out of CPU budget or staged too many config operations/bytes:
    // ParseFile then stops and counts the file as incomplete (discarded even on first load).
    static thread_local bool t_overBudget = false;
    static LuaLimits::MemoryBudget g_luaMemory{LuaLimits::kMemoryCap, LuaLimits::kHostHeadroom};

    // Sets this thread's deadline for the life of one LuaCall.
    struct CallDeadline {
        CallDeadline() {
            t_overBudget = false;
            t_deadline = LuaClock::now() + std::chrono::milliseconds(g_scriptBudgetMs.load());
        }
        ~CallDeadline() { t_deadline = LuaClock::time_point::max(); }
        CallDeadline(const CallDeadline&) = delete;
        CallDeadline& operator=(const CallDeadline&) = delete;
    };

    // Scope for any code touching Lua: holds g_luaMutex and owns a coroutine, a Lua
    // stack private to this call. That private stack is what lets LuaMutexRelease
    // run other Lua code mid-call: releasing the mutex on a shared stack would let
    // the other caller push onto a frame that is still in use. g_lua_state itself
    // only anchors these coroutines: no chunk or callback is ever pcall'd on it, so an
    // error raised on a coroutine has no main-thread errorJmp to longjmp across threads
    // to. (Scripts cannot set __gc: see SafeSetmetatable.)
    class LuaCall {
    public:
        LuaCall()
            : lock_(g_luaMutex),
              deadline_(),
              L_(lua_newthread(g_lua_state)),
              ref_(luaL_ref(g_lua_state, LUA_REGISTRYINDEX)) {}
        ~LuaCall() { luaL_unref(g_lua_state, LUA_REGISTRYINDEX, ref_); }
        LuaCall(const LuaCall&) = delete;
        LuaCall& operator=(const LuaCall&) = delete;

        [[nodiscard]] lua_State* get() const noexcept { return L_; }

    private:
        std::unique_lock<std::mutex> lock_;
        CallDeadline deadline_;
        lua_State* L_;
        int ref_;
    };

    // Drops g_luaMutex for the scope of a blocking call made from a Lua C function.
    // No Lua API inside the scope (other threads are running Lua), and no Lua error
    // can skip the re-lock because none can be raised there. The time spent here is
    // added to this thread's deadline: waiting on the network is not script CPU.
    class LuaMutexRelease {
    public:
        LuaMutexRelease() : start_(LuaClock::now()) { g_luaMutex.unlock(); }
        ~LuaMutexRelease() {
            g_luaMutex.lock();
            if (t_deadline != LuaClock::time_point::max())
                t_deadline += LuaClock::now() - start_;
        }
        LuaMutexRelease(const LuaMutexRelease&) = delete;
        LuaMutexRelease& operator=(const LuaMutexRelease&) = delete;

    private:
        LuaClock::time_point start_;
    };

    // Count hook, see the limits comment above. The reset in the first branch is for a
    // coroutine that inherited the per-instruction rate from a thread that ran out of budget.
    static void ScriptBudgetHook(lua_State* L, lua_Debug*) {
        if (LuaClock::now() < t_deadline) {
            if (lua_gethookcount(L) != kHookStep)
                lua_sethook(L, ScriptBudgetHook, LUA_MASKCOUNT, kHookStep);
            return;
        }
        t_overBudget = true;
        lua_sethook(L, ScriptBudgetHook, LUA_MASKCOUNT, 1);
        luaL_error(L, "script exceeded its CPU budget");
    }

    // Marks the Lua calls that run script code, for LimitedAlloc's headroom rule.
    struct ScriptScope {
        ScriptScope() { t_inScript = true; }
        ~ScriptScope() { t_inScript = false; }
        ScriptScope(const ScriptScope&) = delete;
        ScriptScope& operator=(const ScriptScope&) = delete;
    };

    static int ProtectedCall(lua_State* L, int nargs, int nresults) {
        ScriptScope scope;
        return lua_pcall(L, nargs, nresults, 0);
    }

    // lua_Alloc with a ceiling. When ptr is null, osize is a LUA_T* type tag and not a size:
    // the old size is 0 then. A refused growth leaves the old block untouched, as realloc does.
    static void* LimitedAlloc(void* ud, void* ptr, std::size_t osize, std::size_t nsize) {
        auto* budget = static_cast<LuaLimits::MemoryBudget*>(ud);
        const std::size_t oldSize = ptr ? osize : 0;
        if (nsize == 0) {
            budget->Apply(oldSize, 0);
            std::free(ptr);
            return nullptr;
        }
        if (!budget->Allows(oldSize, nsize, !t_inScript))
            return nullptr;
        void* const grown = std::realloc(ptr, nsize);
        if (grown)
            budget->Apply(oldSize, nsize);
        else if (nsize <= oldSize)
            return ptr;   // Lua assumes shrinking cannot fail; the block is unchanged
        return grown;
    }

    // The same file spelled with another case, slash or a doubled separator: the startup
    // scan and the watcher build their paths separately.
    static bool SamePath(const std::string& a, const std::string& b) {
        const auto fold = [](const std::string& p) {
            std::string o;
            for (char c : p) {
                c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (c != '\\' || o.empty() || o.back() != '\\')
                    o += c;
            }
            return o;
        };
        return fold(a) == fold(b);
    }

    // Raw on purpose, for lookups made outside lua_pcall: a script can replace _G's
    // metatable, and an __index that raises (strict-mode style) would escape with no
    // handler and abort Steam through the panic function. Only raw fields of manifest.lua's
    // _ENV count, so fetch_manifest_code* defined by any other script is never seen (v1.8.1):
    // that is what keeps http_get/http_post out of everything but manifest.lua.
    static void PushManifestFn(lua_State* L, const char* name) {
        if (g_manifestEnvRef == LUA_NOREF) {
            lua_pushnil(L);
            return;
        }
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_manifestEnvRef);
        lua_pushstring(L, name);
        lua_rawget(L, -2);
        lua_remove(L, -2);
    }

    // True for a file named manifest.lua (any case, any folder). filePath is UTF-8.
    static bool IsManifestLua(const std::string& filePath) {
        std::string name = OSTPlatform::Encoding::PathToUtf8(
            OSTPlatform::Encoding::Utf8ToPath(filePath).filename());
        for (char& ch : name)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return name == "manifest.lua";
    }

    // True when the first token of `chunk` (after blanks and comments) is the keyword
    // `local`. Only called on a chunk that compiled, so comments are well formed; an
    // unterminated long comment just reads as "no".
    static bool StartsWithLocal(std::string_view chunk) {
        std::size_t i = 0;
        while (i < chunk.size()) {
            if (std::isspace(static_cast<unsigned char>(chunk[i]))) { ++i; continue; }
            if (chunk.compare(i, 2, "--") != 0) break;
            i += 2;
            // Long comment: --[==[ ... ]==]
            if (i < chunk.size() && chunk[i] == '[') {
                std::size_t j = i + 1;
                while (j < chunk.size() && chunk[j] == '=') ++j;
                if (j < chunk.size() && chunk[j] == '[') {
                    const std::string close = "]" + std::string(j - i - 1, '=') + "]";
                    const std::size_t end = chunk.find(close, j + 1);
                    if (end == std::string_view::npos) return false;
                    i = end + close.size();
                    continue;
                }
            }
            const std::size_t nl = chunk.find('\n', i);
            if (nl == std::string_view::npos) return false;
            i = nl + 1;
        }
        if (chunk.compare(i, 5, "local") != 0) return false;
        const std::size_t after = i + 5;
        return after >= chunk.size() ||
               !(std::isalnum(static_cast<unsigned char>(chunk[after])) || chunk[after] == '_');
    }

    // The config mutations of the file this thread is parsing, and their budget. Lives on
    // ParseFile's stack; t_staged points at it meanwhile. thread_local, not a global: a
    // manifest callback on another thread may call addappid during that parse, and must
    // not have its mutation attributed to the file being parsed.
    struct StagedParse;
    static thread_local StagedParse* t_staged = nullptr;

    struct StagedParse {
        std::vector<std::function<void()>> ops;
        LuaLimits::StagedBudget budget;

        StagedParse() noexcept { t_staged = this; }
        ~StagedParse() { t_staged = nullptr; }
        StagedParse(const StagedParse&) = delete;
        StagedParse& operator=(const StagedParse&) = delete;
    };
    static_assert(sizeof(std::function<void()>) <= LuaLimits::kStagedOpOverheadBytes);

    // Reserves one staged slot and its copied string bytes before constructing C++ strings
    // so a luaL_error cannot longjmp across live heap allocations.
    static bool TryReserveStagedOp(std::size_t payloadBytes) noexcept {
        if (!t_staged) return true;
        if (t_overBudget || !t_staged->budget.TryAdd(payloadBytes)) {
            t_overBudget = true;
            return false;
        }
        return true;
    }

    // Applies a config mutation now, or defers it to the commit of the file this
    // thread is parsing. Scripts cannot read config back, so deferring is invisible
    // to them. `op` runs under exclusive g_stateMutex and must not raise Lua errors.
    // Callers during ParseFile must reserve via TryReserveStagedOp first.
    // OST_NOINLINE: CFunctions call it directly with a lambda of plain captures, and the
    // std::function and lock it builds must stay out of their frames (see Stage* below).
    template <class Op>
    OST_NOINLINE static void ApplyConfigOp(Op op) {
        if (t_staged) {
            t_staged->ops.emplace_back(std::move(op));
            return;
        }
        std::unique_lock lock(g_stateMutex);
        op();
    }

    static std::atomic<bool> g_hasManifestCodeFunc{false};
    static std::atomic<bool> g_hasManifestCodeFuncEx{false};
    // `static`: no other TU can reach these and bypass g_stateMutex.
    static std::unordered_map<AppId_t, std::string> DepotKeySet{};
    static std::unordered_map<AppId_t, uint64_t> AccessTokenSet{};
    static std::unordered_map<AppId_t, std::string> LegacyCDKeySet{};
    static std::unordered_map<uint64_t, ManifestOverride> ManifestOverrides{};
    static std::unordered_map<AppId_t, uint64_t> StatSteamIdSet{};
    static std::unordered_set<AppId_t> OwnedAppIdSet{};
    // Process exe name (lowercase) → appid; populated by addprocess() in Lua config.
    static std::unordered_map<std::string, AppId_t> ProcessNameAppIdMap{};
    // App IDs that should bypass ProtectionScan and be treated as Denuvo games.
    static std::unordered_set<AppId_t> ForcedDenuvoSet{};
    // On-demand eticket mint endpoint, set via seteticketurl() in manifest.lua.
    // Empty = disabled (EticketClient falls back to credential-store ticket).
    static std::string EticketUrl{};

    // Per-file tracking: which depots each .lua file contributed.
    // g_currentFile is non-empty only inside a commit, under exclusive g_stateMutex.
    static std::string g_currentFile;
    static std::unordered_map<std::string, std::unordered_set<AppId_t>> g_fileDepots;
    static std::unordered_map<std::string, std::unordered_map<uint64_t, ManifestOverride>> g_fileManifestOverrides;
    // v1.8.3: depot → the files whose g_fileManifestOverrides hold it, so a rebuild looks at
    // those files only instead of every file (quadratic at load). Kept in step with it.
    static std::unordered_map<uint64_t, std::unordered_set<std::string>> g_depotOverrideFiles;
    static std::unordered_map<std::string, uint64_t> g_fileParseSequence;
    static uint64_t g_nextFileParseSequence = 0;
    // Reference count: how many files provide each depot.
    static std::unordered_map<AppId_t, uint32_t> g_depotRefCount;
    // mtime (unix epoch seconds) of each parsed .lua file, captured at ParseFile entry.
    static std::unordered_map<std::string, uint32_t> g_fileMtime;
    // Per-appId purchase time: max(mtime) across every file that currently contributes it.
    // Simple variant: never lowered on UnloadFile unless the refcount drops to zero.
    static std::unordered_map<AppId_t, uint32_t> g_purchaseTime;
    // Depot IDs removed by UnloadFile / added by ParseFile, consumed by NotifyLicenseChanged.
    static std::vector<AppId_t> g_pendingRemovals;
    static std::vector<AppId_t> g_pendingAdditions;
    constexpr uint64_t kDefaultStatSteamId = 76561198028121353ULL;

    // Case-insensitive function registry: lowercase name → C function
    static std::unordered_map<std::string, lua_CFunction> g_func_registry;

    static bool ParseUInt64Decimal(const char* text, uint64_t* out) {
        if (!text || !out) return false;
        const auto parsed = OSTPlatform::Numbers::ParseUInt64(text);
        if (!parsed) return false;
        *out = *parsed;
        return true;
    }

    static uint8 ParseHexByte(std::string_view text) {
        return OSTPlatform::Numbers::ParseHexUInt8(text).value_or(0);
    }

    // The three helpers below require g_stateMutex held exclusively by the caller.
    static void SetActiveManifestOverride(uint64_t depotId, const ManifestOverride& override) {
        ManifestOverrides[depotId] = override;
    }

    static void ClearActiveManifestOverride(uint64_t depotId) {
        ManifestOverrides.erase(depotId);
    }

    // The file parsed last that sets depotId wins; none left → no override.
    static void RebuildManifestOverride(uint64_t depotId) {
        const ManifestOverride* best = nullptr;
        uint64_t bestSeq = 0;

        const auto filesIt = g_depotOverrideFiles.find(depotId);
        if (filesIt == g_depotOverrideFiles.end()) {
            ClearActiveManifestOverride(depotId);
            return;
        }
        for (const std::string& file : filesIt->second) {
            const auto fileIt = g_fileManifestOverrides.find(file);
            if (fileIt == g_fileManifestOverrides.end()) continue;
            const auto overrideIt = fileIt->second.find(depotId);
            if (overrideIt == fileIt->second.end()) continue;

            auto seqIt = g_fileParseSequence.find(file);
            if (seqIt == g_fileParseSequence.end()) continue;

            if (!best || seqIt->second > bestSeq) {
                best = &overrideIt->second;
                bestSeq = seqIt->second;
            }
        }

        if (best) {
            SetActiveManifestOverride(depotId, *best);
        } else {
            ClearActiveManifestOverride(depotId);
        }
    }

    // ── Lua HTTP helpers ──────────────────────────────────────────
    // v1.8.1: NOT globals. They live only in manifest.lua's private _ENV (see
    // NewManifestEnv), so every other .lua file sees http_get/http_post as nil.
    //   http_get(url [, headers]) → body, status_code
    //     headers: optional table, e.g. {["Accept"]="application/json"}
    //
    //   http_post(url, post_body [, headers]) → body, status_code
    //     post_body: string payload
    // ────────────────────────────────────────────────────────────────

    // v1.8.3: a Lua error is a longjmp, and one that crosses a frame holding a C++ object with
    // a destructor is undefined behaviour (MSVC: a $cppxdata$ entry for that frame). So the
    // CFunctions below hold only C data; the strings live in the OST_NOINLINE helpers, which
    // call no Lua API, and the reply reaches Lua through PushHttpReply under lua_pcall.

    OST_NOINLINE static void WarnSkippedHeader() {
        // The entry is not logged: header values can hold credentials.
        LOG_WARN("http_get/http_post: skipped a header whose key or value is not a string or holds a NUL");
    }

    // All header lines of one request together. Each entry copies the lines so far, so the
    // cap also bounds that copying, which runs in C where the CPU budget cannot stop it.
    constexpr size_t kMaxHeaderBytes = 64 * 1024;

    // Pushes the {key=val, ...} table at stack index idx as one Lua string of "Key: Val\r\n"
    // lines and returns it; returns null, pushing nothing, if there is no table. The string
    // stays on the stack, which anchors it while the mutex is released.
    static const char* PushHeaderLines(lua_State* L, int idx) {
        if (lua_gettop(L) < idx || !lua_istable(L, idx)) return nullptr;
        lua_pushliteral(L, "");
        const int acc = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, idx)) {              // acc, key, value
            // A number key would be converted in place by lua_tolstring and break lua_next.
            // Number values are fine ("Content-Length": 5): the value is lua_next's copy.
            // A malformed entry (or one with a NUL, which would cut the lines short) costs
            // that header, not Steam.
            size_t keyLen = 0, valLen = 0;
            const char* key = lua_type(L, -2) == LUA_TSTRING ? lua_tolstring(L, -2, &keyLen) : nullptr;
            const char* val = key && lua_isstring(L, -1) ? lua_tolstring(L, -1, &valLen) : nullptr;
            if (val && !std::memchr(key, 0, keyLen) && !std::memchr(val, 0, valLen)) {
                if (lua_rawlen(L, acc) + keyLen + valLen + 4 > kMaxHeaderBytes) {
                    luaL_error(L, "headers exceed %d bytes", static_cast<int>(kMaxHeaderBytes));
                    return nullptr;             // not reached: luaL_error does not return
                }
                lua_pushvalue(L, acc);
                lua_pushvalue(L, -3);
                lua_pushliteral(L, ": ");
                lua_pushvalue(L, -4);
                lua_pushliteral(L, "\r\n");
                lua_concat(L, 5);
                lua_replace(L, acc);
            } else {
                WarnSkippedHeader();
            }
            lua_pop(L, 1);
        }
        return lua_tostring(L, acc);
    }

    // Runs the request with g_luaMutex released. Null on failure (or out of memory): the
    // caller owns and deletes the result. No Lua API in here.
    OST_NOINLINE static OSTPlatform::Http::Result* RunHttp(const wchar_t* method, const char* url,
                                                           const char* body, size_t bodyLen,
                                                           const char* headerLines) {
        // Byte-wise widening, as before v1.8.3: header names and values are ASCII.
        const std::wstring hdrs = headerLines
            ? std::wstring(headerLines, headerLines + std::strlen(headerLines)) : std::wstring();
        LuaMutexRelease unlocked;
        auto r = OSTPlatform::Http::Execute(method, url, body, static_cast<uint32_t>(bodyLen),
                                            hdrs.empty() ? nullptr : hdrs.c_str());
        if (!r.ok) return nullptr;
        return new (std::nothrow) OSTPlatform::Http::Result(std::move(r));
    }

    // Under lua_pcall, so an out-of-memory error unwinds no frame of ours.
    static int PushHttpReply(lua_State* L) {
        const auto* r = static_cast<const OSTPlatform::Http::Result*>(lua_touserdata(L, 1));
        lua_pushlstring(L, r->body.data(), r->body.size());   // not pushstring: a NUL would cut it
        lua_pushinteger(L, r->status);
        return 2;
    }

    // → body, status_code; or nil, "HTTP request failed". Takes ownership of r.
    static int ReturnHttpReply(lua_State* L, OSTPlatform::Http::Result* r) {
        if (!r) {
            lua_pushnil(L);
            lua_pushliteral(L, "HTTP request failed");
            return 2;
        }
        lua_pushcfunction(L, PushHttpReply);
        lua_pushlightuserdata(L, r);
        const int status = lua_pcall(L, 1, 2, 0);
        delete r;
        return status == LUA_OK ? 2 : lua_error(L);
    }

    static int lua_http_get(lua_State* L) {
        // http_get(url [, headers]) → body, status_code
        // url stays valid while unlocked: slot 1 of this coroutine's stack anchors it.
        const char* url = luaL_checkstring(L, 1);
        const char* hdrs = PushHeaderLines(L, 2);
        return ReturnHttpReply(L, RunHttp(L"GET", url, nullptr, 0, hdrs));
    }

    static int lua_http_post(lua_State* L) {
        // http_post(url, post_body [, headers]) → body, status_code
        // url and body stay valid while unlocked: this coroutine's stack anchors them.
        size_t bodyLen = 0;
        const char* body = luaL_checklstring(L, 2, &bodyLen);
        const char* url = luaL_checkstring(L, 1);
        const char* hdrs = PushHeaderLines(L, 3);
        return ReturnHttpReply(L, RunHttp(L"POST", url, body, bodyLen, hdrs));
    }

    static int lua_seteticketurl(lua_State* L);

    // No Lua API: safe in a lua_CFunction frame.
    static bool EqualsLowercase(const char* name, const char* lowercase) {
        for (; *name && *lowercase; ++name, ++lowercase)
            if (std::tolower(static_cast<unsigned char>(*name)) != *lowercase) return false;
        return *name == *lowercase;
    }

    // __index of manifest.lua's _ENV. seteticketurl (any case) resolves only here (v1.8.7):
    // like http_get, it picks a server Steam talks to. Other names come from the base copy,
    // upvalue 1.
    static int ManifestEnvIndex(lua_State* L) {
        if (lua_type(L, 2) == LUA_TSTRING && EqualsLowercase(lua_tostring(L, 2), "seteticketurl")) {
            lua_pushcfunction(L, lua_seteticketurl);
            return 1;
        }
        lua_settop(L, 2);
        lua_gettable(L, lua_upvalueindex(1));
        return 1;
    }

    // Pushes a NEW _ENV for one parse of manifest.lua (v1.8.2: one per parse, not one for the
    // life of the process): a table holding http_get and http_post, falling back to the
    // Initialize-time copy of the libraries (not the live _G: audit M1). Other scripts'
    // globals are reached only through an explicit _G.name, which packs control: manifest.lua
    // must never pass http_get/http_post or its own functions to anything read through _G.
    // Functions and globals manifest.lua defines land here, not in _G. A reload starts from
    // a clean table, so what the file no longer defines is gone, and AdoptManifestEnv decides
    // whether the new one replaces the current one.
    static void NewManifestEnv(lua_State* L) {
        lua_newtable(L);
        lua_pushcfunction(L, lua_http_get);
        lua_setfield(L, -2, "http_get");
        lua_pushcfunction(L, lua_http_post);
        lua_setfield(L, -2, "http_post");
        lua_newtable(L);
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_manifestBaseRef);
        lua_pushcclosure(L, ManifestEnvIndex, 1);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);
    }

    // End of a manifest.lua parse: the env it ran in (newRef, a registry ref) becomes the
    // current one when the parse ran clean, or when there is no current one to protect. A
    // parse with errors never replaces a working env, which keeps its functions and its
    // globals until a clean parse or the file's deletion. Caller holds g_luaMutex.
    static void AdoptManifestEnv(lua_State* L, int newRef, const std::string& filePath, bool clean) {
        if (!g_manifestOwner.empty() && !SamePath(g_manifestOwner, filePath))
            LOG_WARN("two manifest.lua files in the Lua paths ({} and {}): the one parsed last wins",
                     g_manifestOwner, filePath);
        if (clean || g_manifestEnvRef == LUA_NOREF) {
            luaL_unref(L, LUA_REGISTRYINDEX, g_manifestEnvRef);   // a negative ref is ignored
            g_manifestEnvRef = newRef;
            g_manifestOwner = filePath;
        } else {
            luaL_unref(L, LUA_REGISTRYINDEX, newRef);
            LOG_WARN("manifest.lua: errors in the new version, keeping the previous one");
        }
    }

    // ── Case-insensitive global function lookup ─────────────────
    // __index metamethod on _G: when a global name isn't found,
    // lower-case the name and look it up in g_func_registry.
    // No Lua API in here: the std::string must not share a frame with one (see Stage* below).
    OST_NOINLINE static lua_CFunction FindRegisteredFunc(const char* name) {
        std::string lower;
        for (const char* p = name; *p; ++p) {
            lower += static_cast<char>(std::tolower(static_cast<unsigned char>(*p)));
        }
        auto it = g_func_registry.find(lower);
        return it != g_func_registry.end() ? it->second : nullptr;
    }

    static int case_insensitive_global_index(lua_State* L) {
        const char* name = lua_tostring(L, 2);
        const lua_CFunction fn = name ? FindRegisteredFunc(name) : nullptr;
        if (fn)
            lua_pushcfunction(L, fn);
        else
            lua_pushnil(L);
        return 1;
    }

    // Register a C function both in _G (lowercase name) and in the
    // case-insensitive lookup table so any case variant resolves.
    static void register_func(lua_State* L, const char* lowercase_name, lua_CFunction fn) {
        g_func_registry[lowercase_name] = fn;
        lua_pushcfunction(L, fn);
        lua_setglobal(L, lowercase_name);
    }

    // ── Lua: addappid / addtoken / setManifestid ────────
    // C++ objects with destructors (std::string, std::vector, std::function, locks) must
    // stay out of lua_CFunction frames that call luaL_error (longjmp): under MSVC /O2 + /EHsc,
    // tail-merging return luaL_error(...) can land inside an active EH state and invoke
    // destructors on uninitialized stack memory. Each Stage*/Write* helper below is NOINLINE
    // and never touches Lua.
    OST_NOINLINE static void StageAddAppId(AppId_t depotId, std::string_view keyView) {
        std::string key(keyView);
        ApplyConfigOp([depotId, key = std::move(key)] {
            // Non-empty keys have priority over existing empty keys.
            if (!key.empty() || !DepotKeySet.count(depotId)) {
                DepotKeySet[depotId] = key;
            }

            if (!g_currentFile.empty()) {
                if (g_fileDepots[g_currentFile].insert(depotId).second) {
                    if (++g_depotRefCount[depotId] == 1)
                        g_pendingAdditions.push_back(depotId);

                    // Update the appId's purchase time with the current file's mtime,
                    // keeping the maximum across every contributing file.
                    auto mtIt = g_fileMtime.find(g_currentFile);
                    if (mtIt != g_fileMtime.end()) {
                        uint32_t mt = mtIt->second;
                        auto& slot = g_purchaseTime[depotId];
                        if (mt > slot) slot = mt;
                    }
                }
            }
        });
    }

    OST_NOINLINE static void StageLegacyCdKey(AppId_t appId, std::string_view keyView) {
        std::string cdKey(keyView);
        ApplyConfigOp([appId, cdKey = std::move(cdKey)] { LegacyCDKeySet[appId] = cdKey; });
    }

    OST_NOINLINE static void StageAddProcess(AppId_t appId, std::string_view nameView) {
        std::string name(nameView);
        for (char& ch : name)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        ApplyConfigOp([name = std::move(name), appId] {
            ProcessNameAppIdMap[name] = appId;
        });
    }

    OST_NOINLINE static void StageEticketUrl(std::string_view urlView) {
        std::string url(urlView);
        ApplyConfigOp([url = std::move(url)] { EticketUrl = url; });
    }

    OST_NOINLINE static bool WriteTicketHex(AppId_t appId, std::string_view hex, bool encrypted) {
        std::vector<uint8_t> binary;
        binary.reserve((hex.size() + 1) / 2);
        for (size_t i = 0; i < hex.size(); i += 2) {
            char byteStr[3] = {
                hex[i],
                i + 1 < hex.size() ? hex[i + 1] : '0',
                '\0'
            };
            binary.push_back(ParseHexByte(byteStr));
        }
        return encrypted
            ? AppTicket::WriteEncryptedTicket(appId, binary)
            : AppTicket::WriteAppOwnershipTicket(appId, binary);
    }

    static int lua_addappid(lua_State* L) {
        // addappid(integer, integer, string)
        int argc = lua_gettop(L);
        // Validate argument count and required argument types.
        if (argc == 0) {
            return luaL_error(L, "addappid requires (id: integer [, unused [, key: string]])");
        }
        if (!lua_isinteger(L, 1)) {
            return luaL_error(L, "addappid: the id (argument 1) must be an integer");
        }

        // Read the first argument as app/depot id.
        lua_Integer value = lua_tointeger(L, 1);
        // Ensure the value fits into uint32_t range.
        if (value < 0 || value > UINT32_MAX)
            return luaL_error(L, "addappid: the id is out of range (0..4294967295)");
        AppId_t DepotId = (uint32_t)value;
        // Read the optional third argument as a key.
        std::string_view keyView;
        if (argc > 2) {
            if (!lua_isstring(L, 3))
                return luaL_error(L, "addappid: the key (argument 3) must be a string");
            size_t keyLen = 0;
            const char* key = lua_tolstring(L, 3, &keyLen);
            // Keep only keys of exactly 64 hex digits (v1.8.2: not just 64 characters). A key
            // that fails is dropped, never stored: the depot is still added, without it. The
            // key itself is never logged.
            if (LuaLimits::IsHexKey64(std::string_view(key, keyLen))) {
                keyView = std::string_view(key, keyLen);
            } else if (keyLen != 0) {
                LOG_WARN("addappid({}): key ignored, it is not 64 hex digits", DepotId);
            }
        }
        if (!TryReserveStagedOp(keyView.size()))
            return luaL_error(L, "addappid: script exceeded its staged config budget");
        StageAddAppId(DepotId, keyView);
        return 0;
    }

    static int lua_addtoken(lua_State* L) {
        // addtoken(integer, string(uint64_t))
        int argc = lua_gettop(L);
        // Validate argument count and required argument types.
        if (argc == 0) {
            return luaL_error(L, "addtoken requires (appid: integer [, token: string])");
        }
        if (!lua_isinteger(L, 1)) {
            return luaL_error(L, "addtoken: the appid (argument 1) must be an integer");
        }

        // Read the first argument as app/depot id.
        lua_Integer value = lua_tointeger(L, 1);
        // Ensure the value fits into uint32_t range.
        if (value < 0 || value > UINT32_MAX)
            return luaL_error(L, "addtoken: the appid is out of range (0..4294967295)");
        AppId_t AppId = (uint32_t)value;
        // Read the second argument as a token.
        if (argc > 1) {
            if (!lua_isstring(L, 2))
                return luaL_error(L, "addtoken: the token (argument 2) must be a string");
            const char* token = lua_tostring(L, 2);
            uint64_t parsedToken = 0;
            if (!ParseUInt64Decimal(token, &parsedToken)) {
                return luaL_error(L, "addtoken: the token must be a decimal uint64");
            }
            if (!TryReserveStagedOp(0))
                return luaL_error(L, "addtoken: script exceeded its staged config budget");
            ApplyConfigOp([AppId, parsedToken] { AccessTokenSet[AppId] = parsedToken; });
        }

        return 0;
    }

    static int lua_setlegacycdkey(lua_State* L) {
        // setlegacycdkey(integer appid, string key)
        int argc = lua_gettop(L);
        if (argc < 2) {
            return luaL_error(L, "setlegacycdkey requires (appid: integer, key: string)");
        }
        if (!lua_isinteger(L, 1)) {
            return luaL_error(L, "setlegacycdkey: the appid (argument 1) must be an integer");
        }
        // Read the first argument as appid.
        lua_Integer value = lua_tointeger(L, 1);
        if (value < 0 || value > UINT32_MAX)
            return luaL_error(L, "setlegacycdkey: the appid is out of range (0..4294967295)");
        AppId_t AppId = (uint32_t)value;
        // Read the second argument as the CD key, stored verbatim.
        if (!lua_isstring(L, 2))
            return luaL_error(L, "setlegacycdkey: the key (argument 2) must be a string");
        size_t keyLen = 0;
        const char* rawKey = lua_tolstring(L, 2, &keyLen);
        if (!TryReserveStagedOp(keyLen))
            return luaL_error(L, "setlegacycdkey: script exceeded its staged config budget");
        StageLegacyCdKey(AppId, std::string_view(rawKey, keyLen));
        return 0;
    }

    static int lua_addprocess(lua_State* L) {
        // addprocess(appid, "ExeName.exe")
        // Maps a process exe name to an appid so OST can identify games
        // that launch without exporting SteamAppId env vars.
        int argc = lua_gettop(L);
        if (argc < 2 || !lua_isinteger(L, 1) || !lua_isstring(L, 2))
            return luaL_error(L, "addprocess requires (appid: integer, exename: string)");
        lua_Integer value = lua_tointeger(L, 1);
        if (value <= 0 || value > static_cast<lua_Integer>(UINT32_MAX))
            return luaL_error(L, "addprocess: appid out of range");
        size_t nameLen = 0;
        const char* rawName = lua_tolstring(L, 2, &nameLen);
        if (!TryReserveStagedOp(nameLen))
            return luaL_error(L, "addprocess: script exceeded its staged config budget");
        StageAddProcess(static_cast<AppId_t>(value), std::string_view(rawName, nameLen));
        return 0;
    }

    static int lua_forcedenuvo(lua_State* L) {
        // forcedenuvo(appid) — bypass ProtectionScan for games where the heuristic fails.
        if (lua_gettop(L) < 1 || !lua_isinteger(L, 1))
            return luaL_error(L, "forcedenuvo requires (appid: integer)");
        lua_Integer value = lua_tointeger(L, 1);
        if (value <= 0 || value > static_cast<lua_Integer>(UINT32_MAX))
            return luaL_error(L, "forcedenuvo: appid out of range");
        if (!TryReserveStagedOp(0))
            return luaL_error(L, "forcedenuvo: script exceeded its staged config budget");
        ApplyConfigOp([appId = static_cast<AppId_t>(value)] { ForcedDenuvoSet.insert(appId); });
        return 0;
    }

    static int lua_seteticketurl(lua_State* L) {
        // seteticketurl("http://your-backend/eticket")
        // Endpoint that mints fresh nonce-bound encrypted app tickets for
        // strict Denuvo titles. Set to "" (or omit the call) to disable.
        // manifest.lua only (ManifestEnvIndex): not a global, so packs cannot set it.
        if (lua_gettop(L) < 1 || !lua_isstring(L, 1))
            return luaL_error(L, "seteticketurl requires (url: string)");
        size_t urlLen = 0;
        const char* rawUrl = lua_tolstring(L, 1, &urlLen);
        if (!TryReserveStagedOp(urlLen))
            return luaL_error(L, "seteticketurl: script exceeded its staged config budget");
        StageEticketUrl(std::string_view(rawUrl, urlLen));
        return 0;
    }

    static int lua_setManifestid(lua_State* L)
    {
        // setManifestid(depotId, gid_string [, size])
        // size is always forced to 0 to prevent incorrect size from breaking Steam.
        int argc = lua_gettop(L);
        if (argc < 2)
            return luaL_error(L, "setManifestid: need depotId, gid");

        if (!lua_isinteger(L, 1))
            return luaL_error(L, "setManifestid: depotId must be integer");
        if (!lua_isstring(L, 2))
            return luaL_error(L, "setManifestid: gid must be decimal string");

        lua_Integer val = lua_tointeger(L, 1);
        if (val < 0 || val > UINT32_MAX)
            return luaL_error(L, "setManifestid: depotId out of range");

        uint64_t depotId = (uint64_t)(uint32_t)val;
        const char* gidStr = lua_tostring(L, 2);

        uint64_t gid = 0;
        if (!ParseUInt64Decimal(gidStr, &gid))
            return luaL_error(L, "setManifestid: gid must be all digits");
        if (!TryReserveStagedOp(0))
            return luaL_error(L, "setManifestid: script exceeded its staged config budget");

        ApplyConfigOp([depotId, override = ManifestOverride{ gid, 0 }] {
            if (!g_currentFile.empty()) {
                g_fileManifestOverrides[g_currentFile][depotId] = override;
                g_depotOverrideFiles[depotId].insert(g_currentFile);
                RebuildManifestOverride(depotId);
            } else {
                SetActiveManifestOverride(depotId, override);
            }
        });
        return 0;
    }

    // ── Lua: setAppTicket / setETicket ──────────────────────────
    static int lua_setAppticket(lua_State* L) {
        int argc = lua_gettop(L);
        if (argc < 2)
            return luaL_error(L, "setAppTicket: need appId and hex string");
        if (!lua_isinteger(L, 1))
            return luaL_error(L, "setAppTicket: appId must be integer");
        if (!lua_isstring(L, 2))
            return luaL_error(L, "setAppTicket: ticket must be hex string");

        lua_Integer val = lua_tointeger(L, 1);
        if (val < 0 || val > UINT32_MAX)
            return luaL_error(L, "setAppTicket: appId out of range");
        AppId_t appId = static_cast<uint32_t>(val);

        size_t hexLen = 0;
        const char* hex = lua_tolstring(L, 2, &hexLen);
        if (!WriteTicketHex(appId, std::string_view(hex, hexLen), false))
            return luaL_error(L, "setAppTicket: failed to write credential store");

        return 0;
    }

    static int lua_setEticket(lua_State* L) {
        int argc = lua_gettop(L);
        if (argc < 2)
            return luaL_error(L, "setETicket: need appId and hex string");
        if (!lua_isinteger(L, 1))
            return luaL_error(L, "setETicket: appId must be integer");
        if (!lua_isstring(L, 2))
            return luaL_error(L, "setETicket: ticket must be hex string");

        lua_Integer val = lua_tointeger(L, 1);
        if (val < 0 || val > UINT32_MAX)
            return luaL_error(L, "setETicket: appId out of range");
        AppId_t appId = static_cast<uint32_t>(val);

        size_t hexLen = 0;
        const char* hex = lua_tolstring(L, 2, &hexLen);
        if (!WriteTicketHex(appId, std::string_view(hex, hexLen), true))
            return luaL_error(L, "setETicket: failed to write credential store");

        return 0;
    }

    // ── Lua: setStat ────────────────────────────────────────────
    static int lua_setStat(lua_State* L) {
        // setStat(appid, "steamid")
        int argc = lua_gettop(L);
        if (argc < 2)
            return luaL_error(L, "setStat: need appId and steamId string");
        if (!lua_isinteger(L, 1))
            return luaL_error(L, "setStat: appId must be integer");
        if (!lua_isstring(L, 2))
            return luaL_error(L, "setStat: steamId must be string");

        lua_Integer val = lua_tointeger(L, 1);
        if (val < 0 || val > UINT32_MAX)
            return luaL_error(L, "setStat: appId out of range");
        AppId_t appId = static_cast<uint32_t>(val);

        const char* sidStr = lua_tostring(L, 2);
        uint64_t steamId = 0;
        if (!ParseUInt64Decimal(sidStr, &steamId))
            return luaL_error(L, "setStat: steamId must be all digits");
        if (!TryReserveStagedOp(0))
            return luaL_error(L, "setStat: script exceeded its staged config budget");

        ApplyConfigOp([appId, steamId] { StatSteamIdSet[appId] = steamId; });
        return 0;
    }

    // Pushes a new table holding the raw fields of the table at idx.
    static void PushShallowCopy(lua_State* L, int idx) {
        idx = lua_absindex(L, idx);
        lua_newtable(L);
        lua_pushnil(L);
        while (lua_next(L, idx)) {      // copy, key, value
            lua_pushvalue(L, -2);
            lua_insert(L, -2);          // copy, key, key, value
            lua_rawset(L, -4);          // copy, key
        }
    }

    // setmetatable, refusing a metatable that has __gc or __close. Lua runs finalizers with
    // hooks off (lgc.c, GCTM), so a `__gc` that loops would hold g_luaMutex past the CPU
    // budget and spend the host's memory headroom. Without `debug`, setmetatable is the only
    // way to give an object a finalizer, and __gc only counts if the metatable has it right
    // then. __close (v1.8.3) is refused too, but only as a first line: Lua looks __close up
    // when it closes, so a script can still add it to the metatable afterwards. The real
    // guard is GuardedCoroutineClose/GuardedCoroutineWrap below.
    // Upvalue 1 is the original setmetatable.
    static int SafeSetmetatable(lua_State* L) {
        if (lua_istable(L, 2)) {
            for (const char* event : {"__gc", "__close"}) {
                lua_pushstring(L, event);
                const int t = lua_rawget(L, 2);
                lua_pop(L, 1);
                if (t != LUA_TNIL)
                    return luaL_error(L, "%s metamethods are not allowed", event);
            }
        }
        const int nargs = lua_gettop(L);
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, nargs, LUA_MULTRET);
        return lua_gettop(L);
    }

    // v1.8.7: string.rep and table.move loop in C, where the count hook cannot stop them.
    // Both also check the deadline on entry, so calling them over and over cannot outrun the
    // hook's sampling. Upvalue 1 is the original, a plain C function, called in this frame so
    // its error messages stay stock.
    static int GuardedStringRep(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        size_t len = 0, sepLen = 0;
        luaL_checklstring(L, 1, &len);
        luaL_checkinteger(L, 2);
        luaL_optlstring(L, 3, "", &sepLen);
        // The only unbounded case: any other result is capped by the memory limit, but
        // an empty one allocates nothing and still loops n times.
        if (len == 0 && sepLen == 0) {
            lua_pushliteral(L, "");
            return 1;
        }
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    static int GuardedTableMove(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        if (LuaLimits::TableMoveTooLong(luaL_checkinteger(L, 2), luaL_checkinteger(L, 3)))
            return luaL_error(L, "table.move: more than %d elements",
                              static_cast<int>(LuaLimits::kMaxTableMove));
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    // table.insert and table.remove shift one element per iteration in C, and a scripted __len
    // (or a sparse table's border) makes that loop as long as the script likes. The shift is done
    // here, over a length read once: calling the stock function after checking it would let
    // __len answer differently the second time. Same results and argument checks as ltablib.c.
    static int GuardedTableInsert(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        luaL_checktype(L, 1, LUA_TTABLE);
        // First empty slot. Unsigned add: __len may return math.maxinteger.
        const lua_Integer end = static_cast<lua_Integer>(static_cast<lua_Unsigned>(luaL_len(L, 1)) + 1u);
        lua_Integer pos = end;
        switch (lua_gettop(L)) {
        case 2:
            break;
        case 3:
            pos = luaL_checkinteger(L, 2);
            luaL_argcheck(L, static_cast<lua_Unsigned>(pos) - 1u < static_cast<lua_Unsigned>(end), 2,
                          "position out of bounds");
            if (end > pos && LuaLimits::TableMoveTooLong(pos, end - 1))
                return luaL_error(L, "table.insert: more than %d elements to shift",
                                  static_cast<int>(LuaLimits::kMaxTableMove));
            for (lua_Integer i = end; i > pos; --i) {
                // A long __index chain makes one element expensive: the count limit is not
                // a time limit, so look at the deadline along the way too.
                if ((i & 1023) == 0) ScriptBudgetHook(L, nullptr);
                lua_geti(L, 1, i - 1);
                lua_seti(L, 1, i);
            }
            break;
        default:
            return luaL_error(L, "wrong number of arguments to 'insert'");
        }
        lua_seti(L, 1, pos);
        return 0;
    }

    static int GuardedTableRemove(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        luaL_checktype(L, 1, LUA_TTABLE);
        const lua_Integer size = luaL_len(L, 1);
        lua_Integer pos = luaL_optinteger(L, 2, size);
        if (pos != size)
            luaL_argcheck(L, static_cast<lua_Unsigned>(pos) - 1u <= static_cast<lua_Unsigned>(size), 2,
                          "position out of bounds");
        if (pos < size && LuaLimits::TableMoveTooLong(pos, size - 1))
            return luaL_error(L, "table.remove: more than %d elements to shift",
                              static_cast<int>(LuaLimits::kMaxTableMove));
        lua_geti(L, 1, pos);
        for (; pos < size; ++pos) {
            if ((pos & 1023) == 0) ScriptBudgetHook(L, nullptr);
            lua_geti(L, 1, pos + 1);
            lua_seti(L, 1, pos);
        }
        lua_pushnil(L);
        lua_seti(L, 1, pos);
        return 1;
    }

    // table.concat loops over whatever range it is given, without allocating for empty values.
    static int GuardedTableConcat(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        luaL_checktype(L, 1, LUA_TTABLE);
        const lua_Integer first = luaL_optinteger(L, 3, 1);
        const lua_Integer last = lua_isnoneornil(L, 4) ? luaL_len(L, 1) : luaL_checkinteger(L, 4);
        if (LuaLimits::TableMoveTooLong(first, last))
            return luaL_error(L, "table.concat: more than %d elements",
                              static_cast<int>(LuaLimits::kMaxTableMove));
        // Hand the checked end to the original, so a second __len answer cannot widen it.
        lua_settop(L, 4);
        lua_pushinteger(L, last);
        lua_replace(L, 4);
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    // The comparator table.sort gets from us. One comparison of long strings, or of a C
    // function, runs no Lua code, so the deadline is checked here. Upvalue 1: the script's
    // comparator, or nil for the default `<`.
    static int GuardedSortCompare(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        if (lua_isnil(L, lua_upvalueindex(1))) {
            lua_pushboolean(L, lua_lessthan(L, 1, 2));
            return 1;
        }
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, 2, 1);
        return 1;
    }

    // table.sort reads the length itself: a scripted __len could answer differently from what
    // was checked, so a table with a metatable is refused. Without one the raw length is what
    // the original will read, and it can still be huge (a sparse table's border).
    static int GuardedTableSort(lua_State* L) {
        ScriptBudgetHook(L, nullptr);
        luaL_checktype(L, 1, LUA_TTABLE);
        if (lua_getmetatable(L, 1))
            return luaL_error(L, "table.sort: a table with a metatable is not supported");
        if (lua_rawlen(L, 1) > static_cast<lua_Unsigned>(LuaLimits::kMaxTableMove))
            return luaL_error(L, "table.sort: more than %d elements",
                              static_cast<int>(LuaLimits::kMaxTableMove));
        // Any other second argument is left for the original to refuse.
        if (lua_isnoneornil(L, 2) || lua_isfunction(L, 2)) {
            lua_settop(L, 2);
            lua_pushcclosure(L, GuardedSortCompare, 1);
        }
        return lua_tocfunction(L, lua_upvalueindex(1))(L);
    }

    // Replaces lib.name in place with guard, which gets the original as upvalue 1.
    static void WrapLibFunction(lua_State* L, const char* lib, const char* name, lua_CFunction guard) {
        lua_getglobal(L, lib);
        lua_getfield(L, -1, name);
        lua_pushcclosure(L, guard, 1);
        lua_setfield(L, -2, name);
        lua_pop(L, 1);
    }

    // v1.8.3: a coroutine that died of an error is never closed. ScriptBudgetHook raises from
    // inside luaD_hook, which left co->allowhook at 0; with no pcall inside the coroutine
    // nothing sets it back, and lua_closethread (coroutine.close, and coroutine.wrap on error)
    // would then run its pending __close handlers with hooks off, past the CPU budget.
    // Pending __close handlers of such a coroutine are dropped: a deliberate difference from
    // stock Lua, for coroutines only (a pcall on the main stack restores allowhook first).
    static bool DiedOfError(lua_State* co) {
        const int status = lua_status(co);
        return status != LUA_OK && status != LUA_YIELD;
    }

    // Calls the original library function (upvalue 1) with this call's arguments.
    static int CallOriginal(lua_State* L) {
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_insert(L, 1);
        lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
        return lua_gettop(L);
    }

    // coroutine.close. Upvalue 1 is the original.
    static int GuardedCoroutineClose(lua_State* L) {
        lua_State* co = lua_tothread(L, 1);
        if (co && DiedOfError(co)) {
            lua_pushboolean(L, 0);
            lua_pushliteral(L, "cannot close a coroutine that died of an error");
            return 2;
        }
        return CallOriginal(L);
    }

    // coroutine.resume. Upvalue 1 is the original. Resuming a dead coroutine makes lua_resume
    // allocate its error message on that coroutine; out of memory there, luaD_throw finds no
    // handler on it and luaE_resetthread runs its pending __close handlers with hooks off. So
    // the same answer is given here, without touching the coroutine.
    static int GuardedCoroutineResume(lua_State* L) {
        lua_State* co = lua_tothread(L, 1);
        if (co && DiedOfError(co)) {
            lua_pushboolean(L, 0);
            lua_pushliteral(L, "cannot resume dead coroutine");
            return 2;
        }
        return CallOriginal(L);
    }

    // The function coroutine.wrap returns: lcorolib's auxwrap without the lua_closethread.
    // Upvalue 1 is the coroutine.
    static int GuardedWrapCall(lua_State* L) {
        lua_State* co = lua_tothread(L, lua_upvalueindex(1));
        if (DiedOfError(co))                // see GuardedCoroutineResume
            return luaL_error(L, "cannot resume dead coroutine");
        const int narg = lua_gettop(L);
        if (!lua_checkstack(co, narg))
            return luaL_error(L, "too many arguments to resume");
        lua_xmove(L, co, narg);
        int nres = 0;
        const int status = lua_resume(co, L, narg, &nres);
        if (status == LUA_OK || status == LUA_YIELD) {
            if (!lua_checkstack(L, nres + 1)) {
                lua_pop(co, nres);
                return luaL_error(L, "too many results to resume");
            }
            lua_xmove(co, L, nres);
            return nres;
        }
        lua_xmove(co, L, 1);            // the error, propagated as is
        return lua_error(L);
    }

    // coroutine.wrap, built on GuardedWrapCall.
    static int GuardedCoroutineWrap(lua_State* L) {
        luaL_checktype(L, 1, LUA_TFUNCTION);
        lua_State* co = lua_newthread(L);   // copies L's hook, as coroutine.create does
        lua_pushvalue(L, 1);
        lua_xmove(L, co, 1);
        lua_pushcclosure(L, GuardedWrapCall, 1);
        return 1;
    }

    // Audit M1. Must run before any script: it copies what Initialize installed.
    //  - manifest.lua's fallback: a copy of _G where each library table is itself a copy
    //    and _G still means the real _G. Case variants (addAppId) resolve as in _G.
    //  - packs get their own copy of `string`, and the original, which every string's
    //    methods go through, is hidden: getmetatable("") returns __metatable instead.
    //    So `function string.x` is callable as string.x(s) but not as s:x(). Forwarding
    //    unknown methods to the packs' copy was rejected: manifest.lua's own s:x() would
    //    then run a pack's string.x.
    static void IsolateManifestBuiltins(lua_State* L) {
        lua_pushglobaltable(L);
        PushShallowCopy(L, -1);                         // _G, base
        lua_pushnil(L);
        while (lua_next(L, -2)) {                       // _G, base, key, value
            if (lua_istable(L, -1) && !lua_rawequal(L, -1, -4)) {
                PushShallowCopy(L, -1);
                lua_pushvalue(L, -3);
                lua_insert(L, -2);                      // _G, base, key, value, key, copy
                lua_rawset(L, -5);
            }
            lua_pop(L, 1);
        }
        lua_newtable(L);
        lua_pushcfunction(L, case_insensitive_global_index);
        lua_setfield(L, -2, "__index");
        lua_setmetatable(L, -2);
        g_manifestBaseRef = luaL_ref(L, LUA_REGISTRYINDEX);   // _G

        lua_getfield(L, -1, LUA_STRLIBNAME);
        PushShallowCopy(L, -1);
        lua_setfield(L, -3, LUA_STRLIBNAME);            // _G, original string
        lua_pop(L, 2);
        lua_pushliteral(L, "");
        if (lua_getmetatable(L, -1)) {
            lua_pushliteral(L, "locked");
            lua_setfield(L, -2, "__metatable");
            lua_pop(L, 1);
        }
        lua_pop(L, 1);
    }

    // ── init ─────────────────────────────────────────────────────
    static bool Initialize() {
        std::scoped_lock lock(g_luaMutex);
        if (g_lua_state)
            return true;
        // v1.8.2: luaL_newstate, minus its default allocator (LimitedAlloc caps the heap) and
        // its default warnings. The panic function only has to return: Lua then aborts, as the
        // stock one does after printing.
        g_lua_state = lua_newstate(LimitedAlloc, &g_luaMemory, luaL_makeseed(nullptr));
        if (!g_lua_state)
            return false;
        lua_atpanic(g_lua_state, [](lua_State* L) {
            [[maybe_unused]] const char* msg = lua_tostring(L, -1);
            LOG_WARN("Lua panic (unprotected error): {}", msg ? msg : "unknown");
            return 0;
        });
        // Sandbox (v1.8.0): .lua files are untrusted and run inside steam.exe, so only
        // libraries with no reach outside the interpreter are opened. No package
        // (loadlib/require load DLLs), os (processes, files), io or debug.
        static constexpr luaL_Reg kSafeLibs[] = {
            {"_G",              luaopen_base},
            {LUA_COLIBNAME,     luaopen_coroutine},
            {LUA_TABLIBNAME,    luaopen_table},
            {LUA_STRLIBNAME,    luaopen_string},
            {LUA_MATHLIBNAME,   luaopen_math},
            {LUA_UTF8LIBNAME,   luaopen_utf8},
        };
        for (const luaL_Reg& lib : kSafeLibs) {
            luaL_requiref(g_lua_state, lib.name, lib.func, 1);
            lua_pop(g_lua_state, 1);
        }
        // The base library still reads files and loads bytecode, which can corrupt memory.
        // collectgarbage (v1.8.2): "stop" would switch the collector off for every script
        // and for the engine, and the memory cap relies on it running.
        // xpcall (v1.8.2): Lua calls L->errfunc inside luaG_errormsg before luaD_pcall
        // restores L->allowhook (left 0 by luaD_hook around ScriptBudgetHook), so an
        // xpcall message handler runs with hooks off and escapes the CPU budget (pcall stays).
        for (const char* name : {"dofile", "loadfile", "load", "collectgarbage", "xpcall"}) {
            lua_pushnil(g_lua_state);
            lua_setglobal(g_lua_state, name);
        }
        lua_getglobal(g_lua_state, "setmetatable");
        lua_pushcclosure(g_lua_state, SafeSetmetatable, 1);
        lua_setglobal(g_lua_state, "setmetatable");
        // v1.8.3: coroutine.close/resume/wrap never close or resume a coroutine that died of
        // an error.
        lua_getglobal(g_lua_state, LUA_COLIBNAME);
        lua_getfield(g_lua_state, -1, "close");
        lua_pushcclosure(g_lua_state, GuardedCoroutineClose, 1);
        lua_setfield(g_lua_state, -2, "close");
        lua_getfield(g_lua_state, -1, "resume");
        lua_pushcclosure(g_lua_state, GuardedCoroutineResume, 1);
        lua_setfield(g_lua_state, -2, "resume");
        lua_pushcfunction(g_lua_state, GuardedCoroutineWrap);
        lua_setfield(g_lua_state, -2, "wrap");
        lua_pop(g_lua_state, 1);

        // In place, so string methods (("x"):rep) and every later copy get the guard too.
        WrapLibFunction(g_lua_state, LUA_STRLIBNAME, "rep", GuardedStringRep);
        WrapLibFunction(g_lua_state, LUA_TABLIBNAME, "move", GuardedTableMove);
        WrapLibFunction(g_lua_state, LUA_TABLIBNAME, "insert", GuardedTableInsert);
        WrapLibFunction(g_lua_state, LUA_TABLIBNAME, "remove", GuardedTableRemove);
        WrapLibFunction(g_lua_state, LUA_TABLIBNAME, "concat", GuardedTableConcat);
        WrapLibFunction(g_lua_state, LUA_TABLIBNAME, "sort", GuardedTableSort);

        // Set up case-insensitive global lookup via __index on _G's metatable.
        lua_getglobal(g_lua_state, "_G");
        if (!lua_getmetatable(g_lua_state, -1)) {
            lua_newtable(g_lua_state);
        }
        lua_pushcfunction(g_lua_state, case_insensitive_global_index);
        lua_setfield(g_lua_state, -2, "__index");
        lua_setmetatable(g_lua_state, -2);
        lua_pop(g_lua_state, 1);  // pop _G

        // Register custom helper functions for scripts.
        // All functions use register_func() so any case variant works
        // (e.g. setAppTICKET, addAppId, SETManifestid, etc.).
        register_func(g_lua_state, "addappid", lua_addappid);
        register_func(g_lua_state, "addtoken", lua_addtoken);
        register_func(g_lua_state, "setlegacycdkey", lua_setlegacycdkey);
        register_func(g_lua_state, "addprocess", lua_addprocess);
        register_func(g_lua_state, "forcedenuvo", lua_forcedenuvo);
        register_func(g_lua_state, "setmanifestid", lua_setManifestid);
        register_func(g_lua_state, "setappticket", lua_setAppticket);
        register_func(g_lua_state, "seteticket", lua_setEticket);
        register_func(g_lua_state, "setstat", lua_setStat);
        IsolateManifestBuiltins(g_lua_state);   // copies everything above
        // Last: lua_newthread copies the hook from here to every LuaCall coroutine.
        lua_sethook(g_lua_state, ScriptBudgetHook, LUA_MASKCOUNT, kHookStep);
        return true;
    }

    void SetScriptBudgetMsForTesting(unsigned milliseconds) {
        g_scriptBudgetMs = milliseconds;
    }

    // ── public query API ─────────────────────────────────────────
    AppId_t GetAppIdForProcess(const std::string& imageName) {
        std::string lower(imageName);
        for (char& ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        std::shared_lock lock(g_stateMutex);
        const auto it = ProcessNameAppIdMap.find(lower);
        return it != ProcessNameAppIdMap.end() ? it->second : k_uAppIdInvalid;
    }

    bool IsForcedDenuvo(AppId_t appId) {
        std::shared_lock lock(g_stateMutex);
        return ForcedDenuvoSet.count(appId) > 0;
    }

    std::string GetEticketUrl() {
        std::shared_lock lock(g_stateMutex);
        return EticketUrl;
    }

    // Caller holds g_stateMutex (shared or exclusive).
    static bool IsOwnedLocked(AppId_t AppId) {
        return OwnedAppIdSet.count(AppId) > 0;
    }

    bool HasDepot(AppId_t DepotId,bool excludeOwned) {
        std::shared_lock lock(g_stateMutex);
        return DepotKeySet.count(DepotId) && (!excludeOwned || !IsOwnedLocked(DepotId));
    }

    bool IsOwned(AppId_t AppId) {
        std::shared_lock lock(g_stateMutex);
        return IsOwnedLocked(AppId);
    }

    void MarkOwned(AppId_t AppId) {
        bool inserted = false;
        {
            std::unique_lock lock(g_stateMutex);
            inserted = OwnedAppIdSet.insert(AppId).second;
        }
        if (inserted) {
            LOG_PACKAGE_INFO("Marking app {} as owned", AppId);
        }
    }

    std::vector<AppId_t> GetAllDepotIds() {
        std::shared_lock lock(g_stateMutex);
        std::vector<AppId_t> DepotIds;
        DepotIds.reserve(DepotKeySet.size());
        for (const auto& pair : DepotKeySet) {
            DepotIds.push_back(pair.first);
        }
        return DepotIds;
    }

    std::vector<uint8> GetDecryptionKey(AppId_t DepotId) {
        std::vector<uint8> keyBytes;
        std::shared_lock lock(g_stateMutex);
        const auto it = DepotKeySet.find(DepotId);
        if (it != DepotKeySet.end()) {
            const std::string& keyStr = it->second;  // valid only while the lock is held
            // Convert hex string to byte vector.
            for (size_t i = 0; i < keyStr.length(); i += 2) {
                keyBytes.push_back(ParseHexByte(std::string_view(keyStr).substr(i, 2)));
            }
        }
        return keyBytes;
    }

    uint64_t GetAccessToken(AppId_t AppId) {
        std::shared_lock lock(g_stateMutex);
        const auto it = AccessTokenSet.find(AppId);
        return it != AccessTokenSet.end() ? it->second : 0;
    }

    std::optional<std::string> GetLegacyCDKey(AppId_t AppId) {
        std::shared_lock lock(g_stateMutex);
        auto it = LegacyCDKeySet.find(AppId);
        if (it != LegacyCDKeySet.end())
            return it->second;
        return std::nullopt;
    }

    uint64_t GetStatSteamId(AppId_t AppId) {
        {
            std::shared_lock lock(g_stateMutex);
            const auto it = StatSteamIdSet.find(AppId);
            if (it != StatSteamIdSet.end())
                return it->second;
        }
        // Network call: must run with the lock released.
        uint64_t apiSteamId = 0;
        if (StatsClient::FetchStatSteamId(AppId, &apiSteamId))
            return apiSteamId;
        return kDefaultStatSteamId;
    }

    uint32_t GetPurchaseTime(AppId_t AppId) {
        std::shared_lock lock(g_stateMutex);
        auto it = g_purchaseTime.find(AppId);
        return it != g_purchaseTime.end() ? it->second : 0;
    }

    // ponytail: returns a copy of the whole table (a reference into ManifestOverrides
    // would dangle across a reload). Only BuildDepotDependency needs the table, once
    // per call, and it is a handful of lua-pinned depots; if it ever grows large, add
    // a per-depot GetManifestOverride(depotId) lookup.
    std::unordered_map<uint64_t, ManifestOverride> GetManifestOverrides() {
        std::shared_lock lock(g_stateMutex);
        return ManifestOverrides;
    }

    bool HasManifestOverride(uint64_t depotId) {
        std::shared_lock lock(g_stateMutex);
        return ManifestOverrides.count(depotId) != 0;
    }

    bool HasManifestCodeFunc() {
        return g_hasManifestCodeFunc;
    }

    bool CallManifestFetchCode(uint64_t gid, uint64_t* outCode) {
        // The flag is only ever set after g_lua_state exists.
        if (!g_hasManifestCodeFunc)
            return false;

        LuaCall call;
        lua_State* L = call.get();

        PushManifestFn(L, "fetch_manifest_code");
        lua_pushinteger(L, static_cast<lua_Integer>(gid));

        if (ProtectedCall(L, 1, 1) != LUA_OK) {
            LOG_MANIFEST_WARN("fetch_manifest_code({}) error: {}", gid,
                             lua_tostring(L, -1));
            lua_pop(L, 1);
            return false;
        }

        // nil → fallback to config url (normal, not an error)
        if (lua_isnil(L, -1)) {
            LOG_MANIFEST_WARN("fetch_manifest_code({}) returned nil", gid);
            lua_pop(L, 1);
            return false;
        }

        // The function must return a digit string (uint64 as decimal).
        // tonumber() loses precision for values > 2^53; string is safe.
        if (lua_isinteger(L, -1)) {
            *outCode = static_cast<uint64_t>(lua_tointeger(L, -1));
        } else if (lua_isstring(L, -1)) {
            const char* s = lua_tostring(L, -1);
            uint64_t parsed = 0;
            if (!ParseUInt64Decimal(s, &parsed)) {
                LOG_MANIFEST_WARN("fetch_manifest_code({}) returned invalid numeric string ({} chars)",
                                 gid, std::strlen(s));
                lua_pop(L, 1);
                return false;
            }
            *outCode = parsed;
        } else {
            LOG_MANIFEST_WARN("fetch_manifest_code({}) unexpected type (expected digit-string)",
                             gid);
            lua_pop(L, 1);
            return false;
        }

        LOG_MANIFEST_INFO("fetch_manifest_code({}) returned a code", gid);
        lua_pop(L, 1);
        return true;
    }

    bool HasManifestCodeFuncEx() {
        return g_hasManifestCodeFuncEx;
    }

    bool CallManifestFetchCodeEx(uint64_t app_id, uint64_t depot_id, uint64_t gid, uint64_t* outCode) {
        if (!g_hasManifestCodeFuncEx)
            return false;

        LuaCall call;
        lua_State* L = call.get();

        PushManifestFn(L, "fetch_manifest_code_ex");
        lua_pushinteger(L, static_cast<lua_Integer>(app_id));
        lua_pushinteger(L, static_cast<lua_Integer>(depot_id));
        lua_pushinteger(L, static_cast<lua_Integer>(gid));

        if (ProtectedCall(L, 3, 1) != LUA_OK) {
            LOG_MANIFEST_WARN("fetch_manifest_code_ex({}, {}, {}) error: {}", app_id, depot_id, gid,
                             lua_tostring(L, -1));
            lua_pop(L, 1);
            return false;
        }

        if (lua_isnil(L, -1)) {
            LOG_MANIFEST_WARN("fetch_manifest_code_ex({}, {}, {}) returned nil", app_id, depot_id, gid);
            lua_pop(L, 1);
            return false;
        }

        if (lua_isinteger(L, -1)) {
            *outCode = static_cast<uint64_t>(lua_tointeger(L, -1));
        } else if (lua_isstring(L, -1)) {
            const char* s = lua_tostring(L, -1);
            uint64_t parsed = 0;
            if (!ParseUInt64Decimal(s, &parsed)) {
                LOG_MANIFEST_WARN("fetch_manifest_code_ex({}, {}, {}) returned invalid numeric string ({} chars)",
                                 app_id, depot_id, gid, std::strlen(s));
                lua_pop(L, 1);
                return false;
            }
            *outCode = parsed;
        } else {
            LOG_MANIFEST_WARN("fetch_manifest_code_ex({}, {}, {}) unexpected type (expected digit-string)",
                             app_id, depot_id, gid);
            lua_pop(L, 1);
            return false;
        }

        LOG_MANIFEST_INFO("fetch_manifest_code_ex({}, {}, {}) returned a code", app_id, depot_id, gid);
        lua_pop(L, 1);
        return true;
    }

    // ── per-file unload ────────────────────────────────────────
    struct UnloadStats {
        size_t depots = 0;
        size_t overrides = 0;
    };

    // Caller holds g_stateMutex exclusively. DepotKeySet / g_depotRefCount /
    // g_fileDepots must change together or a reader could see a depot whose
    // bookkeeping is already gone. No Lua, network or logging in here (a
    // debug-level log is a file write); log the returned counts after unlocking.
    static UnloadStats UnloadFileLocked(const std::string& filePath) {
        UnloadStats stats;
        auto depotsIt = g_fileDepots.find(filePath);
        auto manifestIt = g_fileManifestOverrides.find(filePath);
        if (depotsIt == g_fileDepots.end() && manifestIt == g_fileManifestOverrides.end()) return stats;

        if (depotsIt != g_fileDepots.end()) {
            for (AppId_t id : depotsIt->second) {
                if (--g_depotRefCount[id] == 0) {
                    g_depotRefCount.erase(id);
                    DepotKeySet.erase(id);
                    g_purchaseTime.erase(id);
                    g_pendingRemovals.push_back(id);
                }
            }

            stats.depots = depotsIt->second.size();
            g_fileDepots.erase(depotsIt);
        }

        if (manifestIt != g_fileManifestOverrides.end()) {
            std::vector<uint64_t> affectedDepots;
            affectedDepots.reserve(manifestIt->second.size());
            for (const auto& [depotId, _] : manifestIt->second) {
                affectedDepots.push_back(depotId);
                auto filesIt = g_depotOverrideFiles.find(depotId);
                if (filesIt != g_depotOverrideFiles.end()) {
                    filesIt->second.erase(filePath);
                    if (filesIt->second.empty()) g_depotOverrideFiles.erase(filesIt);
                }
            }

            g_fileManifestOverrides.erase(manifestIt);
            for (uint64_t depotId : affectedDepots) {
                RebuildManifestOverride(depotId);
            }

            stats.overrides = affectedDepots.size();
        }

        g_fileParseSequence.erase(filePath);
        g_fileMtime.erase(filePath);
        return stats;
    }

    static void LogUnload([[maybe_unused]] const std::string& filePath, const UnloadStats& stats) {
        if (stats.depots)
            LOG_PACKAGE_INFO("UnloadFile: removed {} depots from {}", stats.depots, filePath);
        if (stats.overrides)
            LOG_MANIFEST_INFO("UnloadFile: removed {} manifest override(s) from {}", stats.overrides, filePath);
    }

    void UnloadFile(const std::string& filePath) {
        UnloadStats stats;
        {
            std::unique_lock lock(g_stateMutex);
            stats = UnloadFileLocked(filePath);
        }
        LogUnload(filePath, stats);

        // Deleting manifest.lua also drops its _ENV, so its functions (and its network
        // access) go away now instead of lingering until Steam restarts. Only the file that
        // owns the env drops it (v1.8.2): deleting another manifest.lua from a second
        // [lua].paths folder must not take the working one down.
        if (IsManifestLua(filePath)) {
            std::scoped_lock lock(g_luaMutex);
            if (g_manifestOwner.empty() || SamePath(g_manifestOwner, filePath)) {
                if (g_manifestEnvRef != LUA_NOREF) {
                    luaL_unref(g_lua_state, LUA_REGISTRYINDEX, g_manifestEnvRef);
                    g_manifestEnvRef = LUA_NOREF;
                }
                g_manifestOwner.clear();
                g_hasManifestCodeFunc = false;
                g_hasManifestCodeFuncEx = false;
            } else {
                LOG_WARN("manifest.lua removed ({}), but the one in use is {}: kept", filePath, g_manifestOwner);
            }
        }
    }

    std::vector<AppId_t> TakePendingRemovals() {
        std::vector<AppId_t> result;
        std::unique_lock lock(g_stateMutex);
        result.swap(g_pendingRemovals);
        return result;
    }

    std::vector<AppId_t> TakePendingAdditions() {
        std::vector<AppId_t> result;
        std::unique_lock lock(g_stateMutex);
        result.swap(g_pendingAdditions);
        return result;
    }

    static std::vector<std::string> CollectLuaFiles(const std::string& directory) {
        std::vector<std::string> files;

        // directory is UTF-8 (threaded through from LuaDir/[lua].paths in dllmain.cpp,
        // ultimately OSTPlatform::DynamicLibrary::GetCurrentDirectoryPath() or TOML
        // content). Decode once via Utf8ToPath instead of letting each call below
        // implicitly construct a path(std::string) (ANSI codepage on MSVC) -- for a
        // non-ASCII Steam install path that silently enumerates zero files instead of
        // the real stplug-in directory.
        const std::filesystem::path dirPath = OSTPlatform::Encoding::Utf8ToPath(directory);

        std::error_code ec;
        if (!std::filesystem::exists(dirPath, ec))
            std::filesystem::create_directories(dirPath, ec);
        if (!std::filesystem::exists(dirPath, ec) || !std::filesystem::is_directory(dirPath, ec))
            return files;

        // entry.path() here is native (wide) from directory_iterator. Narrow it via
        // PathToUtf8 (not .string(), which is ANSI-codepage) so this list is on the
        // same footing as LuaFileWatcher::ToFileChanges, which builds its paths as
        // UTF-8 (dir + Encoding::WideToUtf8(relativePath) from ReadDirectoryChangesW).
        // Both producers feeding ParseFile/UnloadFile must agree on encoding: besides
        // the open() call inside ParseFile, filePath is also used as a map key there,
        // so a startup scan (ANSI) and a later hot-reload (UTF-8) of the same
        // non-ASCII path used to decode to different byte strings -- silently
        // duplicating the entry instead of replacing it.
        for (const auto& entry : std::filesystem::directory_iterator(dirPath, ec)) {
            if (ec) break;
            if (!entry.is_regular_file()) continue;
            if (entry.path().extension() != ".lua") continue;
            files.push_back(OSTPlatform::Encoding::PathToUtf8(entry.path()));
        }
        return files;
    }

    // ── single-file parser ──────────────────────────────────────
    void ParseFile(const std::string& filePath) {
        if (!Initialize()) return;

        // filePath is UTF-8 from both callers (CollectLuaFiles' startup scan and
        // LuaFileWatcher's hot-reload -- see the comment there); decode via
        // Utf8ToPath rather than the ANSI-codepage path(std::string) constructor.
        const std::filesystem::path path = OSTPlatform::Encoding::Utf8ToPath(filePath);
        std::ifstream file(path);
        if (!file) {
            // Fail-safe: a writer holding the file mid-save must not unload the games
            // it contributed. A real deletion arrives as a Removed event (UnloadFile).
            LOG_WARN("ParseFile: failed to open {}, keeping any loaded version",
                     OSTPlatform::Encoding::PathToUtf8(path.filename()));
            return;
        }

        // Capture the file's last-modified time (unix epoch, seconds) so
        // lua_addappid can stamp it onto every appId this file contributes.
        // Portable conversion that does not require C++20 clock_cast.
        uint32_t mtime = 0;
        {
            std::error_code ec;
            auto ftime = std::filesystem::last_write_time(path, ec);
            if (!ec) {
                auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
                    ftime - decltype(ftime)::clock::now() + std::chrono::system_clock::now());
                mtime = static_cast<uint32_t>(std::chrono::system_clock::to_time_t(sctp));
            }
        }

        // Read it all and close before running anything: a script can block in HTTP for
        // seconds, and an open handle would stop the file being replaced meanwhile.
        std::vector<std::string> lines;
        for (std::string text; std::getline(file, text);)
            lines.push_back(std::move(text));
        const bool readFailed = file.bad();
        file.close();

        // Neither lock is held across HTTP: lua_pcall may block in http_get/http_post
        // (which release g_luaMutex), and g_stateMutex is not taken until the commit.
        // Staging lasts to the end of ParseFile; the commit's ops never stage anything.
        StagedParse staged;
        bool incomplete = false;
        bool overBudget = false;
        {
            LuaCall call;
            lua_State* L = call.get();

            std::string chunk;
            // Only manifest.lua runs with the _ENV that holds http_get/http_post (v1.8.1). Each
            // parse gets a fresh one, kept alive by a registry ref until AdoptManifestEnv.
            const bool isManifest = IsManifestLua(filePath);
            int newEnvRef = LUA_NOREF;
            if (isManifest) {
                NewManifestEnv(L);
                newEnvRef = luaL_ref(L, LUA_REGISTRYINDEX);
            }
            const auto loadChunk = [&] {
                int rc;
                {
                    ScriptScope scope;   // compiling a huge chunk is script-sized work too
                    rc = luaL_loadstring(L, chunk.c_str());
                }
                if (rc == LUA_OK && isManifest) {
                    lua_rawgeti(L, LUA_REGISTRYINDEX, newEnvRef);
                    lua_setupvalue(L, -2, 1);   // a main chunk's only upvalue is _ENV
                }
                return rc;
            };
            int lineNo = 0;
            // Each complete statement runs as its own chunk, so one failing call does not
            // stop the rest of the file. A top-level `local` only lives as long as its
            // chunk, though: from the first chunk that starts with one, the rest of the
            // file is held and run as a single chunk at the end (v1.7.0), with plain Lua
            // semantics. Files without a top-level local behave exactly as before.
            // An error in the held chunk would stop every statement after it, so it makes
            // the file count as incomplete: a reload keeps the previous version rather
            // than dropping the rest of the file (a first load applies what ran).
            int holdFrom = 0;           // line where the held chunk starts; 0 = not holding
            bool heldFailed = false;
            bool chunkFailed = false;   // any chunk raised, held or not: decides the manifest env
            const auto runChunk = [&](int rc) {
                if (rc == LUA_OK) {
                    if (ProtectedCall(L, 0, 0) != LUA_OK) {
                        [[maybe_unused]] const char* err = lua_tostring(L, -1);
                        LOG_WARN("{}:{}: {}", OSTPlatform::Encoding::PathToUtf8(path.filename()),
                                 holdFrom ? holdFrom : lineNo, err ? err : "unknown");
                        heldFailed = holdFrom != 0;
                        chunkFailed = true;
                    }
                    chunk.clear();
                } else if (rc == LUA_ERRSYNTAX) {
                    lua_pop(L, 1);
                } else {
                    [[maybe_unused]] const char* err = lua_tostring(L, -1);
                    LOG_WARN("{}:{}: {}", OSTPlatform::Encoding::PathToUtf8(path.filename()), lineNo, err ? err : "unknown");
                    lua_pop(L, 1);
                    chunk.clear();
                    heldFailed = holdFrom != 0;
                    chunkFailed = true;
                }
            };
            for (const std::string& line : lines) {
                ++lineNo;
                if (!chunk.empty()) chunk += '\n';
                chunk += line;
                if (holdFrom) continue;

                lua_settop(L, 0);
                const int rc = loadChunk();
                if (rc == LUA_OK && StartsWithLocal(chunk)) {
                    lua_settop(L, 0);
                    // The chunk may span several lines; Lua numbers the held chunk's
                    // lines from its first one.
                    holdFrom = lineNo - static_cast<int>(std::count(chunk.begin(), chunk.end(), '\n'));
                    continue;
                }
                runChunk(rc);
                if (t_overBudget) break;   // every later chunk would fail on its first instruction
            }
            if (holdFrom && !t_overBudget) {
                lua_settop(L, 0);
                const int rc = loadChunk();
                if (rc == LUA_ERRSYNTAX) {
                    [[maybe_unused]] const char* err = lua_tostring(L, -1);
                    LOG_WARN("{}:{}: {}", OSTPlatform::Encoding::PathToUtf8(path.filename()), holdFrom,
                             err ? err : "unknown");
                }
                runChunk(rc);   // a syntax error leaves `chunk` set: the file counts as incomplete
            }
            lua_settop(L, 0);

            // Zero lines counts: truncating is the first step of a non-atomic save.
            overBudget = t_overBudget;
            incomplete = lineNo == 0 || !chunk.empty() || heldFailed || readFailed || overBudget;
            if (incomplete) {
                LOG_WARN("{}: empty, ends mid-statement, failed after a top-level local, or over its budget", OSTPlatform::Encoding::PathToUtf8(path.filename()));
            }
            if (isManifest) {
                if (overBudget) {
                    luaL_unref(L, LUA_REGISTRYINDEX, newEnvRef);
                    LOG_WARN("manifest.lua: over budget, discarding new env");
                } else {
                    AdoptManifestEnv(L, newEnvRef, filePath, !incomplete && !chunkFailed);
                }
            }

            // Check for manifest code functions after parsing. Each flag is stored
            // once (not reset to false first) so a concurrent HasManifestCodeFunc*()
            // never sees a transient false while the function is still defined.
            PushManifestFn(L, "fetch_manifest_code");
            const bool hasCodeFunc = lua_isfunction(L, -1);
            lua_pop(L, 1);
            g_hasManifestCodeFunc = hasCodeFunc;
            if (hasCodeFunc) {
                LOG_INFO("manifest.lua: fetch_manifest_code found");
            }

            PushManifestFn(L, "fetch_manifest_code_ex");
            const bool hasCodeFuncEx = lua_isfunction(L, -1);
            lua_pop(L, 1);
            g_hasManifestCodeFuncEx = hasCodeFuncEx;
            if (hasCodeFuncEx) {
                LOG_INFO("manifest.lua: fetch_manifest_code_ex found");
            }
        }

        // Commit: readers see the old file or the new one, nothing in between.
        // A truncated file (half-saved, or a syntax error that swallowed the rest)
        // must not replace a loaded version. With nothing loaded yet its complete
        // statements still apply, and a failing statement never blocks a reload: one
        // bad line in an otherwise valid file has always been skipped, not fatal.
        // ponytail: truncation that lands exactly on a statement boundary looks like a
        // complete file; only an atomic replace by the writer can rule that out. A file
        // emptied on purpose keeps its old version until deleted or Steam restarts.
        // Discarding also only covers config state: setAppTicket/setETicket and Lua
        // globals took effect during the run, and are redone by the next good parse.
        UnloadStats stats;
        bool keptPrevious = false;
        {
            std::unique_lock lock(g_stateMutex);
            const bool hadPrevious = g_fileDepots.contains(filePath) ||
                                     g_fileManifestOverrides.contains(filePath);
            keptPrevious = incomplete && hadPrevious;
            if (!keptPrevious && !overBudget) {
                stats = UnloadFileLocked(filePath);
                g_fileParseSequence[filePath] = ++g_nextFileParseSequence;
                g_fileMtime[filePath] = mtime;
                g_currentFile = filePath;
                for (const auto& op : staged.ops) {
                    op();
                }
                g_currentFile.clear();
            }
        }

        LogUnload(filePath, stats);
        if (keptPrevious) {
            LOG_WARN("{}: keeping the previously loaded version", OSTPlatform::Encoding::PathToUtf8(path.filename()));
        } else if (overBudget) {
            LOG_WARN("{}: over its budget, discarding", OSTPlatform::Encoding::PathToUtf8(path.filename()));
        }
    }

    // ── directory scanner ────────────────────────────────────────
    std::vector<std::string> MergeWatchDirs(const std::vector<std::string>& configured,
                                            const std::string& defaultDir) {
        namespace fs = std::filesystem;

        // Canonical, case-folded key for a directory so relative and absolute spellings
        // of the same location compare equal. weakly_canonical resolves against the
        // current working directory (Steam's install root at runtime), matching how the
        // paths are later opened.
        auto key = [](const std::string& p) -> std::string {
            // p is UTF-8 (same origin as CollectLuaFiles's directory); decode once via
            // Utf8ToPath rather than the ANSI-codepage path(std::string) constructor,
            // matching how CollectLuaFiles/ParseDirectory later open the same directory.
            const std::filesystem::path utf8Path = OSTPlatform::Encoding::Utf8ToPath(p);
            std::error_code ec;
            fs::path c = fs::weakly_canonical(utf8Path, ec);
            if (ec || c.empty()) c = fs::absolute(utf8Path, ec);
            if (ec || c.empty()) c = utf8Path.lexically_normal();
            std::string s = OSTPlatform::Encoding::PathToUtf8(c);
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            return s;
        };

        std::vector<std::string> out;
        std::vector<std::string> seen;
        auto add = [&](const std::string& dir) {
            if (dir.empty()) return;
            const std::string k = key(dir);
            if (std::find(seen.begin(), seen.end(), k) != seen.end()) return;
            seen.push_back(k);
            out.push_back(dir);
        };

        for (const auto& d : configured) add(d);
        add(defaultDir);   // appended only if it isn't already covered above
        return out;
    }

    void ParseDirectory(const std::string& directory) {
        if (!Initialize()) return;

        for (const auto& filePath : CollectLuaFiles(directory)) {
            ParseFile(filePath);
        }

        // Initial parse — discard pending additions so NotifyLicenseChanged
        // only sees changes that happen after startup.
        std::unique_lock lock(g_stateMutex);
        g_pendingAdditions.clear();
    }

    void ReloadDirectories(const std::vector<std::string>& directories, bool clearPendingAdditions) {
        if (!Initialize()) return;

        std::unordered_set<std::string> activeFiles;
        std::vector<std::string> orderedFiles;

        for (const auto& directory : directories) {
            for (const auto& filePath : CollectLuaFiles(directory)) {
                if (activeFiles.insert(filePath).second) {
                    orderedFiles.push_back(filePath);
                }
            }
        }

        std::unordered_set<std::string> trackedSet;
        std::vector<std::string> trackedFiles;
        auto rememberTracked = [&](const std::string& filePath) {
            if (trackedSet.insert(filePath).second) {
                trackedFiles.push_back(filePath);
            }
        };

        {
            // Snapshot the tracked file names, then release before UnloadFile/
            // ParseFile (which lock exclusively themselves).
            std::shared_lock lock(g_stateMutex);
            for (const auto& [filePath, _] : g_fileDepots) {
                rememberTracked(filePath);
            }
            for (const auto& [filePath, _] : g_fileManifestOverrides) {
                rememberTracked(filePath);
            }
        }

        for (const auto& filePath : trackedFiles) {
            if (!activeFiles.contains(filePath)) {
                UnloadFile(filePath);
            }
        }

        // A manifest.lua with no addappid is never "tracked" above: drop its env here when
        // its file is gone (a watcher overflow may have swallowed the deletion).
        std::string owner;
        {
            std::scoped_lock lock(g_luaMutex);
            owner = g_manifestOwner;
        }
        if (!owner.empty() && std::ranges::none_of(activeFiles, [&](const std::string& f) { return SamePath(f, owner); }))
            UnloadFile(owner);

        for (const auto& filePath : orderedFiles) {
            ParseFile(filePath);
        }

        if (clearPendingAdditions) {
            std::unique_lock lock(g_stateMutex);
            g_pendingAdditions.clear();
        }
    }

}
