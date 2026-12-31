#include "Hook/IndexRebuildLogic.h"
#include "Utils/SteamMetadata/PatternMigrateCliLogic.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

using IndexRebuildLogic::AppInfoUpdateMsg;

namespace {

    using Bytes = std::vector<std::uint8_t>;

    // Handler of steamclient64 669fa08e, rebuilt from the signature it matched: the three
    // cmp offsets are placeholders, the flag word at +0x22A0 is the one in the RE notes.
    const Bytes kOldHandler{
        0x83, 0x7A, 0x04, 0x00, 0x77, 0x29, 0x83, 0x7A, 0x08, 0x00, 0x77, 0x23,
        0x80, 0xB9, 0x45, 0x22, 0x00, 0x00, 0x00, 0x75, 0x12,
        0x80, 0xB9, 0x46, 0x22, 0x00, 0x00, 0x00, 0x75, 0x09,
        0x83, 0xB9, 0xE0, 0x24, 0x00, 0x00, 0x00, 0x74, 0x11,
        0xC6, 0x81, 0xA0, 0x22, 0x00, 0x00, 0x01, 0xC3,
        0x66, 0xC7, 0x81, 0xA0, 0x22, 0x00, 0x00, 0x01, 0x01, 0xC3};

    // Handler of steamclient64 11.36.18.21, RVA 0xAD6260, byte for byte.
    const Bytes kNewHandler{
        0x83, 0x7A, 0x04, 0x00, 0x77, 0x29, 0x83, 0x7A, 0x08, 0x00, 0x77, 0x23,
        0x80, 0xB9, 0x9D, 0x23, 0x00, 0x00, 0x00, 0x75, 0x21,
        0x80, 0xB9, 0x9E, 0x23, 0x00, 0x00, 0x00, 0x75, 0x18,
        0x83, 0xB9, 0x38, 0x26, 0x00, 0x00, 0x00, 0x74, 0x16,
        0xC6, 0x81, 0xF8, 0x23, 0x00, 0x00, 0x01, 0xC3,
        0xC6, 0x81, 0x08, 0x24, 0x00, 0x00, 0x01,
        0xC6, 0x81, 0xF8, 0x23, 0x00, 0x00, 0x01, 0xC3};

    constexpr std::size_t kSigLength = 47;

    // Positions where the production signature matches, wildcards included.
    std::size_t CountSigMatches(const Bytes& code) {
        Bytes bytes, mask;
        if (!PatternMigrateCliLogic::detail::ParseSig(IndexRebuildLogic::kOnAppInfoUpdatedSig, bytes, mask)) {
            ADD_FAILURE() << "signature does not parse";
            return 0;
        }
        EXPECT_EQ(bytes.size(), kSigLength);
        std::size_t hits = 0;
        for (std::size_t i = 0; i + bytes.size() <= code.size(); ++i) {
            std::size_t j = 0;
            while (j < bytes.size() && (code[i + j] & mask[j]) == bytes[j]) ++j;
            if (j == bytes.size()) ++hits;
        }
        return hits;
    }

} // namespace

TEST(IndexRebuildLogic, SignatureMatchesTheOldHandler) {
    EXPECT_EQ(CountSigMatches(kOldHandler), 1u);
}

TEST(IndexRebuildLogic, SignatureMatchesThe11_36_18_21Handler) {
    EXPECT_EQ(CountSigMatches(kNewHandler), 1u);
}

TEST(IndexRebuildLogic, SignatureDoesNotMatchATruncatedHandler) {
    const Bytes cut(kNewHandler.begin(), kNewHandler.begin() + kSigLength - 1);
    EXPECT_EQ(CountSigMatches(cut), 0u);
    EXPECT_EQ(CountSigMatches({}), 0u);
}

TEST(IndexRebuildLogic, SignatureDoesNotMatchANearVariation) {
    const auto with = [](std::size_t at, std::uint8_t value) {
        Bytes code = kNewHandler;
        code[at] = value;
        return code;
    };
    EXPECT_EQ(CountSigMatches(with(2, 0x08)), 0u);    // reads another message field
    EXPECT_EQ(CountSigMatches(with(4, 0x76)), 0u);    // jbe instead of ja
    EXPECT_EQ(CountSigMatches(with(5, 0x30)), 0u);    // ja to another place
    EXPECT_EQ(CountSigMatches(with(45, 0x00)), 0u);   // clears the flag instead of setting it
}

// Steam's own license-change path marks the package first, then raises the flags.
TEST(IndexRebuildLogic, MarksPackageBeforeRaisingTheFlag) {
    std::vector<std::string> calls;
    int user = 0;
    const bool ok = IndexRebuildLogic::MarkAndRequestRebuild(&user,
        [&](void*) { calls.push_back("mark"); },
        [&](void*, AppInfoUpdateMsg*) { calls.push_back("trigger"); });
    EXPECT_TRUE(ok);
    EXPECT_EQ(calls, (std::vector<std::string>{"mark", "trigger"}));
}

// The handler sets the rebuild flag only when the update reports at least one app.
TEST(IndexRebuildLogic, TriggerGetsTheUserAndAMessageWithOneAppUpdated) {
    int user = 0;
    void* seenUser = nullptr;
    AppInfoUpdateMsg seen{};
    IndexRebuildLogic::MarkAndRequestRebuild(&user,
        [](void*) {},
        [&](void* u, AppInfoUpdateMsg* m) { seenUser = u; seen = *m; });
    EXPECT_EQ(seenUser, &user);
    EXPECT_EQ(seen.result, 1u);
    EXPECT_EQ(seen.appsUpdated, 1u);
    EXPECT_EQ(seen.packagesUpdated, 0u);
}

TEST(IndexRebuildLogic, NoUserCallsNothing) {
    int calls = 0;
    const bool ok = IndexRebuildLogic::MarkAndRequestRebuild(nullptr,
        [&](void*) { ++calls; },
        [&](void*, AppInfoUpdateMsg*) { ++calls; });
    EXPECT_FALSE(ok);
    EXPECT_EQ(calls, 0);
}
