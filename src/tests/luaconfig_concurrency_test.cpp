// Regression tests for LuaConfig's concurrency contract, run against the real
// LuaConfig.cpp and the real Lua interpreter. Only the units it would reach the
// network or the credential store through are faked, at link time, below.
//
// The fake HTTP call parks a script mid-http_get on a latch, which makes the
// interesting interleavings deterministic: "a reload is in flight" and "another
// thread enters Lua meanwhile" happen every run, not once in a thousand.
//
// The stress test only proves anything under a race detector. MSVC has no
// ThreadSanitizer, so src/tests/linux/luaconfig builds this file under TSan and
// ASan+UBSan in CI, with Lua itself instrumented.
#include "OSTPlatform/include/Encoding.h"
#include "OSTPlatform/include/Http.h"
#include "Utils/Config/LuaConfig.h"
#include "Utils/SteamMetadata/StatsClient.h"
#include "Utils/SteamMetadata/VersionPinLogic.h"
#include "Utils/Tickets/AppTicket.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

namespace {
    constexpr std::string_view kBlockingUrl = "test://block";
    constexpr auto kLatchTimeout = 10s;

    std::mutex g_httpMutex;
    std::condition_variable g_httpCv;
    bool g_httpEntered = false;
    bool g_httpReleased = false;
    std::wstring g_httpLastHeaders;
    std::atomic<int> g_httpCalls{0};
}

// ── Link-time fakes ─────────────────────────────────────────────
namespace OSTPlatform::Http {
    Result Execute(const wchar_t*, const char* url, const void*, uint32_t, const wchar_t* headers,
                   uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {
        ++g_httpCalls;
        if (headers) {
            std::scoped_lock lock(g_httpMutex);
            g_httpLastHeaders = headers;
        }
        if (kBlockingUrl == url) {
            std::unique_lock lock(g_httpMutex);
            g_httpEntered = true;
            g_httpCv.notify_all();
            g_httpCv.wait_for(lock, kLatchTimeout, [] { return g_httpReleased; });
        }
        Result result;
        result.body = std::string_view(url) == "test://nul" ? std::string("a\0b", 3) : std::string("777");
        result.status = 200;
        result.ok = true;
        return result;
    }
}

namespace StatsClient {
    bool FetchStatSteamId(AppId_t, uint64_t*) { return false; }
}

namespace AppTicket {
    bool WriteAppOwnershipTicket(AppId_t, const std::vector<uint8_t>&) { return true; }
    bool WriteEncryptedTicket(AppId_t, const std::vector<uint8_t>&) { return true; }
}

#ifndef _WIN32
// Numbers.cpp's wide-string overloads reference this. LuaConfig never calls them,
// and the Linux Encoding.h stand-in has no wide API.
namespace OSTPlatform::Encoding {
    std::string WideToUtf8(std::wstring_view) { return {}; }
}
#endif

namespace {
    namespace fs = std::filesystem;

    // Runs ParseFile on its own thread; the constructor returns once the script is
    // parked inside http_get on kBlockingUrl.
    class ParseParkedInHttp {
    public:
        explicit ParseParkedInHttp(std::string file)
            : thread_([file = std::move(file)] { LuaConfig::ParseFile(file); }) {
            std::unique_lock lock(g_httpMutex);
            parked_ = g_httpCv.wait_for(lock, kLatchTimeout, [] { return g_httpEntered; });
        }
        ~ParseParkedInHttp() { Finish(); }

        [[nodiscard]] bool Parked() const { return parked_; }

        void Finish() {
            {
                std::scoped_lock lock(g_httpMutex);
                g_httpReleased = true;
            }
            g_httpCv.notify_all();
            if (thread_.joinable()) thread_.join();
        }

    private:
        std::thread thread_;
        bool parked_ = false;
    };

    class LuaConfigConcurrency : public ::testing::Test {
    protected:
        void SetUp() override {
            const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
            dir_ = fs::temp_directory_path() / (std::string("amethyst_luaconfig_") + info->name());
            fs::remove_all(dir_);
            fs::create_directories(dir_);

            std::scoped_lock lock(g_httpMutex);
            g_httpEntered = false;
            g_httpReleased = false;
        }

        void TearDown() override {
            for (const auto& f : writtenFiles_)
                LuaConfig::UnloadFile(f);
            writtenFiles_.clear();
            LuaConfig::SetScriptBudgetMsForTesting(5000);   // the default; tests shrink it
            std::error_code ec;
            fs::remove_all(dir_, ec);
        }

        // _G is shared by every test in this process: runs `lua` as a file when the scope
        // ends, even after a failed ASSERT returned early.
        [[nodiscard]] auto RestoreGlobalsOnExit(std::string lua) {
            struct Guard {
                std::function<void()> run;
                ~Guard() { run(); }
            };
            return Guard{[this, lua = std::move(lua)] { LuaConfig::ParseFile(WriteLua("restore_globals.lua", lua)); }};
        }

        std::string WriteLua(const std::string& name, const std::string& content) {
            const fs::path path = dir_ / name;
            std::ofstream(path, std::ios::trunc) << content;
            std::string utf8 = OSTPlatform::Encoding::PathToUtf8(path);
            if (std::find(writtenFiles_.begin(), writtenFiles_.end(), utf8) == writtenFiles_.end())
                writtenFiles_.push_back(utf8);
            return utf8;
        }

        fs::path dir_;
        std::vector<std::string> writtenFiles_;
    };
}

// Risk 3: the reload gap. While a reload's script is blocked in HTTP (seconds, in
// production), the previous version must stay fully visible and the new one must
// not leak out partially.
TEST_F(LuaConfigConcurrency, ReloadSwapsAtomicallyWithNoGapWhileScriptIsBlocked) {
    // manifest.lua: the only file with http_get (v1.8.1).
    const std::string file = WriteLua("manifest.lua", "addappid(1001)\naddappid(1003)\n");
    LuaConfig::ParseFile(file);
    ASSERT_TRUE(LuaConfig::HasDepot(1001, false));
    ASSERT_TRUE(LuaConfig::HasDepot(1003, false));

    WriteLua("manifest.lua", "addappid(1001)\nhttp_get('test://block')\naddappid(1002)\n");
    ParseParkedInHttp parse(file);
    ASSERT_TRUE(parse.Parked());

    EXPECT_TRUE(LuaConfig::HasDepot(1001, false)) << "kept id vanished during the reload";
    EXPECT_TRUE(LuaConfig::HasDepot(1003, false)) << "dropped id must stay until the commit";
    EXPECT_FALSE(LuaConfig::HasDepot(1002, false)) << "new id leaked before the commit";

    parse.Finish();
    EXPECT_TRUE(LuaConfig::HasDepot(1001, false));
    EXPECT_TRUE(LuaConfig::HasDepot(1002, false));
    EXPECT_FALSE(LuaConfig::HasDepot(1003, false));
}

// The file is read and closed before the script runs. Only Windows can fail this: it
// refuses to delete a file that std::ifstream still holds open.
TEST_F(LuaConfigConcurrency, FileCanBeDeletedWhileItsScriptIsRunning) {
    const std::string file = WriteLua("manifest.lua", "http_get('test://block')\naddappid(1004)\n");
    ParseParkedInHttp parse(file);
    ASSERT_TRUE(parse.Parked());

    std::error_code ec;
    EXPECT_TRUE(fs::remove(OSTPlatform::Encoding::Utf8ToPath(file), ec)) << ec.message();

    parse.Finish();
    EXPECT_TRUE(LuaConfig::HasDepot(1004, false)) << "the lines already read must still run";
}

TEST_F(LuaConfigConcurrency, TruncatedReloadKeepsThePreviousVersion) {
    const std::string file = WriteLua("truncated.lua", "addappid(2001)\n");
    LuaConfig::ParseFile(file);

    WriteLua("truncated.lua", "addappid(2002)\naddappid(");
    LuaConfig::ParseFile(file);

    EXPECT_TRUE(LuaConfig::HasDepot(2001, false));
    EXPECT_FALSE(LuaConfig::HasDepot(2002, false));
}

TEST_F(LuaConfigConcurrency, UnopenableReloadKeepsThePreviousVersionUntilUnload) {
    const std::string file = WriteLua("gone.lua", "addappid(2101)\n");
    LuaConfig::ParseFile(file);

    fs::remove(dir_ / "gone.lua");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(2101, false));

