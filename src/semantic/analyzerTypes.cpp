// Enums, named types, subranges, enum sets and optionals of plain values (phase 5).

#include "analyzerInternal.h"
#include "builtinMessages.h"
#include "layout.h"

#include <algorithm>
#include <functional>

namespace bob::sema::detail {

int64_t signedValue(uint64_t bits, const Type* storage)
{
    if (!storage->isSigned || storage->bits == 64) {
        return static_cast<int64_t>(bits);
    }
    uint64_t sign = uint64_t(1) << (storage->bits - 1);
    uint64_t mask = (uint64_t(1) << storage->bits) - 1;
    bits &= mask;
    return static_cast<int64_t>((bits ^ sign) - sign);
}

namespace {

uint64_t literalBits(const IntegerLiteral* literal)
{
    return literal->negative ? (~literal->value + 1) : literal->value;
}

}

// ---------------------------------------------------------------------------
// enums

void Analyzer::declareEnum(const EnumDecl* decl)
{
    if (lookupCopy_ == nullptr && declaredHere(decl->name)) {
        error(decl->nameRange, "sema.redeclared", "'" + decl->name + "' is already declared");
        return;
    }
    for (const Attribute* attribute : decl->attributes) {
        misplacedAttribute(attribute, "the enum attribute '@[" + attribute->name + "]'");
    }
    auto info = std::make_unique<EnumInfo>();
    info->name = decl->name;
    info->origin = currentOrigin();
    info->decl = decl;
    model_.enums.push_back(std::move(info));
}

void Analyzer::resolveEnum(EnumInfo* info)
{
    LookupScope scope(*this, info->origin);
    if (info->type != nullptr) {
        return;
    }
    const EnumDecl* decl = info->decl;
    const Type* storage = types_.int32();
    DepthScope depth(*this, decl->nameRange);
    if (!depth) {
        info->storage = storage;
        info->type = types_.addEnum(info, storage);
        info->members.push_back({"<none>", 0, 0, nullptr});
        return;
    }
    if (decl->storageType != nullptr) {
        const Type* declared = resolveType(decl->storageType);
        if (isInteger(declared) && declared->distinctOf == nullptr) {
            storage = declared;
        }
        else if (declared != types_.error()) {
            error(decl->storageType, "sema.invalidEnumStorage", "an enum's storage type must be an integer type, not '" + typeName(declared) + "'");
        }
    }
    for (const Node* node : decl->members) {
        auto member = nodeCast<EnumMember>(node);
        info->hasPayloads = info->hasPayloads || (member != nullptr && member->payloadType != nullptr);
    }
    if (info->hasPayloads) {
        resolvePayloadEnum(info, decl->storageType != nullptr ? storage : nullptr);
        return;
    }
    info->storage = storage;
    info->type = types_.addEnum(info, storage);

    int64_t next = 0;
    bool nextValid = true;
    for (const Node* node : decl->members) {
        auto member = nodeCast<EnumMember>(node);
        if (member == nullptr) {
            continue;
        }
        if (info->member(member->name) != nullptr) {
            error(member->nameRange, "sema.redeclared", "'" + info->name + "' already has a member '" + member->name + "'");
            continue;
        }
        uint64_t bits = 0;
        if (member->value != nullptr) {
            auto literal = nodeCast<IntegerLiteral>(member->value);
            if (literal == nullptr || !literal->suffix.empty()) {
                error(member->value, "sema.enumValueNotConstant", "an enum member's value must be an integer literal, such as '0x02'");
                continue;
            }
            if (!integerFits(literal->value, literal->negative, storage)) {
                error(literal, "sema.literalOutOfRange", "the value " + literal->text + " doesn't fit in the storage type '" + storage->name + "'");
                continue;
            }
            remember(literal, storage);
            bits = literalBits(literal);
        }
        else {
            bool fits = nextValid && integerFits(next < 0 ? static_cast<uint64_t>(-(next + 1)) + 1 : static_cast<uint64_t>(next), next < 0, storage);
            if (!fits) {
                error(member->nameRange, "sema.literalOutOfRange",
                      "'" + member->name + "' would be one past the largest value of '" + storage->name + "'; give it an explicit value");
                continue;
            }
            bits = static_cast<uint64_t>(next);
        }
        if (const EnumMemberInfo* clash = info->memberWithValue(bits)) {
            error(member->nameRange, "sema.duplicateEnumValue", "'" + member->name + "' has the same value as '" + clash->name + "'");
            continue;
        }
        int64_t value = signedValue(bits, storage);
        if (storage->isSigned) {
            nextValid = value != INT64_MAX;
            next = value + 1;
        }
        else {
            nextValid = bits != UINT64_MAX;
            next = static_cast<int64_t>(bits + 1);
        }
        EnumMemberInfo memberInfo;
        memberInfo.name = member->name;
        memberInfo.value = storage->bits == 64 ? bits : bits & ((uint64_t(1) << storage->bits) - 1);
        memberInfo.ordinal = static_cast<uint32_t>(info->members.size());
        memberInfo.decl = member;
        info->dense = info->dense && memberInfo.value == memberInfo.ordinal;
        info->members.push_back(memberInfo);
    }
    if (info->members.empty()) {
        error(decl->nameRange, "sema.emptyEnum", "enum '" + info->name + "' needs at least one member");
        info->members.push_back({"<none>", 0, 0, nullptr});
    }
}

// `enum Token { number: int64; open; }`: not an ordinal type, so members have no values;
// the tag is the member's ordinal.
void Analyzer::resolvePayloadEnum(EnumInfo* info, const Type* declaredTag)
{
    const EnumDecl* decl = info->decl;
    std::vector<const EnumMember*> members;
    const EnumMember* firstPayload = nullptr;
    for (const Node* node : decl->members) {
        if (auto member = nodeCast<EnumMember>(node)) {
            members.push_back(member);
            if (firstPayload == nullptr && member->payloadType != nullptr) {
                firstPayload = member;
            }
        }
    }
    const Type* tag = declaredTag != nullptr ? declaredTag : types_.integer(members.size() <= 256 ? 8 : 16, false);
    if (declaredTag != nullptr && !integerFits(members.size() - 1, false, declaredTag)) {
        error(decl->storageType, "sema.literalOutOfRange",
              "'" + info->name + "' has " + std::to_string(members.size()) + " members, too many for a '" + declaredTag->name + "' tag");
    }
    info->storage = tag;
    info->type = types_.addPayloadEnum(info, tag);
    for (const EnumMember* member : members) {
        if (info->member(member->name) != nullptr) {
            error(member->nameRange, "sema.redeclared", "'" + info->name + "' already has a member '" + member->name + "'");
            continue;
        }
        if (member->value != nullptr) {
            error(member->value, "sema.payloadEnumValue",
                  "'" + info->name + "' isn't an ordinal enum (its member '" + firstPayload->name +
                      "' carries a payload), so its members can't be given values");
        }
        EnumMemberInfo memberInfo;
        memberInfo.name = member->name;
        memberInfo.ordinal = static_cast<uint32_t>(info->members.size());
        memberInfo.value = memberInfo.ordinal;
        memberInfo.decl = member;
        if (member->payloadType != nullptr) {
            static const char* const answered[] = {"name", "printString", "hash", "count", "value", "ordinal", "succ", "pred"};
            for (const char* builtIn : answered) {
                if (member->name == builtIn) {
                    error(member->nameRange, "sema.memberNameClash",
                          "'" + member->name + "' carries a payload, so it gets the query 't " + member->name +
                              "', but every payload enum already answers '" + member->name + "'; rename the member");
                }
            }
            const Type* payload = resolveType(member->payloadType);
            requireValueType(member->payloadType, payload);
            if (rejectBareBlock(member->payloadType, payload, "a payload")) {
                payload = types_.error();
            }
            if (payload != types_.error() && payload->pending) {
                error(member->payloadType, "sema.invalidElementType",
                      "a payload's container needs its element type written, such as 'array of: int32'");
                payload = types_.error();
            }
            memberInfo.payload = payload;
        }
        info->members.push_back(memberInfo);
    }
}

namespace {

// The record or payload enum whose bytes `type` holds inline, if any.
std::pair<RecordInfo*, EnumInfo*> heldByValue(const Type* type)
{
    type = canonical(type);
    while (type != nullptr && (type->kind == TypeKind::optional || type->kind == TypeKind::fixedArray)) {
        type = canonical(type->inner);
    }
    if (type != nullptr && type->kind == TypeKind::record) {
        return {type->record, nullptr};
    }
    if (type != nullptr && type->kind == TypeKind::payloadEnum) {
        return {nullptr, type->enumInfo};
    }
    return {nullptr, nullptr};
}

struct ValueType {
    RecordInfo* record = nullptr;
    EnumInfo* info = nullptr;
    size_t next = 0;
    int depth = 1;
    uint64_t parts = 0;

