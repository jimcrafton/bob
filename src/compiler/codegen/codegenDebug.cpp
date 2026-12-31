// Debug info (`bobc -g`): the names functions have in a debugger, and the source
// location of what is being emitted (docs/debugging.md).

#include "codegenInternal.h"

#include <algorithm>

namespace bob::codegen::detail {

// `Shape>>areaOf:`, `Shape class>>named:`, and a unit's own message by its selector.
std::string Generator::debugName(const sema::MessageInfo* message) const
{
    std::string type;
    if (message->owner != nullptr) {
        type = message->owner->name;
        if (message == message->owner->initializer) {
            return type + " field initializers";
        }
    }
    else if (message->extension != nullptr) {
        type = sema::typeName(message->extension->type);
    }
    else {
        return message->selector;
    }
    return type + (message->isInstance ? ">>" : " class>>") + message->selector;
}

void Generator::describeFunction(llvm::Function* function, const std::string& name, SourceRange at, bool artificial,
                                 llvm::DISubroutineType* signature, std::optional<SourceRange> body)
{
    if (debug_ == nullptr) {
        return;
    }
    debug_->describe(function, name, at, artificial, signature, body);
    // Optimized code has no prologue of its own to hide, and an inlined one's lines can't be rewritten.
    const unsigned line = debug_->optimized() ? debug_->hiddenLine() : debug_->prologueLine();
    builder_.SetCurrentDebugLocation(llvm::DILocation::get(context_, line, 0, function->getSubprogram()));
}

void Generator::locateNowhere()
{
    if (debug_ == nullptr) {
        return;
    }
    if (llvm::DIScope* scope = debugScope()) {
        builder_.SetCurrentDebugLocation(llvm::DILocation::get(context_, debug_->hiddenLine(), 0, scope));
    }
}

void Generator::locateAt(SourceRange at)
{
    if (debug_ == nullptr) {
        return;
    }
    if (llvm::DebugLoc location = debug_->at(function_, at, debugScope())) {
        builder_.SetCurrentDebugLocation(location);
    }
}

void Generator::locate(const Node* node)
{
    if (node != nullptr) {
        locateAt(node->range);
    }
}

void Generator::locateEnd(const Node* node)
{
    if (node != nullptr && node->range.end > node->range.begin) {
        locateAt({node->range.end - 1, node->range.end, node->range.copy});
    }
}

void Generator::locateEnd(const std::vector<Node*>& statements)
{
    if (!statements.empty()) {
        locateEnd(statements.back()->parent);
    }
}

void Generator::placeHere(std::initializer_list<const llvm::BasicBlock*> blocks)
{
    if (debug_ == nullptr) {
        return;
    }
    for (const llvm::BasicBlock* block : blocks) {
        debug_->noteBlock(block);
    }
}

void Generator::leaveBody(llvm::BasicBlock* step, const std::vector<Node*>& body)
{
    if (blockTerminated()) {
        return;
    }
    KeepLocation keep(builder_);
    if (builder_.GetInsertBlock()->empty()) {
        locateEnd(body);
    }
    else {
        locateNowhere();
    }
    builder_.CreateBr(step);
}

void Generator::noteInstruction(llvm::Instruction* added)
{
    if (debug_ != nullptr) {
        debug_->noteBlock(added->getParent());
    }
}

llvm::DIScope* Generator::debugScope() const
{
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        if (it->debug != nullptr) {
            return it->debug;
        }
    }
    return function_ != nullptr ? function_->getSubprogram() : nullptr;
}

void Generator::openDebugScope()
{
    const void* key = scopes_.back().key;
    if (debug_ == nullptr || key == nullptr || function_->getSubprogram() == nullptr) {
        return;
    }
    std::vector<const sema::LocalInfo*> locals;
    for (const auto& [local, slot] : slots_) {
        if (local->scope == key) {
            locals.push_back(local);
        }
    }
    if (locals.empty()) {
        return;
    }
    // The body's variables are the function's own: still there at its closing brace.
    const void* body = nullptr;
    if (block_ != nullptr) {
        body = &block_->node->statements;
    }
    else if (auto group = message_ != nullptr && message_->decl != nullptr ? nodeCast<StatementGroup>(message_->decl->body) : nullptr) {
        body = &group->statements;
    }
    if (key != body) {
        llvm::DebugLoc at = builder_.getCurrentDebugLocation();
        llvm::DIScope* scope = debug_->builder().createLexicalBlock(debugScope(), debugScope()->getFile(), at.getLine(), at.getCol());
        scopes_.back().debug = scope;
        builder_.SetCurrentDebugLocation(llvm::DILocation::get(context_, at.getLine(), at.getCol(), scope));
    }
    for (const sema::LocalInfo* local : locals) {
        describeLocal(local);
    }
}

bool Generator::openCopyScope(const Node* node)
{
    llvm::DIScope* scope = debug_ != nullptr && debug_->isDwarf() ? debugScope() : nullptr;
    if (scope == nullptr) {
        return false;
    }
    KeepLocation keep(builder_);
    locate(node);
    const llvm::DebugLoc at = builder_.getCurrentDebugLocation();
    llvm::DIBuilder& dib = debug_->builder();
    scope = dib.createLexicalBlock(scope, scope->getFile(), at.getLine(), at.getCol());
    scopes_.push_back({nullptr, {}, scope});
    // LLVM leaves out a scope without variables. lldb doesn't list an artificial one, nor gdb one without a name.
    llvm::DILocalVariable* marker = dib.createAutoVariable(scope, "", scope->getFile(), at.getLine(), debugType(model_.types.boolType()),
                                                           debug_->optimized(), llvm::DINode::FlagArtificial);
    dib.insertDbgValueIntrinsic(builder_.getTrue(), marker, dib.createExpression(), llvm::DILocation::get(context_, at.getLine(), at.getCol(), scope),
                                builder_.GetInsertPoint());
    return true;
}

