// The semantic library computes layouts itself (no LLVM); `meta size`, offsets
// and compile-time value reading depend on it matching the code generator.

#include "analyzer.h"
#include "codegen/codeGenerator.h"
#include "layout.h"
#include "parser/parser.h"

#include <gtest/gtest.h>

#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

#include <memory>
#include <string>

namespace {

std::string hostDataLayout()
{
    llvm::InitializeNativeTarget();
    std::string error;
    llvm::Triple triple(llvm::sys::getDefaultTargetTriple());
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(triple, error);
    if (target == nullptr) {
        return "";
    }
    std::unique_ptr<llvm::TargetMachine> machine(target->createTargetMachine(triple, "generic", "", {}, std::nullopt));
    return machine->createDataLayout().getStringRepresentation();
}

}

TEST(Layout, MatchesTheCodeGenerator)
{
    std::string source = R"(program layout, 1.0.0
{
    enum Small : uint8 { a; b; }
    enum Wide : int64 { x; y; }
    enum Perm { read; write; exec; }
    record Mixed { a: uint8; b: int64; c: uint16; d: bool; }
    @[packed] record Packed { a: uint8; b: int64; c: uint16; }
    record Nested { m: Mixed; p: Packed; e: Small; r: real32; }
    record Holder { maybe: int32?; flags: set of: Perm; grid: array of: uint16 by: [0 to: 6]; byEnum: array of: Mixed by: Small; }
    @[align: 64] record Line { a: uint8; b: uint32; }
    record Spaced { a: uint8; @[align: 16] b: uint32; c: uint8; @[align: 8] d: uint16; }
    record Contains { s: uint8; line: Line; spaced: Spaced; maybe: Spaced?; }
    @[align: 4096] record Page { bytes: array of: uint8 by: [0 to: 99]; }
    record Pages { first: uint8; page: Page; lines: array of: Line by: [0 to: 2]; }
    @[union] record Overlay { mixed: Mixed; bytes: array of: uint8 by: [0 to: 30]; word: uint32; }
    @[union, align: 32] record Wide32 { a: uint8; b: uint16; }
    record HoldsUnions { tag: uint8; overlay: Overlay; wide: Wide32; maybe: Overlay?; }
    record Bits { @[bits: 3] a: uint32; @[bits: 30] b: uint32; c: uint8; @[bits: 4] d: uint16; @[bits: 4] e: uint8; @[bits: 60] f: int64; }
    @[packed] record PackedBits { a: uint8; @[bits: 12] b: uint16; @[bits: 4] c: uint16; }
    record Lanes { m: real64; two: real64x2; f: real32; four: real64x4; quad: real32x4; eight: real32x8; }
    enum Token { number: int64; open; ch: char; }
    enum Request : uint16 { read: Mixed; flush; tiny: uint8; }
    enum Bytes { one: uint8; two: uint16; }
    enum Vec { lanes: real64x2; none; }
    record HoldsEnums { pad: uint8; token: Token; request: Request; bytes: Bytes; maybe: Token?; vec: Vec; }
    class Base { public { a: uint8; b: int64; } }
    class Derived inherits Base { public { c: uint16; s: string; n: Nested; } }
    extends layout {
        @[static] msg main: args:array -> int32 {
            f := { [x: int32] x + 1 };
            g: { int32 -> int32 }? := f;
            o: Mixed? := nil;
            c: char := 'a';
            return 0;
        }
    }
})";
    bob::DiagnosticEngine diagnostics;
    bob::parser::ParsedUnit parsed = bob::parser::parseSource(source, diagnostics);
    bob::sema::SemanticModel model;
    bob::sema::analyze(parsed.unit, model, diagnostics);
    ASSERT_EQ(diagnostics.errorCount(), 0u);
    std::string dataLayout = hostDataLayout();
    ASSERT_FALSE(dataLayout.empty());

    std::vector<const bob::sema::Type*> types;
    for (const auto& record : model.records) {
        types.push_back(record->type);
        for (const auto& field : record->fields) {
            types.push_back(field.type);
        }
    }
    for (const auto& local : model.locals) {
        if (bob::sema::isValueType(local->type)) {
            types.push_back(local->type);
        }
    }
    ASSERT_GT(types.size(), 15u);
    for (const bob::sema::Type* type : types) {
        EXPECT_EQ(bob::sema::sizeOf(type), bob::codegen::llvmSizeOf(type, model, dataLayout)) << bob::sema::typeName(type);
    }
    // Objects: the instance size the class info records.
    const bob::sema::ClassInfo* derived = model.classNamed("Derived");
    // Header, a and b, c padded to 8, the 16-byte string s, then n.
    EXPECT_EQ(bob::sema::objectSize(derived), 16u + 16 + 8 + 16 + bob::sema::sizeOf(derived->fields[4].type));
    EXPECT_EQ(bob::sema::fieldOffset(model.recordNamed("Mixed"), 2), 16u);
    EXPECT_EQ(bob::sema::fieldOffset(model.recordNamed("Packed"), 2), 9u);

    // Vectors align to their size, as LLVM lays them out; heap storage needs only 8.
    const bob::sema::RecordInfo* lanes = model.recordNamed("Lanes");
    EXPECT_EQ(bob::sema::fieldOffset(lanes, 1), 16u);
    EXPECT_EQ(bob::sema::fieldOffset(lanes, 3), 64u);
    EXPECT_EQ(bob::sema::alignmentOf(lanes->type), 32u);
    EXPECT_EQ(bob::sema::heapAlignmentOf(lanes->type), 8u);
    EXPECT_EQ(bob::sema::heapAlignmentOf(model.recordNamed("Line")->type), 64u);

    // @[align: n] raises the alignment of a record or of one field's offset.
    EXPECT_EQ(bob::sema::alignmentOf(model.recordNamed("Line")->type), 64u);
    EXPECT_EQ(bob::sema::sizeOf(model.recordNamed("Line")->type), 64u);
    const bob::sema::RecordInfo* spaced = model.recordNamed("Spaced");
    EXPECT_EQ(bob::sema::fieldOffset(spaced, 1), 16u);
    EXPECT_EQ(bob::sema::fieldOffset(spaced, 2), 20u);
    EXPECT_EQ(bob::sema::fieldOffset(spaced, 3), 24u);
    EXPECT_EQ(bob::sema::sizeOf(spaced->type), 32u);
    EXPECT_EQ(bob::sema::fieldOffset(model.recordNamed("Contains"), 1), 64u);
    EXPECT_EQ(bob::sema::sizeOf(model.recordNamed("Contains")->type), 256u);
    EXPECT_EQ(bob::sema::fieldOffset(model.recordNamed("Pages"), 2), 8192u);
    EXPECT_EQ(bob::sema::sizeOf(model.recordNamed("Pages")->type), 12288u);
}
