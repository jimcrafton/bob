// Debug info (`bobc -g`): the names functions have in a debugger, and the source
// location of what is being emitted (docs/debugging.md).

#include "codegenInternal.h"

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

void Generator::describeFunction(llvm::Function* function, const std::string& name, SourceRange at, bool artificial)
{
    if (debug_ == nullptr) {
        return;
    }
    debug_->describe(function, name, at.begin, artificial);
    builder_.SetCurrentDebugLocation(debug_->at(function, at.begin));
}

void Generator::locateAt(uint32_t offset)
{
    if (debug_ == nullptr) {
        return;
    }
    if (llvm::DebugLoc location = debug_->at(function_, offset)) {
        builder_.SetCurrentDebugLocation(location);
    }
}

void Generator::locate(const Node* node)
{
    if (node != nullptr) {
        locateAt(node->range.begin);
    }
}

void Generator::locateEnd(const Node* node)
{
    if (node != nullptr && node->range.end > node->range.begin) {
        locateAt(node->range.end - 1);
    }
}

void Generator::locateEnd(const std::vector<Node*>& statements)
{
    if (!statements.empty()) {
        locateEnd(statements.back()->parent);
    }
}

}
