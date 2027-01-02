// No build uses this file yet: P34-03 adopts it (docs/bob-security-test-tools-plan-2026-12-31.md).
//
// bobContainerFuzz: a libFuzzer operation-replay harness over bob's runtime array and table C ABI, checked
// against a reference model (std::vector / std::map). The fuzzer bytes are a script of typed operations; any
// disagreement with the model, or any sanitizer / guard-heap fault, is a finding. Keys and values are int64
// drawn from a small domain so hash collisions, removed-slot reuse and resize happen often.
//
// Build it three ways (see build.sh): ASan+UBSan over a malloc heap (P34-03), and over the guard-page debug
// heap (P34-02). A follow-on can add string keys to exercise the refcounted element path.
#include "objectModel.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include <algorithm>

extern "C" {
void* bobArrayNew(const BobElementType* element, uint64_t capacity);
void bobArrayPush(void** slot, const void* element, const BobElementType* type);
void bobArrayRemoveLast(void** slot, void* out, const BobElementType* type);
bool bobArrayIncludes(void* object, const void* element);
void bobTableAtPut(void** slot, const void* key, const void* value, const BobElementType* keyType, const BobElementType* valueType);
void* bobTableAt(void* object, const void* key);
bool bobTableRemove(void** slot, const void* key, const BobElementType* keyType, const BobElementType* valueType);
int64_t bobTableCount(void* object);
int64_t bobTableNext(void* object, int64_t index);
void* bobTableKeyAt(void* object, int64_t index);
void* bobTableValueAt(void* object, int64_t index);
void bobRetain(void* object);
void bobRelease(void* object);
}

namespace bob::runtime { void seedHashes(uint64_t seed); }

namespace {

const BobElementType i64 = {8, nullptr, nullptr, 0, 0, nullptr, nullptr};

uint64_t arrayCount(void* a) { return a == nullptr ? 0 : *reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(a) + 16); }

void check(bool ok)
{
    if (!ok) {
        std::abort();   // a model mismatch — libFuzzer/ASan prints the input and stack
    }
}

// A byte cursor over the fuzzer input.
struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    uint8_t byte() { return p < end ? *p++ : 0; }
    int64_t key() { return static_cast<int64_t>(byte() & 0x0F); }        // 0..15: dense, many collisions
    int64_t value() { return static_cast<int64_t>(byte()); }
};

constexpr int slots = 4;

struct ArraySlot {
    void* ref = nullptr;
    std::vector<int64_t> model;
    // An alias taken to force copy-on-write, with the snapshot it must keep.
    void* alias = nullptr;
    std::vector<int64_t> aliasModel;
};

struct TableSlot {
    void* ref = nullptr;
    std::map<int64_t, int64_t> model;
    void* alias = nullptr;
    std::map<int64_t, int64_t> aliasModel;
};

void checkArray(ArraySlot& s)
{
    check(arrayCount(s.ref) == s.model.size());
    check((s.ref == nullptr) == s.model.empty());
}