void Generator::closeDebugScope(llvm::DIScope* closed)
{
    if (closed != nullptr) {
        llvm::DebugLoc at = builder_.getCurrentDebugLocation();
        builder_.SetCurrentDebugLocation(llvm::DILocation::get(context_, at.getLine(), at.getCol(), debugScope()));
    }
}

void Generator::describeLocal(const sema::LocalInfo* local)
{
    // The analyzer's own variables have names that start with a space.
    if (debug_ == nullptr || function_->getSubprogram() == nullptr || !sema::isValueType(local->type) || local->name.empty() ||
        local->name[0] == ' ' || blockTerminated()) {
        return;
    }
    bool isSelf = message_ != nullptr && local == message_->self;
    unsigned argument = 0;
    if (local->owner == block_) {
        const std::vector<sema::LocalInfo*>* params = block_ != nullptr ? &block_->params : message_ != nullptr ? &message_->params : nullptr;
        unsigned first = block_ == nullptr && message_ != nullptr && message_->self != nullptr ? 2 : 1;
        if (isSelf) {
            argument = 1;
        }
        else if (params != nullptr) {
            auto position = std::find(params->begin(), params->end(), local);
            if (position != params->end()) {
                argument = first + static_cast<unsigned>(position - params->begin());
            }
        }
    }
    uint32_t line = local->decl != nullptr ? debug_->line(local->decl->range) : function_->getSubprogram()->getLine();
    llvm::DIBuilder& dib = debug_->builder();
    auto slot = slots_.find(local);
    bool inPlace = slot != slots_.end() && llvm::isa<llvm::AllocaInst>(slot->second) && !isBoxed(local);
    // CodeView's debuggers take a struct parameter for its address unless it fits a register (the Windows x64
    // convention), wherever its record says it is.
    llvm::Type* stored = llvmType(local->type);
    uint64_t size = debugSize(local->type);
    bool fitsRegister = !stored->isArrayTy() && !stored->isVectorTy() && (!stored->isStructTy() || size == 1 || size == 2 || size == 4 || size == 8);
    if (argument != 0 && !fitsRegister && !debug_->isDwarf()) {
        inPlace = inPlace && debug_->optimized();
        argument = debug_->optimized() ? 0 : argument;
    }
    // One in a debug slot is a reference there. The other way to say it, a DW_OP_deref, is for DWARF: in CodeView it
    // becomes an S_DEFRANGE_REGISTER_REL_INDIR record, which today's debuggers don't read.
    bool byReference = !inPlace && !debug_->optimized();
    llvm::DIType* type = debugType(local->type);
    if (byReference && !debug_->isDwarf()) {
        type = dib.createReferenceType(llvm::dwarf::DW_TAG_reference_type, type, 64);
    }
    llvm::DILocalVariable* variable = debug_->variable(debugScope(), local->name, line, type, argument, isSelf);
    llvm::DILocation* at = builder_.getCurrentDebugLocation();
    llvm::InsertPosition here = builder_.GetInsertPoint();

    if (inPlace) {
        dib.insertDeclare(slot->second, variable, dib.createExpression(), at, here);
        return;
    }
    using namespace llvm::dwarf;
    if (byReference) {
        pointDebugSlot(local);
        std::vector<uint64_t> path;
        if (debug_->isDwarf()) {
            path = {DW_OP_deref};
        }
        dib.insertDeclare(debugSlots_.at({function_, local}), variable, dib.createExpression(path), at, builder_.GetInsertPoint());
        return;
    }
    // Optimized: only metadata, whatever survives of it.
    if (slot != slots_.end()) {
        std::vector<uint64_t> path;
        if (isBoxed(local)) {
            path = {DW_OP_deref, DW_OP_plus_uconst, abi::objectHeaderSize};
        }
        dib.insertDeclare(slot->second, variable, dib.createExpression(path), at, here);
        return;
    }
    const auto& captures = block_->captures;
    unsigned index = static_cast<unsigned>(std::find(captures.begin(), captures.end(), local) - captures.begin());
    uint64_t offset = module_->getDataLayout().getStructLayout(environmentType(block_))->getElementOffset(index + 3);
    std::vector<uint64_t> path{DW_OP_plus_uconst, offset, DW_OP_deref};
    if (!capturedByValue(block_, local)) {
        path.push_back(DW_OP_deref);
    }
    dib.insertDbgValueIntrinsic(environment_, variable, dib.createExpression(path), at, here);
}

void Generator::pointDebugSlot(const sema::LocalInfo* local)
{
    llvm::AllocaInst*& slot = debugSlots_[{function_, local}];
    if (slot == nullptr) {
        slot = entryAlloca(builder_.getPtrTy(), local->name + ".debug");
    }
    KeepLocation keep(builder_);
    locateNowhere();
    builder_.CreateStore(addressOf(local), slot);
}

llvm::DISubroutineType* Generator::debugSignature(const Type* result, const std::vector<const Type*>& params, bool firstByAddress)
{
    if (debug_ == nullptr) {
        return nullptr;
    }
    std::vector<llvm::Metadata*> types{debugType(result)};
    for (const Type* param : params) {
        types.push_back(debugType(param));
    }
    if (firstByAddress) {
        types[1] = debug_->builder().createReferenceType(llvm::dwarf::DW_TAG_reference_type, debugType(params.front()), 64);
    }
    return debug_->builder().createSubroutineType(debug_->builder().getOrCreateTypeArray(types));
}

}
