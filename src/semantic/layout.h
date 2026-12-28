#pragma once

#include "types.h"

#include <cstdint>
#include <string>

// Memory layout of bob types on the x64 target, as the code generator lays
// them out (C rules: fields in order, each aligned to its own alignment, the
// whole rounded up to the largest). The semantic library has no LLVM, so it
// computes this itself; `Layout.MatchesTheCodeGenerator` checks the two agree.
namespace bob::sema {

struct ClassInfo;
struct MessageInfo;

uint64_t sizeOf(const Type* type);
uint64_t alignmentOf(const Type* type);
// The alignment code relies on, which heap storage must give: alignmentOf, except that a
// vector's own alignment is only LLVM's preference (no access claims more than 8 bytes).
uint64_t heapAlignmentOf(const Type* type);
// A payload enum: its largest payload's size and alignment, and where payloads start.
uint64_t payloadSize(const EnumInfo* info);
uint64_t payloadAlignment(const EnumInfo* info);
uint64_t payloadOffset(const Type* payloadEnum);
// Offset of field `index` within a record.
uint64_t fieldOffset(const RecordInfo* record, size_t index);
// An object: its 16-byte header, then the fields (inherited ones first).
uint64_t objectSize(const ClassInfo* info);
uint64_t objectFieldOffset(const ClassInfo* info, size_t index);

// What code compiled against a class of another DLL relies on, as fingerprints: its fields,
// and the slots of its messages with their types (for a protocol, its witness table). A module
// and its importers compute the same ones; a bob DLL exports a symbol named after each.
std::string fieldLayout(const ClassInfo* info);
std::string messageLayout(const ClassInfo* info);
// A message's parameters, result and calling convention.
std::string calledAs(const MessageInfo* message);
// FNV-1a, as 16 hex digits.
std::string fingerprintOf(const std::string& text);
}
