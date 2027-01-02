#pragma once

#include "ast/ast.h"

#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The parts of other modules' interfaces that a unit can use (design §11.5b).
namespace bob::sema {

// What a selection is made from, apart from the interfaces. A unit's interface records it.
struct SelectionNames {
    std::set<std::string> names;
    // Classes that all messages are needed of, by their names.
    std::set<std::string> wholeClasses;
};

// Every word in a unit's source, and the names the compiler uses by itself.
SelectionNames namesIn(std::string_view source);

// One interface, prepared for any number of selections. Its tree and text have to outlive it.
class InterfaceIndex {
public:
    InterfaceIndex(const ast::Unit* unit, std::string_view text);

private:
    friend class InterfaceSelection;
    friend class Selector;

    // The names a declaration mentions.
    struct Mentions {
        std::vector<std::string> types;
        // As the type of a parameter or a private field only.
        std::vector<std::string> passed;
    };

    struct Message {
        const ast::MessageDecl* decl = nullptr;
        std::vector<std::string> words;   // of its selector; none for an operator
        bool isAlwaysNeeded = false;
        Mentions mentions;
    };

    struct Item {
        const ast::Node* node = nullptr;
        std::string space;
        std::vector<std::string> names;     // what it declares; a generic block can declare several
        std::vector<std::string> targets;   // what it extends
        std::vector<std::string> parents;   // a class's superclass and protocols
        Mentions mentions;                  // outside its messages
        std::vector<Message> messages;      // those that can be left out
        std::vector<std::string> words;     // of a generic block, whose code is compiled where it's used
        uint32_t line = 0;                  // of a generic block, in the module's source
        bool isWhole = false;               // no message is ever left out
    };

    void add(const std::vector<ast::Node*>& nodes, const std::string& space);
    void addMembers(Item& item, const std::vector<ast::Node*>& members);

    std::string_view text_;
    std::string name_;
    std::string facts_;
    std::vector<uint32_t> lines_;
    std::vector<Item> items_;
    std::unordered_map<std::string, std::vector<size_t>> byName_;
    std::unordered_map<std::string, std::vector<size_t>> byParent_;
    std::vector<size_t> extensions_;   // and the module's own messages
};

class InterfaceSelection {
public:
    enum class Part : uint8_t {
        none,
        nameOnly,   // a class that's only passed on
        open,
    };

    // `interfaces`: of every module the unit reaches, in any order.
    InterfaceSelection(const std::vector<const InterfaceIndex*>& interfaces, const SelectionNames& names);

    Part partOf(const ast::Node* declaration) const;
    // Of a declaration that's open.
    bool has(const ast::MessageDecl* message) const { return leftOut_.count(message->id) == 0; }
    // What was selected, as text: the same text is the same selection, whatever order the interfaces came in.
    const std::string& text() const { return text_; }
    const std::string& fingerprint() const { return fingerprint_; }

private:
    friend class Selector;

    std::unordered_map<ast::NodeId, Part> parts_;
    std::unordered_set<ast::NodeId> leftOut_;
    std::string text_;
    std::string fingerprint_;
};

}