    const void* key() const { return record != nullptr ? static_cast<const void*>(record) : info; }
    size_t count() const { return record != nullptr ? record->fields.size() : info->members.size(); }
    const Type*& held() const { return record != nullptr ? record->fields[next].type : info->members[next].payload; }
    const Origin& origin() const { return record != nullptr ? record->origin : info->origin; }
    const Node* site() const { return record != nullptr ? record->fields[next].decl->type : info->members[next].decl->payloadType; }
    std::string place() const
    {
        return record != nullptr ? typeName(record->type) + "." + record->fields[next].name : info->name + " " + info->members[next].name;
    }
    // A field inherited from another record is that record's to report.
    bool reports() const
    {
        if (record == nullptr) {
            return info->origin.module == nullptr;
        }
        const std::vector<Node*>& own = record->decl->fields;
        return record->origin.module == nullptr && std::find(own.begin(), own.end(), record->fields[next].decl) != own.end();
    }
};

constexpr int kMaxValueDepth = 256;
constexpr uint64_t kMaxValueParts = 65536;

}

// Records and payload enums are stored inline, so one that holds itself by value (directly, or
// through an optional, a tuple, a fixed array, a record or a payload enum) would be infinitely
// large. The walks over what a type holds rely on these limits.
void Analyzer::checkValueTypes(bool withRecords)
{
    std::unordered_map<const void*, std::pair<int, uint64_t>> done;
    std::unordered_map<const void*, size_t> open;
    std::vector<ValueType> stack;
    auto enter = [&](RecordInfo* record, EnumInfo* info) {
        ValueType entered;
        entered.record = record;
        entered.info = info;
        if (done.count(entered.key()) == 0) {
            open[entered.key()] = stack.size();
            stack.push_back(entered);
        }
    };
    auto breakCycle = [&](size_t first) {
        size_t target = first;
        while (target < stack.size() && stack[target].info == nullptr) {
            ++target;
        }
        if (target == stack.size()) {
            target = first;
            while (stack[target].record->isTuple) {
                ++target;
            }
        }
        std::string path = stack[target].place();
        size_t length = stack.size() - first;
        for (size_t i = 1; i < length; ++i) {
            path += " -> " + stack[first + (target - first + i) % length].place();
        }
        const ValueType& holder = stack[target];
        LookupScope scope(*this, holder.origin());
        if (holder.info != nullptr) {
            const std::string& name = holder.info->name;
            error(holder.site(), "sema.recursiveEnum",
                  "'" + holder.info->name + "' would contain itself (" + path +
                      "), so it would be infinitely large; hold the inner one through a class field or a container such as "
                      "'array of: " + (copyOf(holder.info->type) != nullptr ? "[" + name + "]" : name) + "'");
        }
        else {
            error(holder.site(), "sema.recursiveRecord",
                  "record '" + holder.record->name + "' contains itself (" + path +
                      "), so it would be infinitely large; hold the inner one through an optional pointer, '[pointer to: " + holder.record->name + "]?'");
        }
        holder.held() = types_.error();
        while (stack.size() > target + 1) {
            open.erase(stack.back().key());
            stack.pop_back();
        }
    };
    auto walk = [&] {
        while (!stack.empty()) {
            ValueType& holder = stack.back();
            if (holder.next == holder.count()) {
                done[holder.key()] = {holder.depth, holder.parts};
                open.erase(holder.key());
                stack.pop_back();
                continue;
            }
            auto [record, info] = heldByValue(holder.held());
            const void* key = record != nullptr ? static_cast<const void*>(record) : info;
            if (key == nullptr) {
                ++holder.parts;
                ++holder.next;
                continue;
            }
            if (auto cycle = open.find(key); cycle != open.end()) {
                breakCycle(cycle->second);
                continue;
            }
            auto known = done.find(key);
            if (known == done.end()) {
                enter(record, info);
                continue;
            }
            int depth = std::max(holder.depth, known->second.first + 1);
            uint64_t parts = holder.parts + known->second.second + 1;
            bool isTuple = holder.record != nullptr && holder.record->isTuple;
            if (!isTuple && (depth > kMaxValueDepth || parts > kMaxValueParts)) {
                if (holder.reports()) {
                    LookupScope scope(*this, holder.origin());
                    error(holder.site(), "sema.typeTooLarge",
                          "'" + (holder.record != nullptr ? holder.record->name : holder.info->name) + "' would hold " +
                              (depth > kMaxValueDepth ? "values nested more than " + std::to_string(kMaxValueDepth) + " levels deep"
                                                      : "more than " + std::to_string(kMaxValueParts) + " separate values") +
                              "; hold part of it through a class or a container");
                }
                holder.held() = types_.error();
                continue;
            }
            holder.depth = depth;
            holder.parts = std::min(parts, kMaxValueParts + 1);
            ++holder.next;
        }
    };
    for (const auto& info : model_.enums) {
        if (info->hasPayloads) {
            enter(nullptr, info.get());
            walk();
        }
    }
    if (!withRecords) {
        return;
    }
    for (const auto& record : model_.records) {
        enter(record.get(), nullptr);
        walk();
    }
    for (const auto& record : model_.records) {
        ValueType at;
        at.record = record.get();
        for (; at.next < at.count(); ++at.next) {
            const Type* type = at.held();
            // One that starts with a blank is checked again with what fills it in.
            if (isPayloadEnum(canonical(type)) && !hasZeroValue(type) && blankWithoutDefault(type) == nullptr) {
                if (at.reports()) {
                    LookupScope scope(*this, at.origin());
                    error(at.site(), "sema.invalidElementType", "records start zero-filled, and " + noDefaultReason(type));
                }
                at.held() = types_.error();
            }
        }
    }
    for (const auto& info : model_.enums) {
        if (!info->hasPayloads || info->origin.module != nullptr) {
            continue;
        }
        for (EnumMemberInfo& member : info->members) {
            if (member.payload != nullptr && member.payload != types_.error() && alignmentOf(member.payload) > 16) {
                LookupScope scope(*this, info->origin);
                unsupported(member.decl->payloadType, "a payload aligned to more than 16 bytes", "a later phase");
                member.payload = types_.error();
            }
        }
    }
}

// ---------------------------------------------------------------------------
// limits

void Analyzer::reportTooDeep(SourceRange range)
{
    if (tooDeepReported_) {
        return;
    }
    tooDeepReported_ = true;
    error(range, "sema.tooDeep",
          "checking this takes more than " + std::to_string(kMaxDepth) +
              " nested steps, through expressions and declarations that use each other; split the expression up, or break up the chain");
}

void Analyzer::checkLongChains()
{
    // In levels of the syntax tree, summed along the chain. Shorter chains keep their order.
    constexpr int longChain = 500;
    struct Item {
        MessageInfo* message = nullptr;
        ConstantInfo* constant = nullptr;
        size_t name = 0;
        std::vector<size_t> uses;   // names
        size_t next = 0;
        int own = 0;
        int height = 0;
        bool entered = false;
    };
    // Every declaration of one name. A use of the name counts as a use of them all, and is
    // answered from here: a link for each pair is too many when each class has the message.
    struct Name {
        std::vector<size_t> items;
        size_t entered = 0;   // all before it are
        int height = 0;       // the highest of them
    };
    std::vector<Item> items;
    std::vector<Name> names;
    std::unordered_map<std::string, size_t> named;
    auto addItem = [&](const std::string& name) -> Item& {
        const size_t index = named.try_emplace(name, names.size()).first->second;
        if (index == names.size()) {
            names.emplace_back();
        }
        names[index].items.push_back(items.size());
        Item& item = items.emplace_back();
        item.name = index;
        return item;
    };
    for (const auto& message : model_.messages) {
        if (message->decl != nullptr && message->decl->body != nullptr && !message->imported) {
            addItem(message->selector).message = message.get();
        }
    }
    for (const auto& constant : model_.constants) {
        addItem(constant->name).constant = constant.get();
    }
    auto checkItem = [&](Item& item) {
        if (item.message != nullptr) {
            ensureChecked(item.message);
        }
        else {
            checkConstant(item.constant);
        }
        item.height = 0;
    };
    auto raise = [&](Item& item, int height) {
        item.height = std::max(item.height, height);
        names[item.name].height = std::max(names[item.name].height, item.height);
    };
    auto findUses = [&](Item& item) {
        std::unordered_set<size_t> seen;
        std::vector<std::pair<const Node*, int>> pending;
        pending.push_back({item.message != nullptr ? static_cast<const Node*>(item.message->decl->body) : item.constant->value, 1});
        while (!pending.empty()) {
            auto [node, level] = pending.back();
            pending.pop_back();
            if (node == nullptr) {
                continue;
            }
            item.own = std::max(item.own, level);
            const std::string* name = nullptr;
            if (auto identifier = nodeCast<Identifier>(node)) {
                name = &identifier->name;
            }
            else if (auto access = nodeCast<FieldAccess>(node)) {
                name = &access->field;
            }
            else if (auto unary = nodeCast<UnarySend>(node)) {
                name = &unary->selector;
            }
            else if (auto binary = nodeCast<BinarySend>(node)) {
                name = &binary->selector;
            }
            else if (auto keyword = nodeCast<KeywordSend>(node)) {
                name = &keyword->selector;
            }
            auto found = name != nullptr ? named.find(*name) : named.end();
            if (found != named.end() && seen.insert(found->second).second) {
                item.uses.push_back(found->second);
            }
            for (const ast::ChildRef& child : ast::childrenOf(node)) {
                pending.push_back({child.node, level + 1});
            }
        }
    };
    for (size_t root = 0; root < items.size(); ++root) {
        std::vector<size_t> stack;
        if (!items[root].entered) {
            stack.push_back(root);
        }
        while (!stack.empty()) {
            Item& item = items[stack.back()];
            if (!item.entered) {
                item.entered = true;
                findUses(item);
            }
            if (item.next < item.uses.size()) {
                Name& used = names[item.uses[item.next]];
                while (used.entered < used.items.size() && items[used.items[used.entered]].entered) {
                    ++used.entered;
                }
                if (used.entered < used.items.size()) {
                    stack.push_back(used.items[used.entered]);
                    continue;
                }
                if (used.height > 0 && used.height + item.own >= longChain) {
                    used.height = 0;
                    for (size_t index : used.items) {
                        Item& each = items[index];
                        if (each.height > 0 && each.height + item.own >= longChain) {
                            checkItem(each);
                        }
                        used.height = std::max(used.height, each.height);
                    }
                }
                raise(item, used.height);
                ++item.next;
                continue;
            }
            raise(item, item.height + item.own);
            stack.pop_back();
        }
    }
}

// ---------------------------------------------------------------------------
// named types and subranges

void Analyzer::declareNamedType(const TypeAliasDecl* decl)
{
    if (declaredHere(decl->name)) {
        error(decl->nameRange, "sema.redeclared", "'" + decl->name + "' is already declared");
        return;
    }
    auto info = std::make_unique<NamedTypeInfo>();
    info->name = decl->name;
    info->origin = currentOrigin();
    info->decl = decl;
    for (const Attribute* attribute : decl->attributes) {
        if (attribute->name == "alias" && attribute->value == nullptr) {
            info->isAlias = true;
        }
        else if (attribute->name == "noalloc" && attribute->value == nullptr) {
            info->noalloc = true;
        }
        else {
            unsupported(attribute, "the attribute '@[" + attribute->name + "]' on a type", "a later phase");
        }
    }
    model_.namedTypes.push_back(std::move(info));
}

const Type* Analyzer::resolveNamedType(NamedTypeInfo* info)
{
    LookupScope scope(*this, info->origin);
    if (info->type != nullptr) {
        return info->type;
    }
    if (info->resolving) {
        error(info->decl->nameRange, "sema.recursiveType", "type '" + info->name + "' is defined in terms of itself");
        info->type = types_.error();
        return info->type;
    }
    DepthScope depth(*this, info->decl->nameRange);
    if (!depth) {
        info->type = types_.error();
        return info->type;
    }
    info->resolving = true;
    const TypeAliasDecl* decl = info->decl;
    const Type* type = types_.error();
    auto message = nodeCast<TypeMessage>(decl->type);
    if (message != nullptr && message->selector == "to:") {
        type = resolveSubrange(message->receiver, message->arguments[0], decl->storageType, info->name, decl->type);
        if (info->isAlias) {
            error(decl->nameRange, "sema.invalidAttribute", "a subrange is already interchangeable with its base; '@[alias]' doesn't apply");
        }
    }
    else if (auto name = nodeCast<TypeName>(decl->type);
             name != nullptr && name->name == "opaque" && !lookupName("opaque")) {
        // `type HWND := opaque;`: a handle from C, its own type (design §6.9 step 1).
        const Type* base = nullptr;
        if (decl->base != nullptr) {
            base = resolveType(decl->base);
            if (base != types_.error() && !isOpaque(base)) {
                error(decl->base, "sema.invalidBase", "a handle can only inherit another handle, and '" + typeName(base) + "' isn't one");
                base = nullptr;
            }
            else if (base == types_.error()) {
                base = nullptr;
            }
        }
        type = types_.opaque(info->name, base);
        if (info->isAlias) {
            error(decl->nameRange, "sema.invalidAttribute", "an opaque type is its own type, never another name for one; '@[alias]' doesn't apply");
        }
        if (decl->storageType != nullptr) {
            error(decl->storageType, "sema.invalidStorage", "a storage type ('" + info->name + " : T') only applies to subranges");
        }
    }
    else {
        if (decl->storageType != nullptr) {
            error(decl->storageType, "sema.invalidStorage", "a storage type ('" + info->name + " : T') only applies to subranges");
        }
        if (decl->base != nullptr) {
            error(decl->base, "sema.invalidBase", "only a handle ('opaque') names a base type in a 'type' declaration");
        }
        const Type* base = resolveType(decl->type);
        if (base == types_.error() || rejectBareBlock(decl->type, base, "a named type")) {
            type = types_.error();
        }
        else if (info->isAlias) {
            type = base;
        }
        else if (isBlock(base) || isCFunction(base) || (isOptional(base) && (isBlock(base->inner) || isCFunction(base->inner)))) {
            // Blocks and C functions match by shape, so naming one just gives the shape a name.
            info->isAlias = true;
            type = base;
        }
        else if (isNumeric(base) || base == types_.boolType() || base->kind == TypeKind::character) {
            type = types_.distinct(base, info->name);
        }
        else {
            unsupported(decl->type, "a distinct named type of '" + typeName(base) + "' (use '@[alias]', or a record)", "a later phase");
        }
    }
    if (info->noalloc && type != types_.error()) {
        if (isBlock(type) && !type->pending) {
            type = types_.noallocBlock(type);
        }
        else {
            error(decl->nameRange, "sema.invalidAttribute", "'@[noalloc]' on a type applies to a block type, such as '@[noalloc] type Handler := { uint8 };'");
        }
    }
    info->resolving = false;
    info->type = type;
    return type;
}

const Type* Analyzer::resolveSubrange(const Node* lowNode, const Node* highNode, const Node* storageNode, const std::string& name,
                                      const Node* site)
{
    const std::optional<TypeConstant> first = typeConstant(lowNode);
    const std::optional<TypeConstant> last = first ? typeConstant(highNode) : std::nullopt;
    if (!first || !last) {
        return types_.error();
    }
    const Type* lowType = first->type;
    if (lowType != last->type) {
        error(site, "sema.invalidSubrange", "both bounds of a subrange must have the same type");
        return types_.error();
    }
    if (lowType != types_.int64() && !isEnum(lowType)) {
        error(site, "sema.invalidSubrange", "a subrange is of whole numbers or enum members, not '" + typeName(lowType) + "'");
        return types_.error();
    }
    int64_t low = first->value;
    int64_t high = last->value;
    std::string label = name;
    if (!first->isKnown || !last->isKnown) {
        // A block checked on its own: as wide as an array's index may be. Whether the real bounds do shows at the uses.
        constexpr int64_t widest = int64_t(1) << 20;
        if (isEnum(lowType)) {
            low = first->isKnown ? low : 0;
            high = last->isKnown ? high : static_cast<int64_t>(lowType->enumInfo->members.size()) - 1;
        }
        else if (first->isKnown) {
            high = low > INT64_MAX - widest ? INT64_MAX : low + widest - 1;
        }
        else {
            high = last->isKnown ? high : widest / 2 - 1;
            low = high < INT64_MIN + widest ? INT64_MIN : high - widest + 1;
        }
        label = name.empty() ? constantText(lowNode) + " to: " + constantText(highNode) : name;
    }
    if (low > high) {
        error(site, "sema.emptySubrange", "the subrange is empty: its first value is greater than its last");
        return types_.error();
    }
    bool inlineForm = name.empty();
    if (isEnum(lowType)) {
        if (storageNode != nullptr) {
            error(storageNode, "sema.invalidStorage", "an enum subrange uses the enum's storage");
        }
        if (label.empty()) {
            const EnumInfo* info = lowType->enumInfo;
            label = info->name + " " + info->members[static_cast<size_t>(low)].name + " to: " + info->name + " " +
                    info->members[static_cast<size_t>(high)].name;
        }
        return types_.subrange(lowType, low, high, label, inlineForm);
    }
    auto fits = [](int64_t v, const Type* t) {
        return integerFits(v < 0 ? static_cast<uint64_t>(-(v + 1)) + 1 : static_cast<uint64_t>(v), v < 0, t);
    };
    const Type* base = nullptr;
    if (storageNode != nullptr) {
        base = resolveType(storageNode);
        if (!isInteger(base)) {
            if (base != types_.error()) {
                error(storageNode, "sema.invalidStorage", "a subrange's storage must be an integer type, not '" + typeName(base) + "'");
            }
            return types_.error();
        }
        if (!fits(low, base) || !fits(high, base)) {
            error(site, "sema.literalOutOfRange", "the subrange doesn't fit in '" + base->name + "'");
            return types_.error();
        }
    }
    else {
        for (uint32_t bits : {8u, 16u, 32u, 64u}) {
            const Type* candidate = types_.integer(bits, low < 0);
            if (fits(low, candidate) && fits(high, candidate)) {
                base = candidate;
                break;
            }
        }
    }
    if (label.empty()) {
        label = std::to_string(low) + " to: " + std::to_string(high);
    }
    return types_.subrange(base, low, high, label, inlineForm);
}

std::string Analyzer::whyNotKey(const Type* type)
{
    const Type* const base = decay(canonical(type));
    const std::string refusal = "'" + typeName(type) + "' can't be a key";
    if (isBlank(base)) {
        std::string missing;
        for (const std::string& each : lookupCopy_ != nullptr ? missingForKey(lookupCopy_->block, base->name) : std::vector<std::string>{}) {
            missing += (missing.empty() ? "'" : " and '") + each + "'";
        }
        return "'" + base->name + "' can be a key only if 'requires " + base->name + " { … }' lists " + missing;
    }
    if (const FieldInfo* element = isTuple(base) ? uncomparableElement(base) : nullptr) {
        return isBlank(canonical(element->type)) ? whyNotKey(element->type)
                                                 : refusal + ": its element '" + element->name + "' is a '" + typeName(element->type) + "', which has no '='";
    }
    if (const EnumMemberInfo* member = isPayloadEnum(base) ? uncomparablePayload(base) : nullptr) {
        return isBlank(canonical(member->payload)) ? whyNotKey(member->payload)
                                                   : refusal + ": its member '" + member->name + "' carries a '" + typeName(member->payload) + "', which has no '='";
    }
    return refusal + "; use integers, enums, characters, bool, strings, or payload enums and tuples that '=' can compare";
}

// A set of an enum is a mask of at most 64 bits, one for each value.
bool Analyzer::fitsEnumSet(const Node* site, const Type* element)
{
    element = canonical(element);
    if (!isEnum(element)) {
        return true;
    }
    for (const EnumMemberInfo& member : element->enumInfo->members) {
        if (member.value > 63) {
            const std::string name = typeName(element);
            const std::string value = element->isSigned ? std::to_string(signedValue(member.value, element)) : std::to_string(member.value);
            error(site, "sema.enumSetRange",
                  "a set of an enum holds values 0 to 63, and '" + name + " " + member.name + "' is " + value + "; use 'hashtable keys: " + name + " values: bool' instead");
            return false;
        }
    }
    return true;
}

const Type* Analyzer::resolveTypeMessage(const TypeMessage* message, const std::string& name)
{
    auto receiver = nodeCast<TypeName>(message->receiver);
    std::string container = receiver != nullptr ? receiver->name : "";
    bool pointer = (container == "pointer" || container == "volatilePointer") && message->selector == "to:";
    if (message->selector == "to:" && !pointer) {
        return resolveSubrange(message->receiver, message->arguments[0], nullptr, name, message);
    }
    auto element = [&](const Node* node, const char* role) -> const Type* {
        const Type* type = resolveType(node);
        if (type == types_.error()) {
            return type;
        }
        // A block element must have its shape written out ('{ int32 [int32] }', not 'block').
        if (!isValueType(type) || type->kind == TypeKind::blockToInfer || (isBlock(type) && type->pending)) {
            error(node, "sema.invalidElementType", std::string("'") + typeName(type) + "' can't be " + role);
            return types_.error();
        }
        if (type->pending) {
            error(node, "sema.invalidElementType", "write the element type of a nested container in full, such as 'array of: int32'");
            return types_.error();
        }
        return type;
    };
    auto hashable = [&](const Node* node, const Type* type) {
        const bool ok = type == types_.error() || canBeKey(type);
        if (!ok) {
            error(node, "sema.invalidKeyType", whyNotKey(type));
        }
        return ok;
    };
    // A dynamic container's buffer is a heap block, only 16-byte aligned.
    auto inBuffer = [&](const Node* node, const Type* type) {
        return type == types_.error() || fitsHeapAlignment(node, type, "a container's buffer") ? type : types_.error();
    };
    if (container == "array" && message->selector == "of:") {
        const Type* type = inBuffer(message->arguments[0], element(message->arguments[0], "an array element"));
        return type == types_.error() ? type : types_.arrayOf(type);
    }
    if (container == "array" && message->selector == "of:by:") {
        const Type* type = element(message->arguments[0], "an array element");
        const Type* index = resolveType(message->arguments[1]);
        if (type == types_.error() || index == types_.error()) {
            return types_.error();
        }
        if (isBlock(type) || isNonNullWord(type)) {
            error(message->arguments[0], "sema.invalidElementType",
                  "a fixed array's elements start out defaulted, and a " + std::string(isBlock(type) ? "block" : nonNullWordName(type)) +
                      " has no default; use 'array of: " + typeName(type) + "'" + (isNonNullWord(type) ? " or optional ones" : ""));
            return types_.error();
        }
        if (isPayloadEnum(canonical(type)) && !hasZeroValue(type)) {
            error(message->arguments[0], "sema.invalidElementType", "a fixed array's elements start out defaulted, and " + noDefaultReason(type));
            return types_.error();
        }
        uint64_t count = 0;
        if (isEnum(index)) {
            count = index->enumInfo->members.size();
        }
        else if (isSubrange(index)) {
            count = static_cast<uint64_t>(index->high - index->low) + 1;
        }
        else {
            error(message->arguments[1], "sema.invalidIndexType", "a fixed array is indexed by an enum or a subrange such as '[0 to: 511]'");
            return types_.error();
        }
        if (count > (uint64_t(1) << 20)) {
            error(message, "sema.fixedArrayTooLarge", "a fixed array holds at most 1048576 elements; use a plain 'array of:'");
            return types_.error();
        }
        return types_.fixedArrayOf(type, index, count);
    }
    if (container == "dictionary" && message->selector == "of:") {
        const Type* type = inBuffer(message->arguments[0], element(message->arguments[0], "a dictionary value"));
        return type == types_.error() ? type : types_.dictionaryOf(type);
    }
    if (container == "hashtable" && message->selector == "keys:values:") {
        const Type* key = element(message->arguments[0], "a key");
        const Type* value = inBuffer(message->arguments[1], element(message->arguments[1], "a value"));
        if (key == types_.error() || value == types_.error() || !hashable(message->arguments[0], key)) {
            return types_.error();
        }
        return types_.hashtableOf(key, value);
    }
    if (pointer || (container == "slice" && message->selector == "of:")) {
        const Type* pointee = resolveType(message->arguments[0]);
        if (pointee == types_.error()) {
            return pointee;
        }
        const bool isCoreView = container == "slice" && lookupCopy_ != nullptr && model_.isFromCore(Origin{nullptr, false, "", lookupCopy_});
        if (!isPointee(pointee) && !isCoreView) {
            error(message->arguments[0], "sema.invalidPointee",
                  "a pointer or slice points at plain data (numbers, characters, enums, records, fixed arrays, pointers), not a '" +
                      typeName(pointee) + "'; reference-counted values can't be reached through a pointer");
            return types_.error();
        }
        if (container == "slice") {
            return types_.sliceOf(canonical(pointee));
        }
        return types_.pointerTo(canonical(pointee), container == "volatilePointer");
    }
    if (container == "Task" && (message->selector == "of:" || message->selector == "of:fails:" || message->selector == "fails:")) {
        bool hasResult = message->selector != "fails:";
        const Type* result = types_.voidType();
        if (hasResult) {
            result = resolveType(message->arguments[0]);
            if (result == types_.error()) {
                return result;
            }
            if (!isValueType(result) || result->pending) {
                error(message->arguments[0], "sema.invalidElementType", "'" + typeName(result) + "' can't be a task's result");
                return types_.error();
            }
        }
        const Type* failure = nullptr;
        if (message->selector != "of:") {
            const Node* failureNode = message->arguments.back();
            failure = resolveType(failureNode);
            if (failure == types_.error()) {
                return failure;
            }
            if (!isErrorType(failure)) {
                error(failureNode, "sema.invalidFailure",
                      "a '" + typeName(failure) + "' can't be an error; fail with an integer, an enum, a record, a string or an object");
                return types_.error();
            }
            failure = canonical(failure);
        }
        return types_.taskOf(canonical(result), failure);
    }
    if (container == "Class" && message->selector == "of:") {
        const Type* type = resolveType(message->arguments[0]);
        if (type == types_.error()) {
            return type;
        }
        if (!isClass(type) || isSelfType(type) || canonical(type)->classInfo->isProtocol) {
            error(message->arguments[0], "sema.expectedType",
                  isSelfType(type) ? "'Class of:' takes a class by name, not 'Self'"
                  : isClass(type)  ? "'" + typeName(type) + "' is a protocol and has no class object; 'Class of:' takes a class"
                                   : "'Class of:' takes a class, not a '" + typeName(type) + "'");
            return types_.error();
        }
        if (!isClassValue(classValueOf(type))) {
            error(message->arguments[0], "sema.expectedType", "'" + typeName(type) + "' is built in and nothing inherits from it; use the plain 'Class'");
            return types_.error();
        }
        return types_.classOf(type);
    }
    if (container == "port" && message->selector == "of:") {
        const Type* data = resolveType(message->arguments[0]);
        if (data == types_.error()) {
            return data;
        }
        data = canonical(data);
        if (!isInteger(data) || data->isSigned || data->bits > 32 || data->distinctOf != nullptr) {
            error(message->arguments[0], "sema.invalidPortType",
                  "an I/O port moves a uint8, uint16 or uint32 ('in'/'out' have no other widths), not a '" + typeName(data) + "'");
            return types_.error();
        }
        return types_.portOf(data);
    }
    if (container == "set" && message->selector == "of:") {
        const Type* type = element(message->arguments[0], "a set element");
        if (type == types_.error() || !hashable(message->arguments[0], type) || !fitsEnumSet(message->arguments[0], type)) {
            return types_.error();
        }
        return types_.setOf(type);
    }
    if (message->selector == "of:" && genericNamed(container) != nullptr) {
        return fillInGeneric(message);
    }
    error(message, "sema.expectedType",
          "unknown type message '" + message->selector + "'; expected 'array of: T', 'array of: T by: I', 'dictionary of: V', "
          "'hashtable keys: K values: V', 'set of: T', 'pointer to: T', 'volatilePointer to: T', 'slice of: T', 'port of: T', 'Class of: C' or a subrange 'lo to: hi'");
    return types_.error();
}

// ---------------------------------------------------------------------------
// messages to types (`Color red`, `Percent fromValue: n`) and to values

bool Analyzer::constantBits(const Node* node, uint64_t& bits) const
{
    if (auto literal = nodeCast<IntegerLiteral>(node)) {
        bits = literalBits(literal);
        return true;
    }
    if (auto attributed = nodeCast<AttributedExpr>(node)) {
        return constantBits(attributed->expression, bits);
    }
    const SendInfo* send = model_.sendOf(node);
    if (send != nullptr && send->kind == SendKind::constant) {
        bits = send->constant;
        return true;
    }
    return false;
}

const Type* Analyzer::checkMetaUnary(const UnarySend* send, const Type* meta)
{
    const Type* instance = meta->instance;
    const std::string& selector = send->selector;
    auto constant = [&](const Type* type, uint64_t bits) {
        addSend(send, SendKind::constant, selector, type, type);
        model_.sends[send->id].constant = bits;
        return type;
    };
    if (isPayloadEnum(instance)) {
        const EnumInfo* info = instance->enumInfo;
        if (const EnumMemberInfo* member = info->member(selector)) {
            if (member->payload != nullptr) {
                error(send->selectorRange, "sema.missingPayload",
                      "'" + info->name + " " + selector + "' carries a payload of type '" + typeName(member->payload) + "'; write '" + info->name +
                          " " + selector + ": …'");
                return types_.error();
            }
            addSend(send, SendKind::enumConstruct, selector, instance, instance);
            model_.sends[send->id].constant = member->ordinal;
            model_.sends[send->id].enumInfo = info;
            return instance;
        }
        if (selector == "count") {
            return constant(types_.int32(), info->members.size());
        }
        if (selector == "first" || selector == "last") {
            error(send->selectorRange, "sema.notOrdinal", notOrdinalReason(info, "'" + selector + "'"));
            return types_.error();
        }
        error(send->selectorRange, "sema.unknownMember", "'" + info->name + "' has no member '" + selector + "'");
        return types_.error();
    }
    if (isEnum(instance)) {
        const EnumInfo* info = instance->enumInfo;
        if (const EnumMemberInfo* member = info->member(selector)) {
            return constant(instance, member->value);
        }
        if (selector == "first") {
            return constant(instance, info->members.front().value);
        }
        if (selector == "last") {
            return constant(instance, info->members.back().value);
        }
        if (selector == "count") {
            return constant(types_.int32(), info->members.size());
        }
        // Nobody can look up the declaration of a built-in one.
        std::string members;
        for (size_t i = 0; info->isBuiltin() && i < info->members.size(); ++i) {
            members += (i == 0 ? "; it has " : i + 1 == info->members.size() ? " and " : ", ") + info->members[i].name;
        }
        error(send->selectorRange, "sema.unknownMember",
              "'" + info->name + "' has no member '" + selector + "'" +
                  (members.empty() ? " (members are always qualified: '" + info->name + " " + info->members.front().name + "')" : members));
        return types_.error();
    }
    if (isSubrange(instance)) {
        bool ordinal = isEnum(instance->inner);
        auto bits = [&](int64_t position) {
            return ordinal ? instance->enumInfo->members[static_cast<size_t>(position)].value : static_cast<uint64_t>(position);
        };
        if (selector == "first") {
            return constant(instance, bits(instance->low));
        }
        if (selector == "last") {
            return constant(instance, bits(instance->high));
        }
        if (selector == "count" || selector == "size") {
            return constant(types_.int64(), static_cast<uint64_t>(instance->high - instance->low) + 1);
        }
    }
    return nullptr;
}

const Type* Analyzer::checkMetaKeyword(const KeywordSend* send, const Type* meta, const Type* expected)
{
    (void)expected;
    const Type* instance = canonical(meta->instance);
    const std::string& selector = send->selector;
    if (isString(instance) || (instance != nullptr && instance->kind == TypeKind::character)) {
        return checkStringKeyword(send, meta, expected);
    }
    const std::string word = dottedName(send->receiver);
    if (isTypeWord(word) && (selector.rfind("of:", 0) == 0 || selector.rfind("keys:", 0) == 0)) {
        const std::string example = word == "hashtable" ? "hashtable keys: … values: …" : word + " of: …";
        error(send->range, "sema.genericArguments", "in an expression, a type such as '" + example + "' goes in parentheses: '(" + example + ")'", parenthesize(send));
        return types_.error();
    }
    if (isPayloadEnum(instance)) {
        const EnumInfo* info = instance->enumInfo;
        const EnumMemberInfo* member = send->arguments.size() == 1 ? info->member(selector.substr(0, selector.size() - 1)) : nullptr;
        if (member == nullptr) {
            for (const Node* argument : send->arguments) {
                check(argument, nullptr);
            }
            if (selector == "fromValue:") {
                error(send->partRanges.front(), "sema.notOrdinal", notOrdinalReason(info, "'fromValue:'"));
            }
            else {
                error(send->partRanges.front(), "sema.unknownMember", "'" + info->name + "' has no member '" + selector + "'");
            }
            return types_.error();
        }
        if (member->payload == nullptr) {
            check(send->arguments[0], nullptr);
            error(send->partRanges.front(), "sema.unexpectedPayload",
                  "'" + info->name + " " + member->name + "' carries no payload; write '" + info->name + " " + member->name + "'");
            return types_.error();
        }
        checkArgument(send->arguments[0], member->payload);
        addSend(send, SendKind::enumConstruct, selector, member->payload, instance);
        model_.sends[send->id].constant = member->ordinal;
        model_.sends[send->id].enumInfo = info;
        return instance;
    }
    if (selector == "fromValue:") {
        const Node* argument = send->arguments[0];
        if (isEnum(instance) || (isSubrange(instance) && isEnum(instance->inner))) {
            const Type* storage = instance->enumInfo->storage;
            checkArgument(argument, storage);
            const Type* result = types_.optionalOf(instance);
            addSend(send, SendKind::enumFromValue, selector, instance, result);
            model_.sends[send->id].enumInfo = instance->enumInfo;
            return result;
        }
        if (isSubrange(instance)) {
            const Type* value = check(argument, instance->inner);
            if (value != types_.error() && !isInteger(decay(value))) {
                error(argument, "sema.typeMismatch", "'fromValue:' takes an integer, not '" + typeName(value) + "'");
                return types_.error();
            }
            const Type* result = types_.optionalOf(instance);
            addSend(send, SendKind::subrangeFromValue, selector, decay(value), result);
            return result;
        }
        if (bool code = instance != nullptr && instance->kind == TypeKind::cFunction; code || isOpaque(instance)) {
            // A handle or a C function from a number (`HWND fromValue: 0xFFFF`): nil for 0.
            requireUnsafe(send, "making '" + typeName(instance) + "' from a number", code ? "can call any address" : "can forge a handle");
            checkArgument(argument, types_.integer(64, false));
            const Type* result = types_.optionalOf(instance);
            addSend(send, SendKind::opaqueFromValue, selector, types_.integer(64, false), result);
            return result;
        }
        if (instance != nullptr && instance->distinctOf != nullptr) {
            checkArgument(argument, instance->distinctOf);
            addSend(send, SendKind::distinctFromValue, selector, instance->distinctOf, instance);
            return instance;
        }
        if (isBitSet(instance)) {
            const Type* raw = types_.integer(instance->bits, false);
            checkArgument(argument, raw);
            const Type* result = types_.optionalOf(instance);
            addSend(send, SendKind::bitSetFromValue, selector, instance, result);
            return result;
        }
    }
    if (selector == "do:" && isPayloadEnum(instance)) {
        check(send->arguments[0], nullptr);
        error(send->partRanges.front(), "sema.notOrdinal", notOrdinalReason(instance->enumInfo, "'do:'"));
        return types_.error();
    }
    if (selector == "do:" && (isEnum(instance) || isSubrange(instance))) {
        if (!checkInlinedEach(send, send->arguments[0], "do:", instance, true)) {
            return types_.error();
        }
        addSend(send, SendKind::inlineEnumDo, selector, instance, types_.voidType());
        return types_.voidType();
    }
    return nullptr;
}

std::string Analyzer::notOrdinalReason(const EnumInfo* info, const std::string& what) const
{
    std::string carrier;
    for (const EnumMemberInfo& member : info->members) {
        if (member.payload != nullptr) {
            carrier = member.name;
            break;
        }
    }
    return "'" + info->name + "' isn't an ordinal enum (its member '" + carrier + "' carries a payload), so it has no " + what;
}

bool Analyzer::needsFirstValue(const Type* type)
{
    const Type* shape = canonical(type);
    return isTask(shape) || isRuntimeHandle(shape) ||
           ((isPayloadEnum(shape) || shape->kind == TypeKind::fixedArray || isTuple(shape)) && !hasZeroValue(shape));
}

const Type* Analyzer::withOptionalParts(const Type* type)
{
    const Type* shape = canonical(type);
    if (hasZeroValue(shape)) {
        return type;
    }
    if (shape->kind == TypeKind::fixedArray) {
        return types_.fixedArrayOf(withOptionalParts(shape->inner), shape->key, shape->count);
    }
    if (isTuple(shape)) {
        std::vector<TupleElement> elements = tupleElements(shape);
        for (TupleElement& element : elements) {
            element.type = withOptionalParts(element.type);
        }
        return types_.tupleOf(elements);
    }
    return types_.optionalOf(type);
}

std::string Analyzer::noDefaultReason(const Type* type)
{
    if (isTask(type) || isRuntimeHandle(type)) {
        return "a '" + typeName(type) + "' has no default; to start with nil, declare it '" + typeName(withOptionalParts(type)) + "'";
    }
    if (!isPayloadEnum(canonical(type))) {
        const Type* part = canonical(type);
        while (part->kind == TypeKind::fixedArray || isTuple(part)) {
            if (part->kind == TypeKind::fixedArray) {
                part = part->inner;
            }
            else {
                const auto& fields = part->record->fields;
                part = std::find_if(fields.begin(), fields.end(), [](const FieldInfo& field) { return !hasZeroValue(field.type); })->type;
            }
            part = canonical(part);
        }
        return "'" + typeName(type) + "' has no default, since nothing makes the '" + typeName(part) + "' it holds; to start with nil there, declare it '" +
               typeName(withOptionalParts(type)) + "'";
    }
    // A payload enum's default is its first member with a zero payload, so it has none when that
    // payload can't be zero (§3.7).
    const EnumInfo* info = canonical(type)->enumInfo;
    const EnumMemberInfo& first = info->members.front();
    return "'" + info->name + "' has no default: its first member '" + first.name + "' carries a '" + typeName(first.payload) +
           "', which has none; put a payload-less member first";
}

const Type* Analyzer::checkValueUnary(const UnarySend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    if (selector == "hash" && builtinMessage(receiver, false, selector) != nullptr) {
        addSend(send, SendKind::hashValue, selector, receiver, types_.integer(64, false));
        return types_.integer(64, false);
    }
    if (isPayloadEnum(receiver) && (selector == "value" || selector == "ordinal" || selector == "succ" || selector == "pred" || selector == "incr" || selector == "decr")) {
        error(send->selectorRange, "sema.notOrdinal", notOrdinalReason(receiver->enumInfo, "'" + selector + "'"));
        return types_.error();
    }
    if (isPayloadEnum(receiver) && selector == "name") {
        addSend(send, SendKind::enumName, selector, receiver, types_.string());
        model_.sends[send->id].enumInfo = receiver->enumInfo;
        return types_.string();
    }
    if (isPayloadEnum(receiver)) {
        const EnumMemberInfo* member = receiver->enumInfo->member(selector);
        if (member != nullptr && member->payload != nullptr && member->payload != types_.error()) {
            const Type* result = types_.optionalOf(member->payload);
            addSend(send, SendKind::enumQuery, selector, receiver, result);
            model_.sends[send->id].constant = member->ordinal;
            model_.sends[send->id].enumInfo = receiver->enumInfo;
            return result;
        }
        if (member != nullptr && member->payload == nullptr) {
            error(send->selectorRange, "sema.unknownMessage",
                  "'" + selector + "' carries no payload, so there's no query 't " + selector + "'; use 't is: " + receiver->enumInfo->name + " " +
                      selector + "'");
            return types_.error();
        }
    }
    if (isOrdinal(receiver)) {
        const EnumInfo* info = receiver->enumInfo;
        SendKind kind = SendKind::constant;
        const Type* result = nullptr;
        if (selector == "value") {
            kind = SendKind::enumValue;
            result = info->storage;
        }
        else if (selector == "ordinal") {
            kind = SendKind::enumOrdinal;
            result = types_.int32();
        }
        else if (selector == "succ" || selector == "pred") {
            kind = selector == "succ" ? SendKind::enumSucc : SendKind::enumPred;
            result = receiver;
        }
        else if (selector == "name") {
            kind = SendKind::enumName;
            result = types_.string();
        }
        if (result != nullptr) {
            addSend(send, kind, selector, receiver, result);
            model_.sends[send->id].enumInfo = info;
            return result;
        }
        return nullptr;
    }
    if (receiver->distinctOf != nullptr && selector == "value") {
        addSend(send, SendKind::distinctValue, selector, receiver, receiver->distinctOf);
        return receiver->distinctOf;
    }
    if (isOpaque(receiver) && selector == "value") {
        addSend(send, SendKind::opaqueValue, selector, receiver, types_.integer(64, false));
        return types_.integer(64, false);
    }
    if (isSubrange(receiver) && selector == "value") {
        addSend(send, SendKind::distinctValue, selector, receiver, receiver->inner);
        return receiver->inner;
    }
    if (isBitSet(receiver)) {
        if (selector == "count") {
            addSend(send, SendKind::bitSetCount, selector, receiver, types_.int32());
            return types_.int32();
        }
        if (selector == "value") {
            const Type* raw = types_.integer(receiver->bits, false);
            addSend(send, SendKind::bitSetValue, selector, receiver, raw);
            return raw;
        }
        if (selector == "isEmpty") {
            addSend(send, SendKind::bitSetIsEmpty, selector, receiver, types_.boolType());
            return types_.boolType();
        }
    }
    return nullptr;
}

bool Analyzer::isAssignableTarget(const Node* node) const
{
    if (namesThreadLocal(node)) {
        return true;
    }
    if (auto identifier = nodeCast<Identifier>(node)) {
        if (auto field = model_.selfFieldRefs.find(identifier->id); field != model_.selfFieldRefs.end()) {
            const LocalInfo* self = valueSelf(identifier);
            return self == nullptr || !self->readOnly;
        }
        const LocalInfo* local = model_.localOf(identifier);
        return local != nullptr && !local->readOnly;
    }
    if (node->kind == NodeKind::selfExpr) {
        const LocalInfo* self = valueSelf(node);
        return self != nullptr && !self->readOnly;
    }
    if (auto access = nodeCast<FieldAccess>(node)) {
        if (isClass(model_.typeOf(access->receiver))) {
            return true;
        }
        const LocalInfo* root = rootLocal(access);
        return (root != nullptr && !root->readOnly) || rootsAtObjectField(access);
    }
    if (auto keyword = nodeCast<KeywordSend>(node); keyword != nullptr && keyword->selector == "at:") {
        const Type* type = model_.typeOf(keyword->receiver);
        return type != nullptr && canonical(type)->kind == TypeKind::fixedArray && isAssignableTarget(keyword->receiver);
    }
    return false;
}

const Type* Analyzer::checkValueKeyword(const KeywordSend* send, const Type* receiver, const Type* expected)
{
    (void)expected;
    const std::string& selector = send->selector;
    if (isBitSet(receiver)) {
        const Type* element = receiver->inner;
        if (selector == "includes:") {
            checkArgument(send->arguments[0], element);
            addSend(send, SendKind::bitSetIncludes, selector, receiver, types_.boolType());
            return types_.boolType();
        }
        if (selector == "add:" || selector == "remove:") {
            checkArgument(send->arguments[0], element);
            checkChangedContainer(send->receiver, selector, "set");
            addSend(send, SendKind::bitSetMutate, selector, receiver, types_.voidType());
            return types_.voidType();
        }
    }
    if (isPayloadEnum(receiver) && selector == "is:") {
        const EnumMemberInfo* member = payloadEnumMember(send->arguments[0], receiver, false);
        if (member == nullptr) {
            return types_.error();
        }
        addSend(send, SendKind::enumIs, selector, receiver, types_.boolType());
        model_.sends[send->id].constant = member->ordinal;
        model_.sends[send->id].enumInfo = receiver->enumInfo;
        return types_.boolType();
    }
    if (isOrdinal(receiver) && selector == "to:") {
        check(send->arguments[0], nullptr);
        error(send, "sema.intervalOutsideFor", "an interval 'a to: b' can only be the iterable of a 'for' loop for now");
        return types_.error();
    }
    return nullptr;
}

const Type* Analyzer::checkBitSetBinary(const BinarySend* send, const Type* left)
{
    const std::string& op = send->selector;
    const Type* right = check(send->argument, left);
    if (right == types_.error()) {
        return types_.error();
    }
    if (canonical(right) != canonical(left)) {
        error(send, "sema.typeMismatch", "'" + op + "' needs two '" + typeName(left) + "' values, not '" + typeName(right) + "'");
        return types_.error();
    }
    if (op == "+" || op == "-" || op == "*") {
        addSend(send, SendKind::bitSetOp, op, left, left);
        return left;
    }
    if (op == "=" || op == "<>") {
        addSend(send, SendKind::comparison, op, left, types_.boolType());
        return types_.boolType();
    }
    error(send->selectorRange, "sema.unknownMessage",
          "sets support '+' (union), '-' (difference), '*' (intersection), '=' and '<>', not '" + op + "'");
    return types_.error();
}

// Same member and equal payloads (proposals §3.8); there's no ordering.
const Type* Analyzer::checkPayloadEnumBinary(const BinarySend* send, const Type* left)
{
    const std::string& op = send->selector;
    const Type* right = check(send->argument, left);
    if (right == types_.error()) {
        return types_.error();
    }
    if (op != "=" && op != "<>") {
        error(send->selectorRange, "sema.unknownMessage",
              "'" + typeName(left) + "' values compare only with '=' and '<>'; a payload enum has no ordering");
        return types_.error();
    }
    if (canonical(right) != left) {
        error(send, "sema.typeMismatch", "'" + op + "' needs two '" + typeName(left) + "' values, not '" + typeName(right) + "'");
        return types_.error();
    }
    if (const EnumMemberInfo* member = uncomparablePayload(left)) {
        error(send->selectorRange, "sema.notComparable",
              "'" + typeName(left) + "' values can't be compared: its member '" + member->name + "' carries a '" + typeName(member->payload) +
                  "', which has no '='");
        return types_.error();
    }
    addSend(send, SendKind::comparison, op, left, types_.boolType());
    return types_.boolType();
}

const Type* Analyzer::checkOptionalComparison(const BinarySend* send, const Type* left)
{
    return checkReferenceComparison(send, left);
}

// ---------------------------------------------------------------------------
// array literals as enum sets (other literals are in analyzerContainers.cpp)

const Type* Analyzer::checkOrdinalIterable(const Node* iterable)
{
    if (auto identifier = nodeCast<Identifier>(iterable)) {
        if (lookupLocal(identifier->name) != nullptr || selfField(identifier->name) != nullptr || (lookupName(identifier->name) && !lookupName(identifier->name).isType())) {
            return nullptr;
        }
        const Type* meta = check(iterable, nullptr);
        if (meta->kind == TypeKind::meta && meta->instance != nullptr && (isEnum(meta->instance) || isSubrange(meta->instance))) {
            addSend(iterable, SendKind::enumRange, "", meta->instance, meta->instance);
            return meta->instance;
        }
        if (meta->kind == TypeKind::meta && isPayloadEnum(meta->instance)) {
            error(iterable, "sema.notOrdinal", notOrdinalReason(meta->instance->enumInfo, "members to loop over"));
            return types_.error();
        }
        if (meta != types_.error()) {
            error(iterable, "sema.notIterable", "'" + typeName(meta) + "' can't be iterated; use an enum, a subrange or 'a to: b'");
        }
        return types_.error();
    }
    return nullptr;
}

bool Analyzer::isCheckedConversion(const Type* from, const Type* to) const
{
    from = canonical(from);
    to = canonical(to);
    if (!isSubrange(to) || from == nullptr) {
        return false;
    }
    if (isInteger(to->inner)) {
        return isInteger(decay(from));
    }
    return decay(from) == to->inner;
}

// `case` over an enum, an enum subrange or an integer subrange: every value can
// be listed, so without `else` every one must be covered.
void Analyzer::checkEnumCase(const CaseStmt* statement, const Type* subject)
{
    const Type* base = decay(subject);
    bool ordinal = isEnum(base);
    const EnumInfo* info = ordinal ? base->enumInfo : nullptr;
    int64_t domainLow = isSubrange(subject) ? subject->low : 0;
    int64_t domainHigh = isSubrange(subject) ? subject->high : static_cast<int64_t>(info->members.size()) - 1;
    std::vector<std::pair<int64_t, int64_t>> covered;

    // A label's position: the ordinal for enums, the value for integer subranges.
    auto position = [&](const Node* label, int64_t& out) {
        const Type* type = check(label, ordinal ? base : subject);
        if (type == types_.error()) {
            return false;
        }
        uint64_t bits = 0;
        if (!constantBits(label, bits)) {
            error(label, "sema.caseLabelNotConstant",
                  ordinal ? "case labels must be members such as '" + info->name + " " + info->members.front().name + "' or ranges"
                          : "case labels must be integer literals or ranges such as '(1 to: 9)'");
            return false;
        }
        if (ordinal) {
            if (decay(type) != base) {
                error(label, "sema.typeMismatch", "this label is a '" + typeName(type) + "', but the case is over '" + typeName(subject) + "'");
                return false;
            }
            const EnumMemberInfo* member = info->memberWithValue(bits);
            out = member != nullptr ? member->ordinal : 0;
        }
        else {
            out = signedValue(bits, base);
        }
        if (out < domainLow || out > domainHigh) {
            error(label, "sema.caseLabelOutOfRange", "this label is outside '" + typeName(subject) + "'");
            return false;
        }
        return true;
    };
    auto toBits = [&](int64_t p) {
        return ordinal ? info->members[static_cast<size_t>(p)].value : static_cast<uint64_t>(p);
    };
    const std::optional<Decided> decided = decidedValue(statement->subject);
    const CaseEntry* taken = nullptr;

    for (const Node* node : statement->entries) {
        auto entry = nodeCast<CaseEntry>(node);
        if (entry == nullptr) {
            continue;
        }
        std::vector<CaseRange> ranges;
        for (const Node* label : entry->labels) {
            int64_t low = 0;
            int64_t high = 0;
            auto interval = nodeCast<KeywordSend>(label);
            if (interval != nullptr && interval->selector == "to:") {
                if (!position(interval->receiver, low) || !position(interval->arguments[0], high)) {
                    continue;
                }
                if (low > high) {
                    error(label, "sema.emptyCaseRange", "the case range is empty: its first value is greater than its last");
                    continue;
                }
                remember(interval, subject);
            }
            else {
                if (!position(label, low)) {
                    continue;
                }
                high = low;
            }
            bool clash = false;
            for (const auto& [a, b] : covered) {
                clash = clash || (low <= b && a <= high);
            }
            if (clash) {
                error(label, "sema.overlappingCaseLabels", "this case label overlaps an earlier one");
                continue;
            }
            covered.push_back({low, high});
            if (decided && low <= decided->value && decided->value <= high) {
                taken = entry;
            }
            if (ordinal) {
                for (int64_t p = low; p <= high; ++p) {
                    ranges.push_back({toBits(p), toBits(p)});
                }
            }
            else {
                ranges.push_back({toBits(low), toBits(high)});
            }
        }
        model_.caseRanges[entry->id] = ranges;
        auto body = nodeCast<BlockLiteral>(entry->body);
        if (body != nullptr) {
            if (!body->params.empty()) {
                error(body->params.front(), "sema.invalidCaseBinding", "a case entry doesn't bind a value; use the subject itself");
            }
            UnusedSide side(*this, body, decided && taken != entry, statement->subject);
            beginBranch();
            pushScope(&body->statements);
            checkCaseBody(statement, body->statements);
            popScope();
        }
    }

    std::sort(covered.begin(), covered.end());
    std::vector<std::string> missing;
    int64_t next = domainLow;
    bool complete = true;
    for (const auto& [low, high] : covered) {
        if (low > next) {
            complete = false;
            for (int64_t p = next; p < low && ordinal && missing.size() < 5; ++p) {
                missing.push_back(info->members[static_cast<size_t>(p)].name);
            }
        }
        next = std::max(next, high + 1);
    }
    if (next <= domainHigh) {
        complete = false;
        for (int64_t p = next; p <= domainHigh && ordinal && missing.size() < 5; ++p) {
            missing.push_back(info->members[static_cast<size_t>(p)].name);
        }
    }
    if (complete) {
        model_.exhaustiveCases.insert(statement->id);
    }
    if (decided) {
        model_.decidedCases[statement->id] = taken;
    }
    if (statement->elseBody != nullptr) {
        UnusedSide side(*this, statement->elseBody, taken != nullptr, statement->subject);
        beginBranch();
        checkCaseElse(statement);
    }
    else if (!complete) {
        std::string list;
        for (const std::string& name : missing) {
            list += (list.empty() ? "" : ", ") + name;
        }
        error(statement, "sema.caseNotExhaustive",
              "this 'case' doesn't cover every value of '" + typeName(subject) + "'" +
                  (list.empty() ? std::string() : " (missing: " + list + ")") + "; add the missing labels or an 'else'");
    }
}

// `Token number` naming a member without building a value: valid only as a case label and as
// the argument of `is:`.
const EnumMemberInfo* Analyzer::payloadEnumMember(const Node* node, const Type* enumType, bool caseLabel)
{
    const EnumInfo* info = enumType->enumInfo;
    std::string where = caseLabel ? "a case label" : "the argument of 'is:'";
    std::string example = "'" + info->name + " " + info->members.front().name + "'";
    auto unary = nodeCast<UnarySend>(node);
    if (unary == nullptr) {
        const Type* type = check(node, nullptr);
        if (type != types_.error()) {
            error(node, caseLabel ? "sema.caseLabelNotConstant" : "sema.typeMismatch",
                  where + " must name a member, such as " + example + ", without a payload");
        }
        return nullptr;
    }
    const Type* meta = check(unary->receiver, nullptr);
    if (meta == types_.error()) {
        return nullptr;
    }
    if (meta->kind != TypeKind::meta || canonical(meta->instance) != enumType) {
        error(node, "sema.typeMismatch", where + " must name a member of '" + info->name + "', such as " + example);
        return nullptr;
    }
    const EnumMemberInfo* member = info->member(unary->selector);
    if (member == nullptr) {
        error(unary->selectorRange, "sema.unknownMember", "'" + info->name + "' has no member '" + unary->selector + "'");
        return nullptr;
    }
    addSend(unary, SendKind::enumMember, unary->selector, enumType, enumType);
    model_.sends[unary->id].constant = member->ordinal;
    model_.sends[unary->id].enumInfo = info;
    remember(unary, enumType);
    return member;
}

void Analyzer::checkPayloadEnumCase(const CaseStmt* statement, const Type* subject)
{
    const EnumInfo* info = subject->enumInfo;
    std::vector<bool> covered(info->members.size(), false);
    for (const Node* node : statement->entries) {
        auto entry = nodeCast<CaseEntry>(node);
        if (entry == nullptr) {
            continue;
        }
        std::vector<CaseRange> ranges;
        std::vector<const EnumMemberInfo*> labels;
        bool labelFailed = false;
        for (const Node* label : entry->labels) {
            if (auto interval = nodeCast<KeywordSend>(label); interval != nullptr && interval->selector == "to:") {
                check(interval->receiver, nullptr);
                check(interval->arguments[0], nullptr);
                error(label, "sema.notOrdinal", notOrdinalReason(info, "ranges of members"));
                labelFailed = true;
                continue;
            }
            const EnumMemberInfo* member = payloadEnumMember(label, subject, true);
            if (member == nullptr) {
                labelFailed = true;
                continue;
            }
            if (covered[member->ordinal]) {
                error(label, "sema.overlappingCaseLabels", "this case label overlaps an earlier one");
                continue;
            }
            covered[member->ordinal] = true;
            ranges.push_back({member->ordinal, member->ordinal});
            labels.push_back(member);
        }
        model_.caseRanges[entry->id] = ranges;
        auto body = nodeCast<BlockLiteral>(entry->body);
        if (body != nullptr) {
            beginBranch();
            pushScope(&body->statements);
            if (!body->params.empty()) {
                bindCasePayload(body, labelFailed ? std::vector<const EnumMemberInfo*>() : labels, info);
            }
            checkCaseBody(statement, body->statements);
            popScope();
        }
    }

    std::string missing;
    size_t missingCount = 0;
    for (const EnumMemberInfo& member : info->members) {
        if (!covered[member.ordinal]) {
            if (++missingCount <= 5) {
                missing += (missing.empty() ? "" : ", ") + member.name;
            }
        }
    }
    if (missingCount == 0) {
        model_.exhaustiveCases.insert(statement->id);
    }
    if (statement->elseBody != nullptr) {
        beginBranch();
        checkCaseElse(statement);
    }
    else if (missingCount != 0) {
        error(statement, "sema.caseNotExhaustive",
              "this 'case' doesn't cover every member of '" + info->name + "' (missing: " + missing + "); add the missing labels or an 'else'");
    }
}

// `Token number: { [n] … }`: the entry's labels must all carry one payload type; `n` is a
// read-only copy of it.
void Analyzer::bindCasePayload(const BlockLiteral* body, const std::vector<const EnumMemberInfo*>& labels, const EnumInfo* info)
{
    auto param = static_cast<const BlockParam*>(body->params.front());
    if (body->params.size() > 1) {
        error(body->params[1], "sema.invalidCaseBinding", "a case entry binds at most one value, the member's payload");
    }
    const Type* payload = nullptr;
    for (const EnumMemberInfo* member : labels) {
        if (member->payload == nullptr) {
            error(param, "sema.invalidCaseBinding",
                  "'" + info->name + " " + member->name + "' carries no payload, so this entry can't bind one; give it its own entry");
            payload = types_.error();
            break;
        }
        if (payload != nullptr && canonical(payload) != canonical(member->payload)) {
            error(param, "sema.invalidCaseBinding",
                  "'" + info->name + " " + labels.front()->name + "' and '" + info->name + " " + member->name + "' carry different payloads ('" +
                      typeName(payload) + "' and '" + typeName(member->payload) + "'), so this entry can't bind one; give each its own entry");
            payload = types_.error();
            break;
        }
        payload = member->payload;
    }
    if (payload == nullptr) {
        payload = types_.error();
    }
    if (param->type != nullptr) {
        const Type* declared = resolveType(param->type);
        if (declared != types_.error() && payload != types_.error() && canonical(declared) != canonical(payload)) {
            error(param, "sema.typeMismatch", "the payload is a '" + typeName(payload) + "'");
        }
    }
    BlockInfo* block = newBlockInfo(body, true);
    LocalInfo* local = declareLocal(param->name, payload, param, param->range);
    local->readOnly = true;
    block->params.push_back(local);
    model_.localRefs[param->id] = local;
}

}

namespace bob::sema::detail {

const Type* Analyzer::literalExpectation(const Type* expected, bool isRealLiteral) const
{
    expected = canonical(expected);
    (void)isRealLiteral;
    if (isOptional(expected)) {
        expected = expected->inner;
    }
    return expected;
}

}
