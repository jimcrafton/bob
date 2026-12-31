// Vector value types (docs/semantics.md "Vectors"): LLVM fixed vectors of reals.

#include "codegenInternal.h"

#include <llvm/IR/InstIterator.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/IntrinsicsAArch64.h>
#include <llvm/IR/IntrinsicsX86.h>

#include <numeric>

namespace bob::codegen::detail {

namespace {

std::vector<int> laneMask(unsigned first, unsigned count)
{
    std::vector<int> mask(count);
    std::iota(mask.begin(), mask.end(), static_cast<int>(first));
    return mask;
}

}

const llvm::Align heapAlignment(8);

}

namespace bob::codegen {

// LLVM aligns a vector to its size (and a record holding one to as much), but heap
// blocks are 16-byte aligned and container elements only 8 (they start 40 bytes into
// the buffer), so an access claiming more would be an aligned move that faults.
// Layouts keep LLVM's offsets; only what each access promises is lowered, so vectors
// move with movupd, as fast as movapd on aligned data. Atomics keep their alignment.
void capMemoryAlignment(llvm::Module& module)
{
    using detail::heapAlignment;
    for (llvm::Function& function : module) {
        for (llvm::Instruction& instruction : llvm::instructions(function)) {
            if (auto load = llvm::dyn_cast<llvm::LoadInst>(&instruction)) {
                if (!load->isAtomic() && load->getAlign() > heapAlignment) {
                    load->setAlignment(heapAlignment);
                }
            }
            else if (auto store = llvm::dyn_cast<llvm::StoreInst>(&instruction)) {
                if (!store->isAtomic() && store->getAlign() > heapAlignment) {
                    store->setAlignment(heapAlignment);
                }
            }
            else if (auto transfer = llvm::dyn_cast<llvm::MemTransferInst>(&instruction)) {
                if (transfer->getDestAlign().valueOrOne() > heapAlignment) {
                    transfer->setDestAlignment(heapAlignment);
                }
                if (transfer->getSourceAlign().valueOrOne() > heapAlignment) {
                    transfer->setSourceAlignment(heapAlignment);
                }
            }
            else if (auto set = llvm::dyn_cast<llvm::MemSetInst>(&instruction)) {
                if (set->getDestAlign().valueOrOne() > heapAlignment) {
                    set->setDestAlignment(heapAlignment);
                }
            }
        }
    }
}

}

namespace bob::codegen::detail {

// SSE's rsqrtps, four real32 lanes at a time: real64 lanes go through real32, as the
// benchmarks game's nbody does, and a two-lane vector is padded with ones. arm64's frsqrte is good for 8 bits only,
// so one step of its frsqrts brings it past rsqrtps's 12.
llvm::Value* Generator::reciprocalSqrtEstimate(llvm::Value* value, const Type* type)
{
    unsigned lanes = static_cast<unsigned>(type->count);
    llvm::Type* floatType = builder_.getFloatTy();
    llvm::Value* floats = type->inner->bits == 64 ? builder_.CreateFPTrunc(value, llvm::FixedVectorType::get(floatType, lanes)) : value;
    std::vector<llvm::Value*> parts;
    for (unsigned first = 0; first < lanes; first += 4) {
        llvm::Value* chunk = nullptr;
        if (lanes == 2) {
            llvm::Value* ones = llvm::ConstantVector::getSplat(llvm::ElementCount::getFixed(2), llvm::ConstantFP::get(floatType, 1.0));
            chunk = builder_.CreateShuffleVector(floats, ones, laneMask(0, 4));
        }
        else {
            chunk = builder_.CreateShuffleVector(floats, floats, laneMask(first, 4));
        }
        if (isX64(shared_.target)) {
            parts.push_back(builder_.CreateIntrinsic(llvm::Intrinsic::x86_sse_rsqrt_ps, {}, {chunk}));
        }
        else {
            llvm::Type* four = chunk->getType();
            llvm::Value* rough = builder_.CreateIntrinsic(llvm::Intrinsic::aarch64_neon_frsqrte, {four}, {chunk});
            llvm::Value* step = builder_.CreateIntrinsic(llvm::Intrinsic::aarch64_neon_frsqrts, {four}, {builder_.CreateFMul(chunk, rough), rough});
            // At 0 and infinity the step is 0 * infinity, and `rough` is exact.
            parts.push_back(builder_.CreateSelect(builder_.CreateFCmpORD(step, step), builder_.CreateFMul(rough, step), rough));
        }
    }
    llvm::Value* estimate = parts[0];
    if (lanes == 2) {
        estimate = builder_.CreateShuffleVector(parts[0], parts[0], laneMask(0, 2));
    }
    else if (lanes == 8) {
        estimate = builder_.CreateShuffleVector(parts[0], parts[1], laneMask(0, 8));
    }
    return type->inner->bits == 64 ? builder_.CreateFPExt(estimate, llvmType(type)) : estimate;
}

llvm::Value* Generator::emitVectorOperation(const Node* node, const sema::SendInfo& send)
{
    const Type* type = sema::canonical(send.operandType);
    unsigned lanes = static_cast<unsigned>(type->count);
    const std::string& op = send.op;
    auto keyword = nodeCast<KeywordSend>(node);
    if (keyword != nullptr && op != "at:") {
        if (op == "all:") {
            return builder_.CreateVectorSplat(lanes, emitAs(keyword->arguments[0], type->inner));
        }
        if (op == "low:high:") {
            const Type* half = model_.types.vector(type->inner->bits, lanes / 2);
            llvm::Value* low = emitAs(keyword->arguments[0], half);
            llvm::Value* high = emitAs(keyword->arguments[1], half);
            return builder_.CreateShuffleVector(low, high, laneMask(0, lanes));
        }
        llvm::Value* vector = llvm::PoisonValue::get(llvmType(type));
        for (unsigned lane = 0; lane < lanes; ++lane) {
            vector = builder_.CreateInsertElement(vector, emitAs(keyword->arguments[lane], type->inner), builder_.getInt64(lane));
        }
        return vector;
    }
    if (keyword != nullptr) {
        llvm::Value* vector = emitAs(keyword->receiver, type);
        llvm::Value* index = emitAs(keyword->arguments[0], model_.types.int64());
        std::optional<sema::IntegerRange> range = sema::integerRange(keyword->arguments[0], model_);
        if (!range || !range->within(0, lanes - 1)) {
            trapIf(builder_.CreateICmpUGE(index, builder_.getInt64(lanes)), abi::TrapReason::indexOutOfRange);
        }
        return builder_.CreateExtractElement(vector, index);
    }
    llvm::Value* vector = emitAs(static_cast<const UnarySend*>(node)->receiver, type);
    if (op == "reciprocalSqrtEstimate") {
        return reciprocalSqrtEstimate(vector, type);
    }
    if (op == "sum") {
        return builder_.CreateFAddReduce(llvm::ConstantFP::getNegativeZero(llvmType(type->inner)), vector);
    }
    if (op == "low" || op == "high") {
        return builder_.CreateShuffleVector(vector, vector, laneMask(op == "low" ? 0 : lanes / 2, lanes / 2));
    }
    return builder_.CreateExtractElement(vector, builder_.getInt64(std::string("xyzw").find(op[0])));
}

}
