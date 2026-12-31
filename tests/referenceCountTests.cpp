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

// The count of weak and unowned references, in the header's flags. At its limit the object's memory is kept, but
// the object still goes as usual.
struct WeakCount : ReferenceCount {
    static constexpr uint32_t weakLimit = 1u << 23;

    uint32_t weakCount() const
    {
        return object->flags >> bobWeakCountShift;
    }

    bool isStuck() const
    {
        return (object->flags & bobObjectWeakStuck) != 0;
    }

    void setWeakCount(uint32_t count)
    {
        object->flags = (object->flags & (bobWeakCountUnit - 1)) | (count << bobWeakCountShift);
    }
};

TEST_F(WeakCount, CountsUpToTheLimit)
{
    setWeakCount(weakLimit - 3);
    bobWeakRetain(object);
    bobWeakRetain(object);
    EXPECT_EQ(weakCount(), weakLimit - 1);
    EXPECT_FALSE(isStuck());
    bobWeakRelease(object);
    EXPECT_EQ(weakCount(), weakLimit - 2);
    setWeakCount(1);
    bobRelease(object);
    EXPECT_EQ(destroyed, 1);
    EXPECT_EQ(weakCount(), 1u);
    bobWeakRelease(object);
}

TEST_F(WeakCount, StaysAtTheLimitAndTheObjectStillGoes)
{
    setWeakCount(weakLimit - 1);
    for (int i = 0; i < 5; ++i) {
        bobWeakRetain(object);
    }
    EXPECT_TRUE(isStuck());
    EXPECT_EQ(weakCount(), weakLimit);
    for (int i = 0; i < 10; ++i) {
        bobWeakRelease(object);
    }
    EXPECT_EQ(weakCount(), weakLimit);
    EXPECT_EQ(bobWeakLoad(object), object);
    bobRelease(object);
    EXPECT_EQ(destroyed, 0);
    bobRelease(object);
    EXPECT_EQ(destroyed, 1);
    EXPECT_EQ(object->isa, &cls);
    EXPECT_EQ(bobWeakLoad(object), nullptr);
}

TEST_F(WeakCount, ReachesTheLimitAfterTheObjectIsGone)
{
    setWeakCount(weakLimit - 1);
    bobRelease(object);
    EXPECT_EQ(destroyed, 1);
    EXPECT_FALSE(isStuck());
    bobWeakRetain(object);
    EXPECT_TRUE(isStuck());
    bobWeakRelease(object);
    EXPECT_EQ(weakCount(), weakLimit);
    EXPECT_EQ(bobWeakLoad(object), nullptr);
}

TEST_F(WeakCount, StaysAtTheLimitWithManyThreads)
{
    constexpr uint32_t threads = 8;
    setWeakCount(weakLimit - threads);
    std::vector<std::thread> running;
    for (uint32_t t = 0; t < threads; ++t) {
        running.emplace_back([this] {
            for (int i = 0; i < 20000; ++i) {
                bobWeakRetain(object);
                bobWeakRetain(object);
                bobWeakRelease(object);
            }
        });
    }
    for (std::thread& thread : running) {
        thread.join();
    }
    EXPECT_TRUE(isStuck());
    EXPECT_GE(weakCount(), weakLimit - threads);
    EXPECT_LE(weakCount(), weakLimit + threads);
    bobRelease(object);
    EXPECT_EQ(destroyed, 1);
    EXPECT_EQ(object->isa, &cls);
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
