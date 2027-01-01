// DepotKeyPathLogic: the depot id behind a ConfigStore "DecryptionKey" name.
#include "Hook/DepotKeyPathLogic.h"

#include <gtest/gtest.h>

using DepotKeyPathLogic::DepotIdFromKeyName;

TEST(DepotKeyPathLogic, ReadsTheSegmentBeforeDecryptionKey) {
    EXPECT_EQ(DepotIdFromKeyName(R"(Software\Valve\Steam\depots\228988\DecryptionKey)"), 228988u);
    EXPECT_EQ(DepotIdFromKeyName(R"(depots\4294967295\DecryptionKey)"), 4294967295u);
}

// std::stoul threw on these, inside a Steam hook.
TEST(DepotKeyPathLogic, RejectsEveryOtherShapeWithoutThrowing) {
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\abc\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\4294967296\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\99999999999999999999\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\123abc\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\-1\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(123\DecryptionKey)"));
    EXPECT_FALSE(DepotIdFromKeyName(R"(depots\123\Other)"));
    EXPECT_FALSE(DepotIdFromKeyName(""));
}
