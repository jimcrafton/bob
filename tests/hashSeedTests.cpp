// The seed of the hashes (docs/semantics.md, "The seed of the hashes"): which keys share a slot must depend on it,
// also for keys made to collide by someone who knows the functions.

#include "bobRuntime.h"
#include "objectModel.h"
#include "runtimeInternal.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr int seeds = 200;
constexpr uint64_t topBit = 1ull << 63;

// Compile-time code in this process counts on the seed 0.
struct HashSeed : testing::Test {
    void TearDown() override
    {
        bob::runtime::seedHashes(0);
    }
};

uint64_t hashOf(const std::string& text)
{
    return bob::runtime::hashBytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

std::string textOf(const std::vector<uint64_t>& words)
{
    std::string text(words.size() * 8, '\0');
    std::memcpy(text.data(), words.data(), text.size());
    return text;
}

uint64_t pairHash(uint64_t first, uint64_t second)
{
    return bobHashCombine(bobHashCombine(0x84222325CBF29CE4ull, first), second);
}

}

TEST_F(HashSeed, DecidesEveryHash)
{
    const std::function<uint64_t()> hashes[] = {
        [] { return hashOf(""); },
        [] { return hashOf("a"); },
        [] { return hashOf("a string longer than eight bytes"); },
        [] { return bobHashWord(42); },
        [] { return bobHashCombine(1, 2); },
    };
    for (const auto& hash : hashes) {
        std::set<uint64_t> different;
        for (uint64_t seed = 0; seed < seeds; ++seed) {
            bob::runtime::seedHashes(seed);
            const uint64_t value = hash();
            EXPECT_EQ(hash(), value);
            different.insert(value);
        }
        EXPECT_EQ(different.size(), static_cast<size_t>(seeds));
    }
}

TEST_F(HashSeed, IsZeroUntilAProgramStarts)
{
    const uint64_t before = hashOf("a");
    bob::runtime::seedHashes(1);
    EXPECT_NE(hashOf("a"), before);
    bob::runtime::seedHashes(0);
    EXPECT_EQ(hashOf("a"), before);
}

TEST_F(HashSeed, ReadsItsVariable)
{
    auto start = [](const std::string& text) {
        bob::runtime::startHashes(reinterpret_cast<const uint8_t*>(text.data()), text.size(), 5);
        return hashOf("a");
    };
    auto with = [](uint64_t seed) {
        bob::runtime::seedHashes(seed);
        return hashOf("a");
    };
    EXPECT_EQ(start("0"), with(0));
    EXPECT_EQ(start("007"), with(7));
    EXPECT_EQ(start("18446744073709551615"), with(~0ull));
    // The random one.
    for (const char* text : {"", "18446744073709551616", "99999999999999999999999", "-1", "+1", "1 ", "0x10", "seed", "?"}) {
        EXPECT_EQ(start(text), with(5)) << text;
    }
}

// Each pair collided under every seed when only the start of the hash was seeded, or would if the length or an
// enum's tag were simply mixed in by `xor`.
TEST_F(HashSeed, NoPairCollidesUnderEverySeed)
{
    constexpr uint64_t formerMultiplier = 0x9E3779B97F4A7C15ull;
    const uint64_t a = 0x6B6579616B657962ull;
    const uint64_t b = 0x7075742074686973ull;
    const std::pair<std::string, std::string> texts[] = {
        {textOf({a, b}), textOf({a ^ topBit, b ^ topBit ^ (1ull << 34)})},
        {textOf({a, b, a}), textOf({a ^ topBit, b ^ topBit ^ (1ull << 34), a})},
        {std::string("abcdefg"), std::string("abcdefg\0", 8)},
        {std::string(), std::string(1, '\0')},
        {std::string("a"), std::string("b\0", 2)},
        {textOf({a >> 8}).substr(0, 7), textOf({(a >> 8) ^ 7 * formerMultiplier ^ 8 * formerMultiplier})},
    };
    const std::pair<std::pair<uint64_t, uint64_t>, std::pair<uint64_t, uint64_t>> pairs[] = {
        {{1, 5}, {4, 0}},
        {{1, 2}, {2, 1}},
        {{0, 0}, {topBit, topBit}},
        {{a, b}, {a ^ topBit, b ^ topBit ^ (1ull << 34)}},
        {{0x84222325CBF29CE4ull, 1}, {0x84222325CBF29CE4ull ^ topBit, 1}},
    };
    for (uint64_t seed = 0; seed < seeds; ++seed) {
        bob::runtime::seedHashes(seed);
        for (const auto& [left, right] : texts) {
            EXPECT_NE(hashOf(left), hashOf(right)) << "seed " << seed << ", text " << (&left - &texts[0].first) / 2;
        }
        for (const auto& [left, right] : pairs) {
            EXPECT_NE(bobHashCombine(left.first, left.second), bobHashCombine(right.first, right.second)) << "seed " << seed;
            EXPECT_NE(pairHash(left.first, left.second), pairHash(right.first, right.second)) << "seed " << seed;
        }
    }
}

// 1024 keys thrown at random into 2048 slots reach 806 of them, give or take 13.
TEST_F(HashSeed, SpreadsOrdinaryKeysUnderEverySeed)
{
    const std::function<uint64_t(uint64_t)> kinds[] = {
        [](uint64_t i) { return bobHashWord(i); },
        [](uint64_t i) { return bobHashWord(i * 4096); },
        [](uint64_t i) { return bobHashWord(i << 54); },
        [](uint64_t i) { return hashOf("key" + std::to_string(i)); },
        [](uint64_t i) { return hashOf("a longer key, with number " + std::to_string(i)); },
        [](uint64_t i) { return bobHashWord(pairHash(i / 32, i % 32)); },
    };
    for (uint64_t seed = 0; seed < seeds; ++seed) {
        bob::runtime::seedHashes(seed);
        for (const auto& kind : kinds) {
            std::set<uint64_t> slots;
            for (uint64_t i = 0; i < 1024; ++i) {
                slots.insert(kind(i) % 2048);
            }
            EXPECT_GT(slots.size(), 720u) << "seed " << seed << ", kind " << &kind - kinds;
        }
    }
}
