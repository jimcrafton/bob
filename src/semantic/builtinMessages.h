#pragma once

#include "types.h"

#include <string>
#include <vector>

namespace bob::sema {

struct FieldInfo;

// Which programs a message is for: a freestanding one has no operating system.
enum class Hosting : uint8_t {
    any,
    hosted,
    freestanding,
};

// A message the compiler itself gives a type. Types are written as in bob, with a receiver's own parts as `T` (its
// element, wrapped or answered type), `K` (its key or index type) and `Self`. A setter's selector ends in `:=`.
struct BuiltinMessage {
    const char* selector;
    const char* parameters;           // separated by "; ", as many as the selector's parts
    const char* result;               // "" when it answers nothing
    bool needsUnsafe = false;
    Hosting hosting = Hosting::any;
    const char* example = nullptr;    // shown instead of the selector in "it understands ..."
    const char* receiverEnds = nullptr;   // only a receiver written like that understands it, not a variable: "}" (a block), "current"
};

// The messages of one type, or of the types `isReceiver` picks. `name`: the type's name when it is a single one, whose
// class side a program can write (`Console`, `string`); else what the group is.
struct BuiltinMessages {
    const char* name;
    bool classSide;
    bool isNamedType;
    bool (*isReceiver)(const Type* type);
    std::vector<BuiltinMessage> messages;
};

// docs/semantics.md, "Built-in messages". What every value understands (`meta`, `address`) and what only a class's own
// declaration gives (`new`, fields) aren't in it.
const std::vector<BuiltinMessages>& builtinMessageTable();

// The messages a value of `type` understands, or with `classSide` the type's name.
std::vector<const BuiltinMessage*> builtinMessagesOf(const Type* type, bool classSide);
const BuiltinMessage* builtinMessage(const Type* type, bool classSide, const std::string& selector);
// The same for a receiver's own type: a `meta` type is its instance's class side.
std::vector<const BuiltinMessage*> builtinMessagesOf(const Type* receiver);
const BuiltinMessage* builtinMessage(const Type* receiver, const std::string& selector);
// What a field named by its own name understands as @[atomic], @[mutex] or @[spinLock].
std::vector<const BuiltinMessage*> builtinMessagesOf(const FieldInfo& field);

// "print:, printLine: and readLine", for "it understands ...".
std::string understoodMessages(const Type* receiver);
// `parameters` and `result` with the receiver's own types in place of T, K and Self.
std::vector<std::string> parameterTypes(const BuiltinMessage& message, const Type* receiver);
std::string resultType(const BuiltinMessage& message, const Type* receiver);

// The built-in types a program can name and send a message to.
std::vector<std::string> builtinReceiverNames(bool freestanding);

}
