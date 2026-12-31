// A reference count that reaches its limit stays there and the object is never freed (docs/semantics.md,
// "Reference counting"). The counts are written into the headers, as 2^31 references take too long to make.

#include "bobRuntime.h"
#include "objectModel.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t limit = 0x80000000;

int destroyed = 0;

BobClass counted()
{
    BobClass cls{};
    cls.instanceSize = sizeof(BobObjectHeader) + 8;
    cls.destroy = [](void*) { ++destroyed; };
    return cls;
}

struct ReferenceCount : testing::Test {
    BobClass cls = counted();
    BobObjectHeader* object = static_cast<BobObjectHeader*>(bobAllocObject(&cls));

    ReferenceCount()
    {
        destroyed = 0;
    }

    // Lets go of an object that no longer counts.
    void freeStuck()
    {
        object->flags &= ~static_cast<uint32_t>(bobObjectImmortal);
        object->refCount = 1;
        bobRelease(object);
        EXPECT_EQ(destroyed, 1);
    }
};

}

TEST_F(ReferenceCount, CountsUpToTheLimit)
{
    object->refCount = limit - 3;
    bobRetain(object);
    bobRetain(object);
    EXPECT_EQ(object->refCount, limit - 1);
    EXPECT_EQ(object->flags & bobObjectImmortal, 0u);
    bobRelease(object);
    EXPECT_EQ(object->refCount, limit - 2);
    object->refCount = 1;
    bobRelease(object);
    EXPECT_EQ(destroyed, 1);
}

TEST_F(ReferenceCount, StaysAtTheLimit)
{
    object->refCount = limit - 1;
    for (int i = 0; i < 5; ++i) {
        bobRetain(object);
    }
    EXPECT_EQ(object->refCount, limit);
    for (int i = 0; i < 10; ++i) {
        bobRelease(object);
    }
    EXPECT_EQ(object->refCount, limit);
    EXPECT_EQ(destroyed, 0);
    freeStuck();
}

TEST_F(ReferenceCount, StaysAtTheLimitThroughWeakReferences)
{
    bobWeakRetain(object);
    object->refCount = limit - 1;
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(bobWeakLoad(object), object);
    }
    EXPECT_EQ(object->refCount, limit);
    EXPECT_EQ(bobUnownedLoad(object), object);
    EXPECT_NE(object->flags & bobObjectImmortal, 0u);
    freeStuck();
}

TEST_F(ReferenceCount, StaysAtTheLimitWithManyThreads)
{
    constexpr uint32_t threads = 8;
    object->refCount = limit - threads;
    std::vector<std::thread> running;
    for (uint32_t t = 0; t < threads; ++t) {
        running.emplace_back([this] {
            for (int i = 0; i < 20000; ++i) {
                bobRetain(object);
                bobRetain(object);
                bobRelease(object);
            }
        });
    }
    for (std::thread& thread : running) {
        thread.join();
    }
    EXPECT_NE(object->flags & bobObjectImmortal, 0u);
    EXPECT_GE(object->refCount, limit - threads);
    EXPECT_LE(object->refCount, limit + threads);
    EXPECT_EQ(destroyed, 0);
    freeStuck();
}

// Written to, an array with a stuck count is copied, like any other that's shared.
TEST(ReferenceCountOfArrays, AStuckOneIsCopied)
{
    const BobElementType int64s{.size = 8};
    void* first = nullptr;
    int64_t value = 7;
    bobArrayPush(&first, &value, &int64s);
    auto* stuck = static_cast<BobArray*>(first);
    stuck->header.refCount = limit - 1;
    bobRetain(first);
    ASSERT_NE(stuck->header.flags & bobObjectImmortal, 0u);
    void* second = first;
    value = 8;
    bobArrayPush(&second, &value, &int64s);
    EXPECT_NE(second, first);
    EXPECT_EQ(stuck->count, 1u);
    EXPECT_EQ(static_cast<BobArray*>(second)->count, 2u);
    bobRelease(second);
    stuck->header.flags &= ~static_cast<uint32_t>(bobObjectImmortal);
    stuck->header.refCount = 1;
    bobRelease(first);
}
