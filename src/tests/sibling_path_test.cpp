// Unit tests for ProxyCommon::SiblingPath -- the absolute-path builder the
// loader proxies use to load AmethystTool.dll (R6: no bare-name LoadLibrary).

#include "ProxyCommon/SiblingPath.h"

#include <gtest/gtest.h>

using ProxyCommon::SiblingPath;

namespace {

    TEST(SiblingPathTest, ReplacesFileNameKeepingDirectory) {
        EXPECT_EQ(SiblingPath(L"D:\\steam\\dwmapi.dll", L"AmethystTool.dll"),
                  L"D:\\steam\\AmethystTool.dll");
    }

    TEST(SiblingPathTest, KeepsNonAsciiAndLongPrefixedDirectories) {
        EXPECT_EQ(SiblingPath(L"C:\\Jogos\\St\u00e9am \u65e5\u672c\\xinput1_4.dll", L"AmethystTool.dll"),
                  L"C:\\Jogos\\St\u00e9am \u65e5\u672c\\AmethystTool.dll");
        EXPECT_EQ(SiblingPath(L"\\\\?\\D:\\steam\\dwmapi.dll", L"AmethystTool.dll"),
                  L"\\\\?\\D:\\steam\\AmethystTool.dll");
    }

    TEST(SiblingPathTest, AcceptsForwardSlash) {
        EXPECT_EQ(SiblingPath(L"D:/steam/dwmapi.dll", L"AmethystTool.dll"),
                  L"D:/steam/AmethystTool.dll");
    }

    // No directory means no safe absolute path: empty, never the bare name.
    TEST(SiblingPathTest, EmptyWithoutDirectoryOrFileName) {
        EXPECT_TRUE(SiblingPath(L"dwmapi.dll", L"AmethystTool.dll").empty());
        EXPECT_TRUE(SiblingPath(L"", L"AmethystTool.dll").empty());
        EXPECT_TRUE(SiblingPath(L"D:\\steam\\dwmapi.dll", L"").empty());
    }

} // namespace
