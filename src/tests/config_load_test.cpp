// Config::Load end to end: the four keys the GUI edits, the TOML shapes the file has to
// survive, and what a parse error does. Links the real Config.cpp; ManifestClient and the
// User-Agent setter are faked here.
//
// One TEST on purpose: "has a config ever loaded" is process-wide state, so the first
// load below is only a first load while nothing else in this binary calls Config::Load.

#include "OSTPlatform/include/Encoding.h"
#include "OSTPlatform/include/Http.h"
#include "Utils/Config/Config.h"
#include "Utils/SteamMetadata/ManifestClient.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace {
    bool g_failover = true;
}

namespace ManifestClient {
    bool SetProvider(std::string_view) { return true; }
    const char* ActiveProviderName() { return "fake"; }
    bool SetUrlTemplateOverride(std::string_view) { return true; }
    void SetFailoverEnabled(bool enabled) { g_failover = enabled; }
}

namespace OSTPlatform::Http {
    void SetUserAgent(const wchar_t*) {}
}

TEST(ConfigLoad, FourKeysTomlShapesAndParseErrorFallback) {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() /
        ("amethyst_config_load_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const fs::path file = dir / "amethysttool.toml";
    const auto load = [&](std::string_view toml) {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << toml;
        return Config::Load(OSTPlatform::Encoding::PathToUtf8(file));
    };

    // Whatever sends data or writes outside the tool stays off until the file asks for it.
    const auto expectPrivacyDefaults = [](const char* when) {
        SCOPED_TRACE(when);
        EXPECT_FALSE(Config::GetStatsEnableApi());
        EXPECT_FALSE(Config::GetDonateSettings().enabled);
        EXPECT_TRUE(Config::GetCacheSettings().url.empty());
        EXPECT_FALSE(Config::GetCompatDenuvoAliases());
        EXPECT_FALSE(Config::GetShadowRecord());
    };
    expectPrivacyDefaults("before any load");

    // First load of the process, broken file: the user's opt-outs cannot be read, so the
    // permissive keys start off and the log stays quiet.
    EXPECT_TRUE(load("[shadow]\nauto_migrate = true\n[log]\nlevel = \"trace\"\n[lua]\npaths = [\"a\"\n").applied);
    EXPECT_FALSE(Config::GetCompatDenuvoAliases());
    EXPECT_FALSE(Config::GetShadowRecord());
    EXPECT_FALSE(Config::GetShadowAutoMigrate());
    EXPECT_FALSE(Config::GetRemoteRevalidate());
    EXPECT_FALSE(g_failover);
    EXPECT_EQ(Config::GetLogLevel(), Config::LogLevel::Info);

    // No file at all is not an error: the normal defaults.
    EXPECT_TRUE(Config::Load(OSTPlatform::Encoding::PathToUtf8(dir / "absent.toml")).applied);
    EXPECT_TRUE(Config::GetShadowAutoMigrate());
    EXPECT_TRUE(Config::GetRemoteRevalidate());
    EXPECT_TRUE(g_failover);
    EXPECT_EQ(Config::GetLogLevel(), Config::LogLevel::Debug);
    expectPrivacyDefaults("no file");
    EXPECT_TRUE(load("").applied);
    expectPrivacyDefaults("an empty file");

    const std::string_view edited =
        "[compatibility]\ndenuvo_aliases = true\n"
        "[shadow]\nrecord = true\nauto_migrate = false\n"
        "[log]\nlevel = \"info\"\n";
    const auto expectEdited = [](const char* after) {
        SCOPED_TRACE(after);
        EXPECT_TRUE(Config::GetCompatDenuvoAliases());
        EXPECT_TRUE(Config::GetShadowRecord());
        EXPECT_FALSE(Config::GetShadowAutoMigrate());
        EXPECT_EQ(Config::GetLogLevel(), Config::LogLevel::Info);
    };
    EXPECT_TRUE(load(edited).applied);
    expectEdited("a valid file");

    // A reload that does not parse keeps the previous values.
    EXPECT_FALSE(load("[lua]\npaths = [\"a\"\n[log]\nlevel = \"trace\"\n").applied);
    expectEdited("an array without ']'");
    EXPECT_FALSE(load("[shadow]\nrecord = false\n[shadow]\nauto_migrate = true\n").applied);
    expectEdited("a duplicate table");
    EXPECT_FALSE(load("[lua]\npaths = [\"a\" # ]\n").applied);
    expectEdited("the only ']' inside a comment");

    // A ']' in a comment does not close the array early.
    EXPECT_TRUE(load("[lua]\npaths = [\n  \"a\", # old: ] \n  \"b\",\n]\n").applied);
    ASSERT_EQ(Config::GetLuaPaths().size(), 2u);
    EXPECT_EQ(Config::GetLuaPaths()[1], "b");
    // Keys that are no longer in the file go back to their defaults.
    EXPECT_FALSE(Config::GetCompatDenuvoAliases());
    EXPECT_TRUE(Config::GetShadowAutoMigrate());
    EXPECT_EQ(Config::GetLogLevel(), Config::LogLevel::Debug);

    fs::remove_all(dir);
}
