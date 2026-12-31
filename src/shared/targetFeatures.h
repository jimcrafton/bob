#pragma once

#include <cstdint>
#include <set>
#include <string>

namespace bob {

// A `Target has…` message, and what LLVM calls its instructions on each processor: null where there are none
// (docs/semantics.md "Target").
struct TargetFeature {
    const char* message;
    const char* x64;
    const char* arm64;
};

inline constexpr TargetFeature targetFeatures[] = {
    {"hasSse3", "+sse3", nullptr},
    {"hasSsse3", "+ssse3", nullptr},
    {"hasSse41", "+sse4.1", nullptr},
    {"hasSse42", "+sse4.2", nullptr},
    {"hasPopcnt", "+popcnt", nullptr},
    {"hasCmpxchg16b", "+cx16", nullptr},
    {"hasAvx", "+avx", nullptr},
    {"hasAvx2", "+avx2", nullptr},
    {"hasFma", "+fma", nullptr},
    {"hasF16c", "+f16c", nullptr},
    {"hasBmi", "+bmi", nullptr},
    {"hasBmi2", "+bmi2", nullptr},
    {"hasLzcnt", "+lzcnt", nullptr},
    {"hasMovbe", "+movbe", nullptr},
    {"hasAvx512", "+avx512f,+avx512bw,+avx512cd,+avx512dq,+avx512vl", nullptr},
    {"hasPclmul", "+pclmul", nullptr},
    {"hasVaes", "+vaes", nullptr},
    {"hasGfni", "+gfni", nullptr},
    {"hasAvx512Vnni", "+avx512vnni", nullptr},
    {"hasAes", "+aes", "+aes"},
    {"hasSha", "+sha", "+sha2"},
    {"hasCrc32", nullptr, "+crc"},
    {"hasCrc32c", "+crc32", "+crc"},
    {"hasNeon", nullptr, "+neon"},
    {"hasLse", nullptr, "+lse"},
    {"hasDotProduct", nullptr, "+dotprod"},
    {"hasFp16", nullptr, "+fullfp16"},
    {"hasSve", nullptr, "+sve"},
    {"hasSve2", nullptr, "+sve2"},
};

// The processor a unit is compiled for (`--cpu=`), as LLVM describes it (driver::targetProcessor). By default x86-64's
// baseline, which tools use.
struct TargetProcessor {
    std::set<std::string> features;   // the messages of `targetFeatures` that answer true
    int64_t vectorSize = 16;          // the widest vector register, in bytes
};

}
