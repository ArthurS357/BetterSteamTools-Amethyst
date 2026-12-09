// H1 (v1.8.2): self-update is gone, Config no longer reads [update]. A config written for
// an older build still has the table; it must stay valid and must not disturb its neighbours.
// Config.cpp itself cannot be linked here (it needs dllmain and spdlog), but it has no
// unknown-key check: it reads the keys it knows and walks past the rest.
#include <gtest/gtest.h>

#include <toml++/toml.hpp>

#include <fstream>
#include <iterator>
#include <string>

TEST(LegacyUpdateTable, AnOldConfigStillParsesAndItsOtherTablesAreRead) {
    const toml::table root = toml::parse(
        "[stats]\nenable_api = true\n"
        "[update]\nenabled = true\n"
        "[log]\nlevel = \"info\"\n");
    EXPECT_EQ(root["stats"]["enable_api"].value<bool>(), true);
    EXPECT_EQ(root["log"]["level"].value<std::string>(), "info");
}

TEST(LegacyUpdateTable, TheShippedExampleConfigParses) {
    std::ifstream in(std::string(AMETHYST_SRC_DIR) + "/../amethysttool.example.toml", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_NO_THROW({ const toml::table root = toml::parse(text); (void)root; });
}

// The removed code must stay removed: nothing in the build mentions the updater.
TEST(LegacyUpdateTable, NoUpdaterSourceIsLeftInTheBuild) {
    std::ifstream in(std::string(AMETHYST_SRC_DIR) + "/CMakeLists.txt", std::ios::binary);
    ASSERT_TRUE(in.is_open());
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_EQ(text.find("AppUpdater"), std::string::npos);
    EXPECT_EQ(text.find("Mirror.cpp"), std::string::npos);
}
