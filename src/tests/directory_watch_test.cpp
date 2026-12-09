// DirectoryWatch against the real ReadDirectoryChangesW. A tiny buffer makes the
// "burst larger than the buffer" case deterministic.
#include "OSTPlatform/include/DirectoryWatch.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <span>
#include <string>

namespace fs = std::filesystem;
using namespace OSTPlatform::DirectoryWatch;

namespace {
    class DirectoryWatchTest : public ::testing::Test {
    protected:
        void SetUp() override {
            dir_ = fs::temp_directory_path() / "amethyst_dirwatch_test";
            fs::remove_all(dir_);
            fs::create_directories(dir_);
        }
        void TearDown() override {
            std::error_code ec;
            fs::remove_all(dir_, ec);
        }
        void CreateFiles(int count) {
            for (int i = 0; i < count; ++i)
                std::ofstream(dir_ / ("burst_file_number_" + std::to_string(i) + ".lua")) << "x";
        }
        fs::path dir_;
    };

    // Drains until quiet; reports whether any drain saw an overflow.
    bool DrainUntilQuiet(Watch& watch, size_t* changeCount) {
        Watch* ptrs[] = {&watch};
        bool overflowed = false;
        while (WaitAny(ptrs, 1000).status == WaitStatus::Signaled) {
            *changeCount += watch.Drain().size();
            if (watch.TakeOverflow()) overflowed = true;
            if (!watch.IssueRead()) break;
        }
        return overflowed;
    }
}

TEST_F(DirectoryWatchTest, ABurstLargerThanTheBufferIsReportedAsOverflow) {
    Watch watch;
    ASSERT_TRUE(watch.Open(dir_.string(), 96));
    ASSERT_TRUE(watch.IssueRead());
    CreateFiles(200);

    size_t changes = 0;
    EXPECT_TRUE(DrainUntilQuiet(watch, &changes)) << "the lost notifications went unnoticed";
    EXPECT_FALSE(watch.TakeOverflow()) << "the flag is read once";
}

TEST_F(DirectoryWatchTest, ABurstThatFitsIsNotAnOverflow) {
    Watch watch;
    ASSERT_TRUE(watch.Open(dir_.string(), 65536));
    ASSERT_TRUE(watch.IssueRead());
    CreateFiles(20);

    size_t changes = 0;
    EXPECT_FALSE(DrainUntilQuiet(watch, &changes));
    EXPECT_GE(changes, 20u);
}

TEST_F(DirectoryWatchTest, CancellingIsNotAnOverflow) {
    Watch watch;
    ASSERT_TRUE(watch.Open(dir_.string(), 65536));
    ASSERT_TRUE(watch.IssueRead());
    watch.Cancel();
    EXPECT_FALSE(watch.TakeOverflow());
}