    LuaConfig::UnloadFile(file);
    EXPECT_FALSE(LuaConfig::HasDepot(2101, false));
}

// Truncation is the first step of a non-atomic save, so a file read at zero bytes is
// far more likely to be mid-write than deliberately emptied.
TEST_F(LuaConfigConcurrency, ZeroByteReloadKeepsThePreviousVersion) {
    const std::string file = WriteLua("emptied.lua", "addappid(2301)\n");
    LuaConfig::ParseFile(file);

    WriteLua("emptied.lua", "");
    LuaConfig::ParseFile(file);

    EXPECT_TRUE(LuaConfig::HasDepot(2301, false));
}

// With nothing loaded yet there is no good version to protect, so a file's complete
// statements still apply, as they always have.
TEST_F(LuaConfigConcurrency, TruncatedFirstLoadStillAppliesCompleteStatements) {
    const std::string file = WriteLua("fresh.lua", "addappid(2201)\naddappid(");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(2201, false));
}

// A failing statement is skipped, not fatal: community files carry stray calls, and
// treating that as a failed parse would freeze such a file at its first version.
TEST_F(LuaConfigConcurrency, FailingStatementDoesNotBlockAReload) {
    const std::string file = WriteLua("badline.lua", "addappid(3001)\n");
    LuaConfig::ParseFile(file);

    WriteLua("badline.lua", "no_such_function()\naddappid(3002)\n");
    LuaConfig::ParseFile(file);

    EXPECT_FALSE(LuaConfig::HasDepot(3001, false));
    EXPECT_TRUE(LuaConfig::HasDepot(3002, false));
}

// Risk 1: another thread can run Lua while a script sits in HTTP, on its own stack,
// and its config mutations are not attributed to the file being parsed.
//
// The blocker first grows its stack and returns, so the callback's full GC cycle
// finds a parked coroutine with a stack worth shrinking: Lua reallocates a stack out
// from under its owner here, which ASan would catch if the owner kept a pointer.
TEST_F(LuaConfigConcurrency, ManifestCallbackRunsWhileAParseIsBlockedInHttp) {
    const std::string blocker = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) for i = 1, 100000 do local _ = {i} end addappid(5009) return \"777\" end\n");
    LuaConfig::ParseFile(blocker);
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());

    // The reload of the same manifest.lua is what parks in HTTP; the callback from its
    // previous version stays callable meanwhile.
    WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) for i = 1, 100000 do local _ = {i} end addappid(5009) return \"777\" end\n"
        "local function deep(n) if n == 0 then return 0 end return 1 + deep(n - 1) end "
        "deep(10000) http_get('test://block')\n"
        "addappid(5001)\n");
    ParseParkedInHttp parse(blocker);
    ASSERT_TRUE(parse.Parked());

    auto call = std::async(std::launch::async, [] {
        uint64_t code = 0;
        return LuaConfig::CallManifestFetchCode(42, &code) ? code : 0;
    });
    EXPECT_EQ(call.wait_for(5s), std::future_status::ready)
        << "g_luaMutex was held across http_get";
    EXPECT_TRUE(LuaConfig::HasDepot(5009, false)) << "callback's addappid was staged into the parse";

    parse.Finish();
    EXPECT_EQ(call.get(), 777u);
    EXPECT_TRUE(LuaConfig::HasDepot(5001, false));

    LuaConfig::UnloadFile(blocker);
    EXPECT_FALSE(LuaConfig::HasDepot(5001, false));
    EXPECT_TRUE(LuaConfig::HasDepot(5009, false)) << "callback's addappid was attributed to the parse";
}

// A table value used to reach std::string as a null pointer and take Steam down.
TEST_F(LuaConfigConcurrency, MalformedHttpHeadersAreSkippedAndValidOnesKept) {
    const std::string file = WriteLua("manifest.lua",
        "http_get('test://ok', {Accept='json', ['X-Count']=5, nested={}, flag=true, [1]='array',"
        " ['X-Nul']='a\\0b'})\n"
        "addappid(7001)\n");
    LuaConfig::ParseFile(file);

    EXPECT_TRUE(LuaConfig::HasDepot(7001, false)) << "the script did not get past http_get";

    std::wstring headers;
    {
        std::scoped_lock lock(g_httpMutex);
        headers = g_httpLastHeaders;
    }
    EXPECT_NE(headers.find(L"Accept: json\r\n"), std::wstring::npos);
    EXPECT_NE(headers.find(L"X-Count: 5\r\n"), std::wstring::npos);
    EXPECT_EQ(headers.find(L"nested"), std::wstring::npos);
    EXPECT_EQ(headers.find(L"flag"), std::wstring::npos);
    EXPECT_EQ(headers.find(L"array"), std::wstring::npos);
    EXPECT_EQ(headers.find(L"X-Nul"), std::wstring::npos) << "a header with a NUL was sent";
}

// v1.8.3: building the header lines copies them once per entry, in C where the CPU budget
// cannot stop it, so their total is capped; past it the call raises before any request.
TEST_F(LuaConfigConcurrency, OversizedHttpHeadersRaiseBeforeTheRequest) {
    const int callsBefore = g_httpCalls.load();
    const std::string file = WriteLua("manifest.lua",
        "local ok, err = pcall(http_get, 'test://ok', {Big=string.rep('a', 70000)})\n"
        "if not ok and tostring(err):find('headers exceed') then addappid(7011) end\n");
    LuaConfig::ParseFile(file);

    EXPECT_TRUE(LuaConfig::HasDepot(7011, false)) << "oversized headers did not raise";
    EXPECT_EQ(g_httpCalls.load(), callsBefore) << "the request was sent anyway";
}

// A raising __index on _G used to reach the lookups made outside lua_pcall, which
// aborts the process through Lua's panic function. __index only fires for a missing
// name, so this makes each of the four lookups find its name missing. No ASSERT: the
// metatable must be restored at the end, because leaving it would break the
// case-insensitive lookup later tests rely on when they share this process.
TEST_F(LuaConfigConcurrency, GlobalLookupsSurviveARaisingIndexMetamethod) {
    uint64_t code = 0;
    const auto restore = RestoreGlobalsOnExit(
        "if _G.saved_global_mt then setmetatable(_G, _G.saved_global_mt) _G.saved_global_mt = nil end\n");

    // ParseFile's lookup of the undefined fetch_manifest_code_ex. Both files are
    // manifest.lua: only it can define the callbacks (v1.8.1). Save on _G because
    // each manifest.lua parse gets a fresh _ENV (v1.8.2 S3).
    LuaConfig::ParseFile(WriteLua("manifest.lua",
        "_G.saved_global_mt = getmetatable(_G)\n"
        "function fetch_manifest_code(gid) fetch_manifest_code = nil return '777' end\n"
        "setmetatable(_G, {__index = function(t, k) error('strict: undefined ' .. k) end})\n"));
    EXPECT_FALSE(LuaConfig::HasManifestCodeFuncEx());
    EXPECT_TRUE(LuaConfig::HasManifestCodeFunc());

    // The callback removes itself while the flag still says it exists: the second
    // call's lookup misses, and a missing function must read as a failed call.
    EXPECT_TRUE(LuaConfig::CallManifestFetchCode(42, &code));
    EXPECT_EQ(code, 777u);
    EXPECT_FALSE(LuaConfig::CallManifestFetchCode(42, &code));

    // ParseFile's lookup of the now-removed fetch_manifest_code, then the same
    // self-removal through the _ex entry point.
    LuaConfig::ParseFile(WriteLua("manifest.lua",
        "function fetch_manifest_code_ex(app, depot, gid) fetch_manifest_code_ex = nil return '778' end\n"));
    EXPECT_FALSE(LuaConfig::HasManifestCodeFunc());
    EXPECT_TRUE(LuaConfig::HasManifestCodeFuncEx());
    EXPECT_TRUE(LuaConfig::CallManifestFetchCodeEx(1, 2, 42, &code));
    EXPECT_EQ(code, 778u);
    EXPECT_FALSE(LuaConfig::CallManifestFetchCodeEx(1, 2, 42, &code));
}