void checkTable(TableSlot& s)
{
    check(static_cast<uint64_t>(bobTableCount(s.ref)) == s.model.size());
    // Membership and values, via bobTableAt.
    for (const auto& [k, v] : s.model) {
        int64_t key = k;
        void* at = bobTableAt(s.ref, &key);
        check(at != nullptr && *static_cast<int64_t*>(at) == v);
    }
    // Iteration must visit exactly the model's entries.
    std::map<int64_t, int64_t> seen;
    for (int64_t i = bobTableNext(s.ref, 0); i >= 0; i = bobTableNext(s.ref, i + 1)) {
        int64_t k = *static_cast<int64_t*>(bobTableKeyAt(s.ref, i));
        int64_t v = *static_cast<int64_t*>(bobTableValueAt(s.ref, i));
        check(seen.emplace(k, v).second);   // no entry visited twice
    }
    check(seen == s.model);
}

}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    bob::runtime::seedHashes(0x9E3779B97F4A7C15ull);   // fixed, for reproducibility
    Reader r{data, data + size};
    ArraySlot arrays[slots];
    TableSlot tables[slots];

    while (r.p < r.end) {
        uint8_t op = r.byte();
        int s = (op >> 5) & (slots - 1);
        switch (op & 0x1F) {
        case 0: {   // array push
            int64_t v = r.value();
            bobArrayPush(&arrays[s].ref, &v, &i64);
            arrays[s].model.push_back(v);
            checkArray(arrays[s]);
            break;
        }
        case 1: {   // array removeLast
            if (arrays[s].model.empty()) break;
            int64_t out = 0;
            bobArrayRemoveLast(&arrays[s].ref, &out, &i64);
            check(out == arrays[s].model.back());
            arrays[s].model.pop_back();
            checkArray(arrays[s]);
            break;
        }
        case 2: {   // array includes
            int64_t v = r.value();
            bool got = arrays[s].ref != nullptr && bobArrayIncludes(arrays[s].ref, &v);
            bool want = std::find(arrays[s].model.begin(), arrays[s].model.end(), v) != arrays[s].model.end();
            check(got == want);
            break;
        }
        case 3: {   // array: take an alias (force COW on the next mutation)
            if (arrays[s].alias == nullptr && arrays[s].ref != nullptr) {
                bobRetain(arrays[s].ref);
                arrays[s].alias = arrays[s].ref;
                arrays[s].aliasModel = arrays[s].model;
            }
            break;
        }
        case 4: {   // array: release the alias and check it never changed
            if (arrays[s].alias != nullptr) {
                check(arrayCount(arrays[s].alias) == arrays[s].aliasModel.size());
                void* a = arrays[s].alias;
                for (size_t i = 0; i < arrays[s].aliasModel.size(); ++i) {
                    int64_t got = *reinterpret_cast<int64_t*>(static_cast<uint8_t*>(a) + 40 + i * 8);
                    check(got == arrays[s].aliasModel[i]);
                }
                bobRelease(arrays[s].alias);
                arrays[s].alias = nullptr;
            }
            break;
        }
        case 8: {   // table atPut
            int64_t k = r.key();
            int64_t v = r.value();
            bobTableAtPut(&tables[s].ref, &k, &v, &i64, &i64);
            tables[s].model[k] = v;
            checkTable(tables[s]);
            break;
        }
        case 9: {   // table remove
            int64_t k = r.key();
            bool got = tables[s].ref != nullptr && bobTableRemove(&tables[s].ref, &k, &i64, &i64);
            bool want = tables[s].model.erase(k) != 0;
            check(got == want);
            checkTable(tables[s]);
            break;
        }
        case 10: {  // table at
            int64_t k = r.key();
            void* at = tables[s].ref != nullptr ? bobTableAt(tables[s].ref, &k) : nullptr;
            auto it = tables[s].model.find(k);
            check((at != nullptr) == (it != tables[s].model.end()));
            if (at != nullptr) check(*static_cast<int64_t*>(at) == it->second);
            break;
        }
        case 11: {  // table: take an alias
            if (tables[s].alias == nullptr && tables[s].ref != nullptr) {
                bobRetain(tables[s].ref);
                tables[s].alias = tables[s].ref;
                tables[s].aliasModel = tables[s].model;
            }
            break;
        }
        case 12: {  // table: release the alias and check it is unchanged
            if (tables[s].alias != nullptr) {
                check(static_cast<uint64_t>(bobTableCount(tables[s].alias)) == tables[s].aliasModel.size());
                for (const auto& [k, v] : tables[s].aliasModel) {
                    int64_t key = k;
                    void* at = bobTableAt(tables[s].alias, &key);
                    check(at != nullptr && *static_cast<int64_t*>(at) == v);
                }
                bobRelease(tables[s].alias);
                tables[s].alias = nullptr;
            }
            break;
        }
        default:
            break;
        }
    }

    for (auto& a : arrays) { if (a.alias) bobRelease(a.alias); if (a.ref) bobRelease(a.ref); }
    for (auto& t : tables) { if (t.alias) bobRelease(t.alias); if (t.ref) bobRelease(t.ref); }
    return 0;
}