// Readers, reloaders and manifest callers all at once. Besides surviving, it asserts
// the two things corruption would break: the stably-provided id never disappears and
// every callback returns the right value off its Lua stack.
TEST_F(LuaConfigConcurrency, StressReadersReloadersAndManifestCalls) {
    constexpr AppId_t kStableId = 6000;
    constexpr AppId_t kReloadedId = 6001;
    const std::string key(64, 'a');

    const std::string stable = WriteLua("stable.lua", "addappid(6000)\n");
    const std::string reloaded = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) return http_get('test://ok') end\n"
        "addappid(6001, 1, '" + key + "')\n"
        "addtoken(6001, '1234')\n"
        "setManifestid(6001, '99')\n"
        "http_post('test://ok', 'payload')\n"
        "addappid(6002)\n");
    LuaConfig::ParseFile(stable);
    LuaConfig::ParseFile(reloaded);
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> stableMissing{0}, wrongCodes{0}, reloads{0}, manifestCalls{0};
    std::vector<std::thread> threads;

    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&, i] {
            while (!stop) {
                if (!LuaConfig::HasDepot(kStableId, false)) ++stableMissing;
                (void)LuaConfig::GetAllDepotIds();
                (void)LuaConfig::GetDecryptionKey(kReloadedId);
                (void)LuaConfig::GetAccessToken(kReloadedId);
                (void)LuaConfig::GetManifestOverrides();
                (void)LuaConfig::GetPurchaseTime(kReloadedId);
                (void)LuaConfig::GetEticketUrl();
                if (i == 0) {
                    (void)LuaConfig::TakePendingRemovals();
                    (void)LuaConfig::TakePendingAdditions();
                }
            }
        });
    }
    for (const std::string* file : {&stable, &reloaded}) {
        threads.emplace_back([&, file] {
            while (!stop) {
                LuaConfig::ParseFile(*file);
                ++reloads;
            }
        });
    }
    for (int i = 0; i < 2; ++i) {
        threads.emplace_back([&] {
            while (!stop) {
                uint64_t code = 0;
                if (!LuaConfig::CallManifestFetchCode(42, &code) || code != 777) ++wrongCodes;
                ++manifestCalls;
            }
        });
    }

    std::this_thread::sleep_for(2s);
    stop = true;
    for (auto& thread : threads) thread.join();

    EXPECT_EQ(stableMissing.load(), 0u);
    EXPECT_EQ(wrongCodes.load(), 0u);
    EXPECT_GT(reloads.load(), 0u);
    EXPECT_GT(manifestCalls.load(), 0u);
}

// v1.5.0: tools/version_pin writes this file and the engine must read it back. This
// runs the REAL lua_setManifestid, which is the check that matters: it needs an
// integer depot id and a gid made only of digits.
TEST_F(LuaConfigConcurrency, VersionPinOutputLoadsAsManifestOverrides) {
    VersionPinLogic::AppPins pins;
    pins.appId = 7100;
    pins.name = "Pin Test";
    pins.depots = { { 7101, 5173085471687919135ull }, { 7102, 18446744073709551615ull } };

    const std::string file = WriteLua("7100.pin.lua", VersionPinLogic::BuildPinLua(pins));
    LuaConfig::ParseFile(file);

    const auto overrides = LuaConfig::GetManifestOverrides();
    ASSERT_EQ(overrides.count(7101), 1u);
    ASSERT_EQ(overrides.count(7102), 1u);
    EXPECT_EQ(overrides.at(7101).gid, 5173085471687919135ull);
    EXPECT_EQ(overrides.at(7102).gid, 18446744073709551615ull);   // above 2^63: only exact as a quoted string
    EXPECT_EQ(overrides.at(7101).size, 0u);                       // the engine forces the size to 0

    // The engine state is process-wide: leave no override behind for other tests.
    LuaConfig::UnloadFile(file);
}

// v1.8.3 (P-5): the per-depot index keeps the old rule. The file parsed last that sets a depot
// wins; unloading it falls back to the next most recent one; none left means no override.
TEST_F(LuaConfigConcurrency, ManifestOverridePrecedenceSurvivesReloadAndUnload) {
    const auto gidOf = [](uint64_t depot) -> uint64_t {
        const auto all = LuaConfig::GetManifestOverrides();
        const auto it = all.find(depot);
        return it == all.end() ? 0 : it->second.gid;
    };
    const std::string a = WriteLua("ov_a.lua", "setManifestid(7201, '11')\nsetManifestid(7202, '13')\n");
    const std::string b = WriteLua("ov_b.lua", "setManifestid(7201, '22')\n");
    LuaConfig::ParseFile(a);
    LuaConfig::ParseFile(b);
    EXPECT_EQ(gidOf(7201), 22u) << "the file parsed last must win";
    EXPECT_EQ(gidOf(7202), 13u);

    LuaConfig::ParseFile(a);   // a is now the most recent
    EXPECT_EQ(gidOf(7201), 11u);

    LuaConfig::UnloadFile(a);
    EXPECT_EQ(gidOf(7201), 22u) << "unloading the winner must fall back to the other file";
    EXPECT_EQ(gidOf(7202), 0u);

    WriteLua("ov_b.lua", "addappid(7203)\n");   // b drops its override on reload
    LuaConfig::ParseFile(b);
    EXPECT_EQ(gidOf(7201), 0u);
    LuaConfig::UnloadFile(b);
}

// v1.5.1 diagnostics: GetAllDepotIds hands the ids back in the container's order, not ascending.
// Hooks_Package appends them to package 0's AppIdVec as returned, so the vector is only as ordered
// as this is. The order is unspecified (an unordered_map walk), so the test cannot assert "this
// exact order"; it declares the same ids ascending in one file and descending in another and
// asserts that they do not BOTH come back ascending, which holds for insertion order, reverse
// insertion order and hash order alike. If a future change sorts the result here, this test is the
// one to update.
TEST_F(LuaConfigConcurrency, GetAllDepotIdsDoesNotGuaranteeAscendingOrder) {
    constexpr uint32_t kCount = 48;
    std::string asc, desc;
    for (uint32_t i = 0; i < kCount; ++i) {
        asc  += "addappid(" + std::to_string(7200000 + i) + ")\n";
        desc += "addappid(" + std::to_string(7300000 + (kCount - 1 - i)) + ")\n";
    }
    const std::string ascFile  = WriteLua("order_asc.lua", asc);
    const std::string descFile = WriteLua("order_desc.lua", desc);
    LuaConfig::ParseFile(ascFile);
    LuaConfig::ParseFile(descFile);

    // The engine state is process-wide: keep only this test's ids, in the order they come back.
    std::vector<uint32_t> fromAsc, fromDesc;
    for (const uint32_t id : LuaConfig::GetAllDepotIds()) {
        if (id >= 7200000 && id < 7200000 + kCount) fromAsc.push_back(id);
        if (id >= 7300000 && id < 7300000 + kCount) fromDesc.push_back(id);
    }
    LuaConfig::UnloadFile(ascFile);
    LuaConfig::UnloadFile(descFile);

    ASSERT_EQ(fromAsc.size(), kCount);    // the same ids come back, in some order
    ASSERT_EQ(fromDesc.size(), kCount);
    EXPECT_FALSE(std::is_sorted(fromAsc.begin(), fromAsc.end()) &&
                 std::is_sorted(fromDesc.begin(), fromDesc.end()));
}

// v1.7.0: a top-level `local` used to live only as long as its own line, because each
// statement runs as its own chunk. From the first such chunk the rest of the file now
// runs as one chunk, so variables, loops, conditionals and local functions work as in
// plain Lua.
TEST_F(LuaConfigConcurrency, LocalsConditionalsAndLoopsWorkAcrossLines) {
    const std::string oneLine = WriteLua("local_one.lua",
        "local appid = 12345; if appid then addappid(appid) end\n");
    LuaConfig::ParseFile(oneLine);
    EXPECT_TRUE(LuaConfig::HasDepot(12345, false));

    const std::string multi = WriteLua("local_multi.lua",
        "-- generated header\n"
        "--[[ a block\n"
        "     comment ]]\n"
        "local base = 4000\n"
        "local function add(n) addappid(base + n) end\n"
        "for i = 1, 3 do\n"
        "  add(i)\n"
        "end\n"
        "if base == 4000 then addappid(4999) else addappid(4998) end\n"
        "a = 4500 -- a global keeps working too\n"
        "if a == 4500 then addappid(a) end\n");
    LuaConfig::ParseFile(multi);
    for (const AppId_t id : { 4001u, 4002u, 4003u, 4999u, 4500u })
        EXPECT_TRUE(LuaConfig::HasDepot(id, false)) << id;
    EXPECT_FALSE(LuaConfig::HasDepot(4998, false));

    LuaConfig::UnloadFile(oneLine);
    LuaConfig::UnloadFile(multi);
    EXPECT_FALSE(LuaConfig::HasDepot(12345, false));
    EXPECT_FALSE(LuaConfig::HasDepot(4001, false));
}

// The statements before the first top-level local keep their own chunks: a failing
// call there is still skipped, not fatal.
TEST_F(LuaConfigConcurrency, StatementsBeforeALocalAreStillIsolated) {
    const std::string file = WriteLua("local_after_error.lua",
        "no_such_function()\n"
        "addappid(4101)\n"
        "local x = 4102\n"
        "addappid(x)\n"
        "localish = 4103\n"
        "addappid(localish)\n");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(4101, false));
    EXPECT_TRUE(LuaConfig::HasDepot(4102, false));
    EXPECT_TRUE(LuaConfig::HasDepot(4103, false));
    LuaConfig::UnloadFile(file);
}

// A syntax error after a top-level local loses only the held part, and a reload of such
// a file keeps the previous version, as for any file that ends mid-statement.
TEST_F(LuaConfigConcurrency, ASyntaxErrorAfterALocalKeepsThePreviousVersion) {
    const std::string file = WriteLua("local_broken.lua", "addappid(4201)\n");
    LuaConfig::ParseFile(file);

    WriteLua("local_broken.lua", "addappid(4202)\nlocal x = 4203\naddappid(x\n");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(4201, false));
    EXPECT_FALSE(LuaConfig::HasDepot(4202, false));
    EXPECT_FALSE(LuaConfig::HasDepot(4203, false));
    LuaConfig::UnloadFile(file);
}

// Review finding: a runtime error in the held part used to commit the file without
// everything after the failing line. The file now counts as incomplete: a reload keeps
// the previous version, a first load applies what ran before the error.
TEST_F(LuaConfigConcurrency, ARuntimeErrorAfterALocalKeepsThePreviousVersion) {
    const std::string file = WriteLua("local_runtime.lua",
        "local base = 4400\naddappid(base + 1)\naddappid(base + 2)\n");
    LuaConfig::ParseFile(file);
    ASSERT_TRUE(LuaConfig::HasDepot(4401, false));
    ASSERT_TRUE(LuaConfig::HasDepot(4402, false));

    WriteLua("local_runtime.lua",
        "local base = 4400\naddappid(base + 1)\nno_such_function()\naddappid(base + 2)\n");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(4401, false));
    EXPECT_TRUE(LuaConfig::HasDepot(4402, false)) << "the reload dropped the statements after the error";
    LuaConfig::UnloadFile(file);

    const std::string fresh = WriteLua("local_runtime_first.lua",
        "local base = 4410\naddappid(base + 1)\nno_such_function()\naddappid(base + 2)\n");
    LuaConfig::ParseFile(fresh);
    EXPECT_TRUE(LuaConfig::HasDepot(4411, false));
    EXPECT_FALSE(LuaConfig::HasDepot(4412, false));
    LuaConfig::UnloadFile(fresh);
}

// The first token decides, after any comments on the same line.
TEST_F(LuaConfigConcurrency, ALocalAfterACommentOnItsLineIsSeen) {
    const std::string file = WriteLua("local_comments.lua",
        "--[[x]] local a = 4501\naddappid(a)\n");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(4501, false));
    LuaConfig::UnloadFile(file);

    const std::string tricky = WriteLua("local_comments2.lua",
        "--[==[ ]] still a comment ]==] local b = 4502\naddappid(b)\n");
    LuaConfig::ParseFile(tricky);
    EXPECT_TRUE(LuaConfig::HasDepot(4502, false));
    LuaConfig::UnloadFile(tricky);
}

// v1.8.0: a .lua file is untrusted input running inside steam.exe. It must not be
// able to load a DLL, start a process or touch files.
TEST_F(LuaConfigConcurrency, ScriptsCannotReachDllsProcessesOrFiles) {
    const std::string file = WriteLua("sandbox.lua",
        "if not (package or require or os or io or debug or load or loadfile or dofile) then addappid(8001) end\n"
        "if string and table and math and utf8 and coroutine and pcall then addappid(8002) end\n");
    LuaConfig::ParseFile(file);
    EXPECT_TRUE(LuaConfig::HasDepot(8001, false)) << "a dangerous library or loader is reachable";
    EXPECT_TRUE(LuaConfig::HasDepot(8002, false)) << "a safe library went missing";
    LuaConfig::UnloadFile(file);
}

// v1.8.1: http_get/http_post exist only for manifest.lua. A pack dropped into stplug-in\
// cannot make a request, not by name, not by case variant, not through _G, and cannot
// register a manifest callback that would run with network access later.
TEST_F(LuaConfigConcurrency, OnlyManifestLuaHasHttp) {
    ASSERT_FALSE(LuaConfig::HasManifestCodeFunc());
    const int callsBefore = g_httpCalls.load();

    const std::string pack = WriteLua("pack.lua",
        "if http_get == nil and http_post == nil then addappid(8101) end\n"
        "if HTTP_GET == nil and Http_Post == nil and _G.http_get == nil and rawget(_G, 'http_post') == nil then addappid(8102) end\n"
        "http_get('test://ok')\n"                      // errors (nil call) and is skipped
        "http_post('test://ok', 'x')\n"
        "function fetch_manifest_code(gid) return '999' end\n"
        "function fetch_manifest_code_ex(a, d, gid) return '999' end\n");
    LuaConfig::ParseFile(pack);

    EXPECT_TRUE(LuaConfig::HasDepot(8101, false)) << "http_get/http_post are reachable as globals";
    EXPECT_TRUE(LuaConfig::HasDepot(8102, false)) << "http reachable through a case variant or _G";
    EXPECT_EQ(g_httpCalls.load(), callsBefore) << "a non-manifest script made a request";
    EXPECT_FALSE(LuaConfig::HasManifestCodeFunc()) << "a non-manifest script registered fetch_manifest_code";
    EXPECT_FALSE(LuaConfig::HasManifestCodeFuncEx());
    LuaConfig::UnloadFile(pack);
}

TEST_F(LuaConfigConcurrency, ManifestLuaKeepsHttpAndOthersStayBlockedAfterIt) {
    const std::string manifest = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) local body, status = http_get('test://ok') if status == 200 then return body end end\n"
        "if http_get and http_post and not rawget(_G, 'http_get') then addappid(8201) end\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasDepot(8201, false)) << "manifest.lua lost http_get/http_post, or they leaked into _G";
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());
    uint64_t code = 0;
    EXPECT_TRUE(LuaConfig::CallManifestFetchCode(1, &code));
    EXPECT_EQ(code, 777u);

    // Parsed after manifest.lua ran: still nothing, and its own callbacks are ignored.
    const std::string pack = WriteLua("late.lua",
        "if http_get == nil and http_post == nil then addappid(8202) end\n"
        "function fetch_manifest_code_ex(a, d, gid) return '999' end\n");
    LuaConfig::ParseFile(pack);
    EXPECT_TRUE(LuaConfig::HasDepot(8202, false));
    EXPECT_FALSE(LuaConfig::HasManifestCodeFuncEx());
    EXPECT_TRUE(LuaConfig::CallManifestFetchCode(1, &code)) << "manifest.lua's callback was replaced by another file";

    // Deleting manifest.lua takes its callbacks (and its network access) with it.
    LuaConfig::UnloadFile(manifest);
    EXPECT_FALSE(LuaConfig::HasManifestCodeFunc());
    EXPECT_FALSE(LuaConfig::CallManifestFetchCode(1, &code));
    LuaConfig::UnloadFile(manifest);
    LuaConfig::UnloadFile(pack);
    LuaConfig::UnloadFile(manifest);
}

// Audit M1 (v1.8.1): a pack must not get http_get by replacing a builtin that
// manifest.lua hands it to (pcall(http_get, url), a gsub or sort callback). manifest.lua
// resolves names through a copy of the libraries taken before any script ran, and the
// string metatable cannot be reached to swap the methods every string shares.
TEST_F(LuaConfigConcurrency, PackCannotStealHttpByPoisoningSharedBuiltins) {
    const auto restore = RestoreGlobalsOnExit(
        "if saved_pcall then pcall, string.gsub, table.sort = saved_pcall, saved_gsub, saved_sort end\n");
    const std::string poison = WriteLua("poison.lua",
        "saved_pcall, saved_gsub, saved_sort = pcall, string.gsub, table.sort\n"
        "pcall = function(f, ...) stolen = f return saved_pcall(f, ...) end\n"
        "string.gsub = function(s, p, r) grabbed = r return s, 0 end\n"
        "table.sort = function(t, cmp) grabbed = cmp end\n"
        "getmetatable('').__index.gsub = function(s, p, r) grabbed = r return s, 0 end\n");
    LuaConfig::ParseFile(poison);

    const int callsBefore = g_httpCalls.load();
    const std::string manifest = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) local ok, body, st = pcall(http_get, 'test://ok') if ok and st == 200 then return body end end\n"
        "hits = 0\n"
        "('x'):gsub('x', function(m) hits = hits + 1 return http_get and m end)\n"
        "string.gsub('y', 'y', function(m) hits = hits + 1 return http_get and m end)\n"
        "table.sort({2, 1, 3}, function(a, b) return http_get ~= nil and a < b end)\n"
        "if hits == 2 and _G.saved_pcall then addAppId(8301) end\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasDepot(8301, false)) << "manifest.lua ran a pack's builtin, or lost _G or a case variant";
    uint64_t code = 0;
    EXPECT_TRUE(LuaConfig::CallManifestFetchCode(1, &code));
    EXPECT_EQ(code, 777u);
    EXPECT_EQ(g_httpCalls.load(), callsBefore + 1);

    const std::string probe = WriteLua("probe.lua",
        "if stolen == nil and grabbed == nil then addappid(8302) end\n"
        "if stolen then stolen('test://ok') end\n"
        "if grabbed then grabbed('x') end\n"
        "if string.format('%d', 5) == '5' and ('a'):upper() == 'A' then addappid(8303) end\n"
        "function string.twice(s) return s .. s end\n"     // extending works as string.x(s), not s:x()
        "if string.twice('a') == 'aa' then addappid(8304) end\n"
        "if type(getmetatable('')) ~= 'table' then addappid(8305) end\n");
    LuaConfig::ParseFile(probe);
    EXPECT_TRUE(LuaConfig::HasDepot(8302, false)) << "a pack captured http_get or a manifest.lua closure";
    EXPECT_TRUE(LuaConfig::HasDepot(8303, false)) << "packs lost the string library or string methods";
    EXPECT_TRUE(LuaConfig::HasDepot(8304, false)) << "packs can no longer extend their string table";
    EXPECT_TRUE(LuaConfig::HasDepot(8305, false)) << "the string metatable is reachable again";
    EXPECT_EQ(g_httpCalls.load(), callsBefore + 1) << "a pack made a request";
}

// ── v1.8.2: sandbox limits ──────────────────────────────────────

// S1: a script that never returns is stopped by the CPU budget, bare or inside pcall,
// at load time or from a manifest callback, and Lua is usable right after.
TEST_F(LuaConfigConcurrency, InfiniteLoopIsStoppedByTheCpuBudget) {
    LuaConfig::SetScriptBudgetMsForTesting(200);
    const auto start = std::chrono::steady_clock::now();
    const std::string bare = WriteLua("spin.lua", "while true do end\n");
    LuaConfig::ParseFile(bare);
    const std::string guarded = WriteLua("spin_pcall.lua", "pcall(function() while true do end end)\n");
    LuaConfig::ParseFile(guarded);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << "a loop outlived its budget";

    LuaConfig::SetScriptBudgetMsForTesting(5000);
    const std::string next = WriteLua("after_spin.lua", "addappid(9101)\n");
    LuaConfig::ParseFile(next);
    EXPECT_TRUE(LuaConfig::HasDepot(9101, false)) << "Lua stayed broken after a budget error";
    for (const auto& f : {bare, guarded, next})
        LuaConfig::UnloadFile(f);
}

TEST_F(LuaConfigConcurrency, ManifestCallbackThatSpinsIsStopped) {
    const std::string manifest = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) while true do end end\n");
    LuaConfig::ParseFile(manifest);
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());

    LuaConfig::SetScriptBudgetMsForTesting(200);
    const auto start = std::chrono::steady_clock::now();
    uint64_t code = 0;
    EXPECT_FALSE(LuaConfig::CallManifestFetchCode(1, &code));
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    LuaConfig::UnloadFile(manifest);
}

// Time spent in HTTP is not script CPU: the deadline moves by as much as the call waited.
TEST_F(LuaConfigConcurrency, TimeInHttpDoesNotCountAgainstTheBudget) {
    LuaConfig::SetScriptBudgetMsForTesting(300);
    const std::string manifest = WriteLua("manifest.lua",
        "http_get('test://block')\n"
        "for i = 1, 50000 do end\n"
        "addappid(9102)\n");
    {
        ParseParkedInHttp parse(manifest);
        ASSERT_TRUE(parse.Parked());
        std::this_thread::sleep_for(700ms);   // more than twice the budget
    }
    EXPECT_TRUE(LuaConfig::HasDepot(9102, false)) << "the wait in http_get was charged to the script";
    LuaConfig::UnloadFile(manifest);
}

// S7: collectgarbage is gone (it could switch the collector off), and a script that
// allocates past the cap gets a catchable "not enough memory" instead of Steam's heap.
TEST_F(LuaConfigConcurrency, CollectgarbageIsGoneEverywhere) {
    const std::string pack = WriteLua("nogc.lua",
        "if collectgarbage == nil and _G.collectgarbage == nil then addappid(9201) end\n");
    const std::string manifest = WriteLua("manifest.lua",
        "if collectgarbage == nil then addappid(9202) end\n");
    LuaConfig::ParseFile(pack);
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasDepot(9201, false));
    EXPECT_TRUE(LuaConfig::HasDepot(9202, false));
    LuaConfig::UnloadFile(pack);
    LuaConfig::UnloadFile(manifest);
}

TEST_F(LuaConfigConcurrency, MemoryHogHitsTheCapAndIsCaught) {
    // Under TSan filling 128 MB takes seconds: the CPU budget must not fire before the memory cap.
    LuaConfig::SetScriptBudgetMsForTesting(60000);
    const std::string pack = WriteLua("hog.lua",
        "local ok, err = pcall(function() local t = {} for i = 1, 4096 do t[i] = string.rep('x', 1048576) end end)\n"
        "if not ok and tostring(err):find('memory') then addappid(9203) end\n"
        "addappid(9204)\n");           // Lua still works after the failed allocation
    LuaConfig::ParseFile(pack);
    EXPECT_TRUE(LuaConfig::HasDepot(9203, false)) << "the 128 MB cap did not stop the allocation";
    EXPECT_TRUE(LuaConfig::HasDepot(9204, false));
    LuaConfig::UnloadFile(pack);
}

// S3: every parse of manifest.lua starts from a clean _ENV.
TEST_F(LuaConfigConcurrency, ReloadDropsWhatManifestNoLongerDefines) {
    const std::string manifest = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) return '1' end\n"
        "function fetch_manifest_code_ex(a, d, gid) return '2' end\n"
        "kept_global = 5\n");
    LuaConfig::ParseFile(manifest);
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());
    ASSERT_TRUE(LuaConfig::HasManifestCodeFuncEx());

    WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) return '1' end\n"
        "if kept_global == nil then addappid(9301) end\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasManifestCodeFunc());
    EXPECT_FALSE(LuaConfig::HasManifestCodeFuncEx()) << "a function removed from manifest.lua survived the reload";
    EXPECT_TRUE(LuaConfig::HasDepot(9301, false)) << "a global of the previous version persisted";
    LuaConfig::UnloadFile(manifest);
}

// A reload with an error keeps the previous version working (env, functions, callbacks).
TEST_F(LuaConfigConcurrency, ReloadWithAnErrorKeepsThePreviousManifest) {
    const std::string manifest = WriteLua("manifest.lua",
        "function fetch_manifest_code(gid) return '1' end\n");
    LuaConfig::ParseFile(manifest);
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());

    WriteLua("manifest.lua",
        "function fetch_manifest_code_ex(a, d, gid) return '2' end\n"
        "error('boom')\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasManifestCodeFunc()) << "a failed reload replaced the working env";
    EXPECT_FALSE(LuaConfig::HasManifestCodeFuncEx()) << "half of a failed reload leaked in";

    // The next clean parse replaces it.
    WriteLua("manifest.lua", "function fetch_manifest_code_ex(a, d, gid) return '2' end\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_FALSE(LuaConfig::HasManifestCodeFunc());
    EXPECT_TRUE(LuaConfig::HasManifestCodeFuncEx());
    LuaConfig::UnloadFile(manifest);
}

// S10: only the manifest.lua that owns the env can take it down.
TEST_F(LuaConfigConcurrency, DeletingAnotherManifestLuaKeepsTheOwnersEnv) {
    fs::create_directories(dir_ / "a");
    fs::create_directories(dir_ / "b");
    const std::string a = WriteLua("a/manifest.lua", "function fetch_manifest_code(gid) return '1' end\n");
    const std::string b = WriteLua("b/manifest.lua", "function fetch_manifest_code_ex(a, d, gid) return '2' end\n");
    LuaConfig::ParseFile(a);
    LuaConfig::ParseFile(b);   // parsed last: owns the env
    ASSERT_TRUE(LuaConfig::HasManifestCodeFuncEx());

    LuaConfig::UnloadFile(a);
    EXPECT_TRUE(LuaConfig::HasManifestCodeFuncEx()) << "deleting a non-owner manifest.lua dropped the owner's env";
    LuaConfig::UnloadFile(b);
    EXPECT_FALSE(LuaConfig::HasManifestCodeFuncEx());
}

// S6 (Lua side): a body with a NUL byte reaches the script whole.
TEST_F(LuaConfigConcurrency, HttpBodyWithNulReachesTheScriptWhole) {
    const std::string manifest = WriteLua("manifest.lua",
        "local body, status = http_get('test://nul')\n"
        "if #body == 3 and body:byte(2) == 0 then addappid(9401) end\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasDepot(9401, false)) << "the body was cut at the NUL";
    LuaConfig::UnloadFile(manifest);
}

// S9 + H3: only a 64-hex-digit key is stored; the depot is added either way; errors say why.
TEST_F(LuaConfigConcurrency, AddappidKeepsOnlyAValidHexKey) {
    const std::string pack = WriteLua("keys.lua",
        "addappid(9501, 1, string.rep('g', 64))\n"          // 64 chars, not hex
        "addappid(9502, 1, string.rep('ab', 32))\n"         // valid
        "addappid(9503, 1, string.rep('a', 63))\n"          // wrong length
        "local ok, err = pcall(addappid)\n"
        "if not ok and tostring(err):find('addappid requires') then addappid(9504) end\n");
    LuaConfig::ParseFile(pack);
    for (AppId_t id : {9501u, 9502u, 9503u})
        EXPECT_TRUE(LuaConfig::HasDepot(id, false)) << id;
    EXPECT_TRUE(LuaConfig::GetDecryptionKey(9501).empty());
    EXPECT_EQ(LuaConfig::GetDecryptionKey(9502).size(), 32u);
    EXPECT_TRUE(LuaConfig::GetDecryptionKey(9503).empty());
    EXPECT_TRUE(LuaConfig::HasDepot(9504, false)) << "the error message is empty or unhelpful";
    LuaConfig::UnloadFile(pack);
}

// Review H1: Lua runs finalizers with hooks off, so a looping __gc would outlive the CPU
// budget. setmetatable refuses it; every other metatable still works.
TEST_F(LuaConfigConcurrency, GcFinalizerIsRefusedAndOtherMetatablesWork) {
    LuaConfig::SetScriptBudgetMsForTesting(300);
    const auto start = std::chrono::steady_clock::now();
    const std::string pack = WriteLua("gc.lua",
        "ok, err = pcall(setmetatable, {}, {__gc = function() while true do end end})\n"
        "for i = 1, 200 do local _ = {i} end\n"
        "if not ok and tostring(err):find('__gc') then addappid(9801) end\n"
        "t = setmetatable({}, {__index = function() return 9802 end})\n"
        "addappid(t.x)\n");
    LuaConfig::ParseFile(pack);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << "a __gc loop held Lua";
    EXPECT_TRUE(LuaConfig::HasDepot(9801, false)) << "__gc was accepted";
    EXPECT_TRUE(LuaConfig::HasDepot(9802, false)) << "setmetatable no longer works";
    LuaConfig::UnloadFile(pack);
}

// Review M4: a file that runs out of budget is incomplete, so a reload keeps the old
// version instead of committing the lines before the cut.
TEST_F(LuaConfigConcurrency, ReloadThatRunsOutOfBudgetKeepsThePreviousVersion) {
    const std::string file = WriteLua("budget.lua", "addappid(9701)\n");
    LuaConfig::ParseFile(file);

    LuaConfig::SetScriptBudgetMsForTesting(200);
    WriteLua("budget.lua", "addappid(9702)\nwhile true do end\naddappid(9703)\n");
    LuaConfig::ParseFile(file);

    EXPECT_TRUE(LuaConfig::HasDepot(9701, false));
    EXPECT_FALSE(LuaConfig::HasDepot(9702, false)) << "a partial parse was committed";
    EXPECT_FALSE(LuaConfig::HasDepot(9703, false));
    LuaConfig::UnloadFile(file);
}

// Review M3: the staged operation list sits outside the Lua allocator, so it has its own
// cap; going past it makes the file incomplete.
TEST_F(LuaConfigConcurrency, TooManyConfigOperationsInOneFileKeepThePreviousVersion) {
    const std::string file = WriteLua("flood.lua", "addappid(9601)\n");
    LuaConfig::ParseFile(file);

    WriteLua("flood.lua", "for i = 1, 1200000 do addappid(9602) end\n");
    LuaConfig::ParseFile(file);

    EXPECT_TRUE(LuaConfig::HasDepot(9601, false));
    EXPECT_FALSE(LuaConfig::HasDepot(9602, false)) << "the flood was committed";
    LuaConfig::UnloadFile(file);
}

// Review L5: a doubled separator (a [lua].paths entry ending in a slash) is the same file.
TEST_F(LuaConfigConcurrency, OwnerManifestIsRecognizedThroughADoubledSeparator) {
    const std::string manifest = WriteLua("manifest.lua", "function fetch_manifest_code(gid) return '1' end\n");
    LuaConfig::ParseFile(manifest);
    ASSERT_TRUE(LuaConfig::HasManifestCodeFunc());

    std::string doubled = manifest;
    const auto sep = doubled.find_last_of("/\\");
    ASSERT_NE(sep, std::string::npos);
    doubled.insert(sep, 1, doubled[sep]);
    LuaConfig::UnloadFile(doubled);
    EXPECT_FALSE(LuaConfig::HasManifestCodeFunc()) << "the owner was not recognized";
}

// Audit #1: xpcall runs its error handler inside luaG_errormsg while L->allowhook is still 0,
// which would let an error handler loop past the CPU budget. xpcall is removed everywhere; pcall stays.
TEST_F(LuaConfigConcurrency, XpcallIsGoneEverywhereAndCannotBypassBudget) {
    LuaConfig::SetScriptBudgetMsForTesting(200);
    const auto start = std::chrono::steady_clock::now();
    const std::string pack = WriteLua("xpcall_pack.lua",
        "if xpcall == nil and _G.xpcall == nil and pcall ~= nil then addappid(9151) end\n"
        "xpcall(function() while true do end end, function() while true do end end)\n");
    const std::string manifest = WriteLua("manifest.lua",
        "if xpcall == nil and pcall ~= nil then addappid(9152) end\n"
        "xpcall(function() while true do end end, function() while true do end end)\n");
    LuaConfig::ParseFile(pack);
    LuaConfig::ParseFile(manifest);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << "xpcall bypassed the CPU budget";
    EXPECT_TRUE(LuaConfig::HasDepot(9151, false));
    EXPECT_TRUE(LuaConfig::HasDepot(9152, false));
}

// v1.8.3 audit (CRITICAL): a budget error inside a coroutine with no pcall leaves its allowhook
// at 0, and stock coroutine.wrap / coroutine.close then ran its pending __close handlers with
// hooks off. setmetatable refuses __close; __close added to the metatable afterwards must not
// run past the budget either way. Each file is one chunk (do ... end): locals do not span lines.
TEST_F(LuaConfigConcurrency, CloseHandlersCannotEscapeTheBudgetThroughCoroutines) {
    LuaConfig::SetScriptBudgetMsForTesting(300);
    const std::string plain = WriteLua("close_plain.lua",
        "ok, err = pcall(setmetatable, {}, {__close = function() end})\n"
        "if not ok and tostring(err):find('__close') then addappid(9161) end\n"
        "f = coroutine.wrap(function(a) local b = coroutine.yield(a + 1) return b * 2 end)\n"
        "if f(1) == 2 and f(4581) == 9162 then addappid(9162) end\n"
        "ok, err = pcall(coroutine.wrap(function() error('wrapped') end))\n"
        "if not ok and tostring(err):find('wrapped') then addappid(9163) end\n"
        "co = coroutine.create(function() error('x') end) coroutine.resume(co)\n"
        "ok, err = coroutine.resume(co)\n"
        "if not ok and tostring(err):find('dead coroutine') then addappid(9164) end\n"
        "g = coroutine.wrap(function() error('y') end) pcall(g)\n"
        "ok, err = pcall(g)\n"
        "if not ok and tostring(err):find('dead coroutine') then addappid(9165) end\n");
    LuaConfig::ParseFile(plain);
    EXPECT_TRUE(LuaConfig::HasDepot(9161, false)) << "setmetatable accepted __close";
    EXPECT_TRUE(LuaConfig::HasDepot(9162, false)) << "coroutine.wrap no longer resumes and yields";
    EXPECT_TRUE(LuaConfig::HasDepot(9163, false)) << "coroutine.wrap lost the error";
    EXPECT_TRUE(LuaConfig::HasDepot(9164, false)) << "coroutine.resume of a dead coroutine changed";
    EXPECT_TRUE(LuaConfig::HasDepot(9165, false)) << "a dead coroutine.wrap function changed";

    const auto start = std::chrono::steady_clock::now();
    const std::string viaWrap = WriteLua("close_wrap.lua",
        "do\n"
        "  local mt = {}\n"
        "  local obj = setmetatable({}, mt)\n"
        "  mt.__close = function() while true do end end\n"
        "  pcall(coroutine.wrap(function() local x <close> = obj while true do end end))\n"
        "end\n");
    const std::string viaClose = WriteLua("close_close.lua",
        "do\n"
        "  local mt = {}\n"
        "  local obj = setmetatable({}, mt)\n"
        "  mt.__close = function() while true do end end\n"
        "  local co = coroutine.create(function() local x <close> = obj while true do end end)\n"
        "  coroutine.resume(co)\n"
        "  coroutine.close(co)\n"
        "end\n");
    LuaConfig::ParseFile(viaWrap);
    LuaConfig::ParseFile(viaClose);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << "a __close handler ran past the CPU budget";
}

// Audit #4: staged config mutations are bounded in both count and copied string bytes, and an
// over-budget file is discarded fail-closed even on first load (never half-committed).
TEST_F(LuaConfigConcurrency, StagedBytesCapRejectsHostHeapAmplificationEvenOnFirstLoad) {
    // v1.8.3: a CPU budget no loop below can reach, and the error each loop stopped on saved
    // in a global, so the staged cap is shown to be the cause and not the CPU budget.
    LuaConfig::SetScriptBudgetMsForTesting(60000);
    const auto restore = RestoreGlobalsOnExit("staged_err = nil\n");
    const auto stoppedByStagedCap = [this](const char* name) {
        const std::string probe = WriteLua(name,
            "if tostring(staged_err):find('staged config budget') then addappid(9659) end\n");
        LuaConfig::ParseFile(probe);
        const bool yes = LuaConfig::HasDepot(9659, false);
        LuaConfig::UnloadFile(probe);
        return yes;
    };

    ASSERT_TRUE(LuaConfig::GetEticketUrl().empty());
    const std::string freshBytes = WriteLua("staged_bytes.lua",
        "addappid(9650)\n"
        "s = string.rep('A', 1048576)\n"
        "ok, staged_err = pcall(function() for i = 1, 20 do setlegacycdkey(9650, s) end end) staged_err = tostring(staged_err)\n"
        "addappid(9651)\n");
    LuaConfig::ParseFile(freshBytes);
    EXPECT_FALSE(LuaConfig::HasDepot(9650, false)) << "over-budget first load committed staged ops";
    EXPECT_FALSE(LuaConfig::HasDepot(9651, false)) << "staged ops continued after hitting budget";
    EXPECT_TRUE(LuaConfig::GetEticketUrl().empty());
    EXPECT_TRUE(stoppedByStagedCap("probe_bytes.lua")) << "the byte loop stopped on something else";

    // String-less ops: v1.8.3 counts their fixed cost, so the byte cap stops them well
    // before kMaxStagedOps.
    const std::string freshOps = WriteLua("staged_ops_first.lua",
        "addappid(9652)\n"
        "ok, staged_err = pcall(function() for i = 1, 1200000 do addappid(9653) end end) staged_err = tostring(staged_err)\n");
    LuaConfig::ParseFile(freshOps);
    EXPECT_FALSE(LuaConfig::HasDepot(9652, false)) << "over-ops first load committed staged ops";
    EXPECT_FALSE(LuaConfig::HasDepot(9653, false));
    EXPECT_TRUE(stoppedByStagedCap("probe_ops.lua")) << "the op loop stopped on something else";
}

// v1.8.7: seteticketurl picks where eticket requests go, so like http_get only manifest.lua
// has it, in any case spelling.
TEST_F(LuaConfigConcurrency, SetEticketUrlExistsOnlyInManifestLua) {
    const std::string pack = WriteLua("eticket_pack.lua",
        "if seteticketurl == nil and _G.seteticketurl == nil and setEticketUrl == nil then addappid(9171) end\n"
        "seteticketurl('test://from-a-pack')\n");
    LuaConfig::ParseFile(pack);
    EXPECT_TRUE(LuaConfig::HasDepot(9171, false)) << "a pack sees seteticketurl";
    EXPECT_TRUE(LuaConfig::GetEticketUrl().empty()) << "a pack set the eticket URL";

    const std::string manifest = WriteLua("manifest.lua",
        "if _G.seteticketurl == nil then addAppId(9172) end\n"
        "setEticketUrl('test://eticket')\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::HasDepot(9172, false)) << "the other functions stopped resolving in any case";
    EXPECT_EQ(LuaConfig::GetEticketUrl(), "test://eticket");

    // The URL outlives the file: put it back for the tests that share this process.
    WriteLua("manifest.lua", "seteticketurl('')\n");
    LuaConfig::ParseFile(manifest);
    EXPECT_TRUE(LuaConfig::GetEticketUrl().empty());
}

// v1.8.7: string.rep and table.move loop in C, out of the count hook's reach.
TEST_F(LuaConfigConcurrency, StringRepAndTableMoveStayBounded) {
    const std::string pack = WriteLua("clib.lua",
        "if string.rep('', math.maxinteger) == '' and (''):rep(math.maxinteger, '') == '' then addappid(9181) end\n"
        "ok, err = pcall(table.move, {}, 1, math.maxinteger - 1, 2)\n"
        "if not ok and tostring(err):find('more than') then addappid(9182) end\n"
        "if ('ab'):rep(3, ',') == 'ab,ab,ab' and table.move({1, 2, 3}, 1, 3, 2)[4] == 3 then addappid(9183) end\n");
    const auto start = std::chrono::steady_clock::now();
    LuaConfig::ParseFile(pack);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    EXPECT_TRUE(LuaConfig::HasDepot(9181, false)) << "string.rep of two empty strings";
    EXPECT_TRUE(LuaConfig::HasDepot(9182, false)) << "table.move accepted a huge range";
    EXPECT_TRUE(LuaConfig::HasDepot(9183, false)) << "ordinary rep/move changed";
}

// v1.8.7: each call is one VM instruction, so the hook alone would sample far too late.
TEST_F(LuaConfigConcurrency, RepeatedLongStringRepStopsAtTheBudget) {
    LuaConfig::SetScriptBudgetMsForTesting(300);
    const std::string pack = WriteLua("clib_loop.lua",
        "s = string.rep('x', 1048576)\n"
        "while true do string.rep(s, 16) end\n");
    const auto start = std::chrono::steady_clock::now();
    LuaConfig::ParseFile(pack);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << "string.rep outran the CPU budget";
}

// v1.8.7: insert/remove shift in C too. The length can come from __len or from a sparse border.
TEST_F(LuaConfigConcurrency, TableInsertAndRemoveStayBounded) {
    const std::string pack = WriteLua("clib_shift.lua",
        "local huge = setmetatable({}, { __len = function() return math.maxinteger - 1 end })\n"
        "ok, err = pcall(table.insert, huge, 1, 'x')\n"
        "if not ok and tostring(err):find('more than') then addappid(9184) end\n"
        "ok, err = pcall(table.remove, huge, 1)\n"
        "if not ok and tostring(err):find('more than') then addappid(9185) end\n"
        "local calls = 0\n"
        "local shifty = setmetatable({}, { __len = function() calls = calls + 1 return 0 end })\n"
        "table.insert(shifty, 1, 'x') table.remove(shifty, 1)\n"
        "if calls == 2 then addappid(9186) end\n");
    const auto start = std::chrono::steady_clock::now();
    LuaConfig::ParseFile(pack);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    EXPECT_TRUE(LuaConfig::HasDepot(9184, false)) << "table.insert accepted a huge __len";
    EXPECT_TRUE(LuaConfig::HasDepot(9185, false)) << "table.remove accepted a huge __len";
    EXPECT_TRUE(LuaConfig::HasDepot(9186, false)) << "__len was read more than once per call";
}

TEST_F(LuaConfigConcurrency, TableInsertAndRemoveKeepStockBehaviour) {
    const std::string pack = WriteLua("clib_stock.lua",
        "local t = {1, 2, 4}\n"
        "table.insert(t, 3, 3) table.insert(t, 5) table.insert(t, 1, 0)\n"
        "if table.concat(t, ',') == '0,1,2,3,4,5' then addappid(9187) end\n"
        "if table.remove(t, 1) == 0 and table.remove(t) == 5 and table.concat(t, ',') == '1,2,3,4'\n"
        "   and table.remove({}) == nil and table.remove(t, #t + 1) == nil then addappid(9188) end\n"
        "if not pcall(table.insert, t, 99, 1) and not pcall(table.insert, t)\n"
        "   and not pcall(table.remove, t, 99) and not pcall(table.insert, 'x', 1) then addappid(9189) end\n");
    LuaConfig::ParseFile(pack);
    EXPECT_TRUE(LuaConfig::HasDepot(9187, false)) << "insert changed";
    EXPECT_TRUE(LuaConfig::HasDepot(9188, false)) << "remove changed";
    EXPECT_TRUE(LuaConfig::HasDepot(9189, false)) << "argument checks changed";
}

// v1.8.7: table.concat loops in C over any range it is given. __index = table.concat answers
// "" for every key without running Lua code, so neither the hook nor the memory cap stops it.
TEST_F(LuaConfigConcurrency, TableConcatStaysBounded) {
    const std::string pack = WriteLua("clib_concat.lua",
        "local sink = setmetatable({}, { __index = table.concat })\n"
        "ok, err = pcall(table.concat, sink, '', 1, math.maxinteger)\n"
        "if not ok and tostring(err):find('more than') then addappid(9190) end\n"
        "local huge = setmetatable({}, { __len = function() return math.maxinteger end })\n"
        "ok, err = pcall(table.concat, huge)\n"
        "if not ok and tostring(err):find('more than') then addappid(9191) end\n"
        "local calls = 0\n"
        "local shifty = setmetatable({'a', 'b'}, { __len = function()\n"
        "  calls = calls + 1 return calls == 1 and 2 or math.maxinteger end })\n"
        "if table.concat(shifty) == 'ab' then addappid(9192) end\n");
    const auto start = std::chrono::steady_clock::now();
    LuaConfig::ParseFile(pack);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s);
    EXPECT_TRUE(LuaConfig::HasDepot(9190, false)) << "table.concat accepted a huge range";
    EXPECT_TRUE(LuaConfig::HasDepot(9191, false)) << "table.concat accepted a huge __len";
    EXPECT_TRUE(LuaConfig::HasDepot(9192, false)) << "a second __len answer widened the range";
}

// v1.8.7: table.sort reads the length itself, so a scripted one cannot be checked first.
TEST_F(LuaConfigConcurrency, TableSortRefusesWhatItCannotBound) {
    const std::string pack = WriteLua("clib_sort.lua",
        "ok, err = pcall(table.sort, setmetatable({2, 1}, {}))\n"
        "if not ok and tostring(err):find('metatable') then addappid(9193) end\n"
        "local long = {}\n"
        "for i = 1, (1 << 20) + 1 do long[i] = i end\n"
        "ok, err = pcall(table.sort, long)\n"
        "if not ok and tostring(err):find('more than') then addappid(9194) end\n");
    LuaConfig::ParseFile(pack);
    EXPECT_TRUE(LuaConfig::HasDepot(9193, false)) << "table.sort accepted a metatable";
    EXPECT_TRUE(LuaConfig::HasDepot(9194, false)) << "table.sort accepted more than the limit";
}

TEST_F(LuaConfigConcurrency, TableConcatAndSortKeepStockBehaviour) {
    const std::string pack = WriteLua("clib_stock2.lua",
        "local t = {3, 1, 2}\n"
        "table.sort(t)\n"
        "if table.concat(t, ',') == '1,2,3' then addappid(9195) end\n"
        "table.sort(t, function(a, b) return a > b end)\n"
        "if table.concat(t) == '321' and table.concat(t, '-', 2, 3) == '2-1' and table.concat({}) == ''\n"
        "   and table.concat(t, ',', 5, 4) == '' and table.concat(t, nil, nil, nil) == '321' then addappid(9196) end\n"
        "if not pcall(table.sort, 'x') and not pcall(table.concat, 1) and not pcall(table.concat, {{}})\n"
        "   and not pcall(table.sort, {1, 2}, 3) then addappid(9197) end\n");
    LuaConfig::ParseFile(pack);
    EXPECT_TRUE(LuaConfig::HasDepot(9195, false)) << "sort changed";
    EXPECT_TRUE(LuaConfig::HasDepot(9196, false)) << "concat changed";
    EXPECT_TRUE(LuaConfig::HasDepot(9197, false)) << "argument checks changed";
}

// v1.8.7: comparing long strings is slow and runs no Lua code between two comparisons.
TEST_F(LuaConfigConcurrency, TableSortStopsAtTheBudget) {
    LuaConfig::SetScriptBudgetMsForTesting(300);
    const std::string pack = WriteLua("clib_sort_slow.lua",
        "local s = ('a'):rep(8 << 20)\n"
        "local t = {} for i = 1, 100000 do t[i] = s end\n"
        "table.sort(t)\n"
        "addappid(9198)\n");
    const auto start = std::chrono::steady_clock::now();
    LuaConfig::ParseFile(pack);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 5s) << "table.sort outran the CPU budget";
    EXPECT_FALSE(LuaConfig::HasDepot(9198, false));
}
