// Random C signatures, with bob on one side and a C compiler on the other: clang on macOS (docs/bob-proposal-macos-port.md,
// MX-08), clang and GCC for Linux, without AVX and with it (docs/bob-proposal-linux-port.md, LX-14). For each signature
// both sides build every argument and result from the same values and check every field of what they get:
// - bob calls a C function, and C calls one that bob exports;
// - some also through a function pointer from C, or with a bob block that C calls, and some are variadic.
// A batch is one bob program and one C file, built with one side at -O0 and the other optimized, then the other way.
// BOB_C_SIGNATURES says how many signatures to try (10000 for the whole test, for Linux with each compiler and
// processor), BOB_C_SEED where to start. A Linux batch that fails leaves its folder, which the message names.

#include "driver/driver.h"
#include "driver/driverOptions.h"
#include "hostSystem.h"
#include "linuxFixtures.h"

#include <gtest/gtest.h>

#include <llvm/ADT/StringMap.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/Program.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/TargetParser/Host.h>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace {

constexpr int signaturesInBatch = 250;
// For Linux there are four times as many batches, and a debug bobc takes half a second for each signature.
constexpr int signaturesInLinuxBatch = 50;
#ifdef NDEBUG
constexpr int linuxSignatures = 250;
#else
constexpr int linuxSignatures = 50;
#endif

int environmentNumber(const char* name, int otherwise)
{
    const char* text = std::getenv(name);
    return text != nullptr && *text != 0 ? std::atoi(text) : otherwise;
}

struct Type;

struct Field {
    std::string name;
    const Type* type;
    int align = 0;
};

struct Type {
    enum class Kind { integer, real, boolean, character, enumeration, record, unionRecord, payloadEnum, array, vector };
    Kind kind;
    std::string bobName;
    std::string cName;
    int bits = 0;
    bool isSigned = false;
    std::vector<Field> fields;   // of a record, or a payload enum's members
    const Type* element = nullptr;
    int count = 0;
    int alignment = 1;
    bool hasVector = false;
    bool isWideVector = false;   // or a record of one, or a union with one
    bool hasPacked = false;
    bool hasAlign = false;       // an `@[align:]` somewhere
};

// A value of a type, as the literals both languages take.
struct Value {
    const Type* type = nullptr;
    std::string bob;
    std::string c;
    size_t member = 0;          // of a union or a payload enum
    std::vector<Value> parts;   // fields, elements or lanes
};

class Generator {
public:
    Generator(uint64_t seed, bool isLinux, bool hasAvx) : random_(seed), isLinux_(isLinux), hasAvx_(hasAvx)
    {
        for (int bits : {8, 16, 32, 64}) {
            for (bool isSigned : {true, false}) {
                const std::string name = (isSigned ? "int" : "uint") + std::to_string(bits);
                scalar(Type::Kind::integer, name, name + "_t", bits, isSigned);
            }
        }
        scalar(Type::Kind::real, "real32", "float", 32, true);
        scalar(Type::Kind::real, "real64", "double", 64, true);
        scalar(Type::Kind::boolean, "bool", "bool", 8, false);
        scalar(Type::Kind::character, "char", "uint32_t", 32, false);
        scalar(Type::Kind::enumeration, "Small", "int8_t", 8, true);
        scalar(Type::Kind::enumeration, "Wide", "uint16_t", 16, false);
        for (const auto& [name, lane, lanes] : {std::tuple{"real32x4", 32, 4}, std::tuple{"real64x2", 64, 2}, std::tuple{"real32x8", 32, 8}}) {
            Type* vector = add(Type::Kind::vector, name, name);
            vector->element = lane == 32 ? types_[8].get() : types_[9].get();
            vector->count = lanes;
            vector->hasVector = true;
            vector->isWideVector = lane * lanes == 256;
            vector->alignment = lane * lanes / 8;
            vectors_.push_back(vector);
        }
        bobTypes_ << "    enum Small : int8 { low := -100; middle := 3; high := 101; }\n"
                     "    enum Wide : uint16 { first := 2; last := 60000; }\n";
        cTypes_ << "#include <stdarg.h>\n#include <stdbool.h>\n#include <stdint.h>\n";
        if (isLinux) {
            // Only functions that the libc stub has.
            cTypes_ << "typedef float real32x4 __attribute__((vector_size(16)));\n"
                       "typedef double real64x2 __attribute__((vector_size(16)));\n"
                       "typedef float real32x8 __attribute__((vector_size(32)));\n"
                       "void* memset(void*, int, unsigned long);\n"
                       "long write(int, const void*, unsigned long);\n"
                       "static int failures;\n"
                       "static char* put(char* p, int n) { if (n >= 10) { p = put(p, n / 10); } *p++ = '0' + n % 10; return p; }\n"
                       "static char* say(char* p, const char* text) { while (*text) { *p++ = *text++; } return p; }\n"
                       "void cFail(int32_t signature, int32_t place) {\n"
                       "    if (failures++ < 10) {\n        char line[80];\n"
                       "        char* end = say(put(say(put(say(line, \"signature \"), signature), \", place \"), place), \"\\n\");\n"
                       "        write(1, line, end - line);\n    }\n}\n";
        }
        else {
            cTypes_ << "#include <stdio.h>\n#include <string.h>\n"
                       "typedef float real32x4 __attribute__((ext_vector_type(4)));\n"
                       "typedef double real64x2 __attribute__((ext_vector_type(2)));\n"
                       "typedef float real32x8 __attribute__((ext_vector_type(8), aligned(32)));\n"   // clang's own alignment is 16 on arm64
                       "static int failures;\n"
                       "void cFail(int32_t signature, int32_t place) { if (failures++ < 10) { printf(\"signature %d, place %d\\n\", signature, place); } }\n";
        }
        cTypes_ << "int32_t cFailures(void) { return failures; }\n"
                   "#define EXPECT(value, place) do { if (!(value)) { cFail(signature, place); } } while (0)\n";
        bob_ << "    @[extern: \"C\"] msg cFail: (signature: int32) place: (int32);\n    @[extern: \"C\"] msg cFailures -> int32;\n";
    }

    void signature(int number)
    {
        number_ = number;
        const bool isVariadic = below(6) == 0;
        std::vector<const Type*> params;
        for (int count = isVariadic ? 1 + below(6) : below(4) == 0 ? 8 + below(6) : below(8); count > 0; --count) {
            const Type* type = anyType();
            // clang can't read vectors back itself on arm64. On Linux it and GCC disagree about one of 32 bytes.
            while (isVariadic && (isLinux_ ? hasAvx_ && type->isWideVector : type->hasVector)) {
                type = anyType();
            }
            params.push_back(type);
        }
        const size_t fixed = isVariadic ? 1 + static_cast<size_t>(below(static_cast<int>(params.size()))) : params.size();
        const Type* result = below(8) == 0 ? nullptr : anyType();
        const std::string id = std::to_string(number);

        std::vector<Value> values;
        for (const Type* type : params) {
            values.push_back(valueOf(type));
        }
        Value answer = result != nullptr ? valueOf(result) : Value{};

        bobSignature(id, params, result, isVariadic ? static_cast<int>(fixed) : -1);
        const std::string returned = result != nullptr ? result->cName : "void";
        std::string cParams;
        for (size_t i = 0; i < fixed; ++i) {
            cParams += (i == 0 ? "" : ", ") + params[i]->cName + " a" + std::to_string(i);
        }
        c_ << returned << " cGet" << id << "(" << (fixed == 0 ? "void" : cParams) << (isVariadic ? ", ..." : "") << ")\n{\n    const int signature = " << number << ";\n";
        if (isVariadic) {
            c_ << "    va_list list;\n    va_start(list, a" << fixed - 1 << ");\n";
            for (size_t i = fixed; i < params.size(); ++i) {
                c_ << "    " << params[i]->cName << " a" << i << " = va_arg(list, " << promoted(params[i]) << ");\n";
            }
            c_ << "    va_end(list);\n";
        }
        place_ = 100;
        for (size_t i = 0; i < values.size(); ++i) {
            cCheck(values[i], "a" + std::to_string(i));
        }
        if (result != nullptr) {
            cBuild(answer, "answer");
            c_ << "    return answer;\n";
        }
        c_ << "}\n";

        // bob calls C, directly and sometimes through a pointer.
        const std::string pointerType = cFunctionType(params, result);
        const bool withPointer = !isVariadic && !params.empty() && number % 4 == 0;
        bob_ << "    msg call" << id << " {\n        unsafe {\n";
        std::vector<std::string> arguments;
        for (const Value& value : values) {
            arguments.push_back(bobBuild(value, bob_));
        }
        bob_ << "            " << (result != nullptr ? "answer := " : "") << "self " << keywords("cGet" + id, arguments) << ";\n";
        place_ = 200;
        if (result != nullptr) {
            bobCheck(answer, "answer", bob_);
        }
        if (withPointer) {
            c_ << returned << " (*cPointer" << id << "(void))(" << cParams << ") { return cGet" << id << "; }\n";
            bob_ << "            fromC := self cPointer" << id << ";\n            " << (result != nullptr ? "again := " : "") << "fromC run: " << listed(arguments) << ";\n";
            place_ = 300;
            if (result != nullptr) {
                bobCheck(answer, "again", bob_);
            }
        }
        bob_ << "        }\n    }\n";
        if (withPointer) {
            bob_ << "    @[extern: \"C\"] msg cPointer" << id << " -> " << pointerType << ";\n";
        }
        calls_ << "        self call" << id << ";\n";
        if (isVariadic) {
            return;
        }

        // C calls bob: what it exports, and sometimes a block.
        const bool withBlock = number % 4 == 1 && !params.empty();
        bob_ << "    @[extern: \"C\"] msg bobGet" << id << declared(params) << (result != nullptr ? " -> " + result->bobName : "") << " {\n        unsafe {\n";
        place_ = 400;
        bobBody(values, answer, result);
        bob_ << "        }\n    }\n";
        c_ << returned << " bobGet" << id << "(" << (fixed == 0 ? "void" : cParams) << ");\nvoid cCall" << id << "(" << (withBlock ? returned + " (*block)(" + cParams + ")" : "void")
           << ")\n{\n    const int signature = " << number << ";\n";
        std::string passed;
        for (size_t i = 0; i < values.size(); ++i) {
            cBuild(values[i], "a" + std::to_string(i));
            passed += (i == 0 ? "a" : ", a") + std::to_string(i);
        }
        place_ = 500;
        cCallAndCheck("bobGet" + id, passed, answer, "answer");
        if (withBlock) {
            cCallAndCheck("block", passed, answer, "again");
        }
        c_ << "}\n";
        bob_ << "    @[extern: \"C\"] msg cCall" << id << (withBlock ? ": (block: " + pointerType + ")" : "") << ";\n";
        if (withBlock) {
            bob_ << "    msg pass" << id << " {\n        unsafe {\n        self cCall" << id << ": { [";
            for (size_t i = 0; i < params.size(); ++i) {
                bob_ << (i == 0 ? "a" : ", a") << i;
            }
            bob_ << "]\n";
            place_ = 600;
            bobBody(values, answer, result);
            bob_ << "        };\n        }\n    }\n";
            calls_ << "        self pass" << id << ";\n";
        }
        else {
            calls_ << "        unsafe (self cCall" << id << ");\n";
        }
    }

    std::string bobText() const
    {
        return std::string(isLinux_ ? "" : "@[links: \"System\"] ") + "program signatures, 1.0.0\n{\n" + bobTypes_.str() + bob_.str() + "    msg main: (args: array) -> int32 {\n" + calls_.str() +
               "        return if unsafe (self cFailures) = 0 { 0 } else { 1 };\n    }\n}\n";
    }
    std::string cText() const { return cTypes_.str() + c_.str(); }

private:
    int below(int limit) { return static_cast<int>(random_() % static_cast<uint64_t>(limit)); }

    Type* add(Type::Kind kind, const std::string& bobName, const std::string& cName)
    {
        types_.push_back(std::make_unique<Type>());
        types_.back()->kind = kind;
        types_.back()->bobName = bobName;
        types_.back()->cName = cName;
        return types_.back().get();
    }

    void scalar(Type::Kind kind, const std::string& bobName, const std::string& cName, int bits, bool isSigned)
    {
        Type* type = add(kind, bobName, cName);
        type->bits = bits;
        type->alignment = bits / 8;
        type->isSigned = isSigned;
        scalars_.push_back(type);
    }

    const Type* anyScalar() { return scalars_[static_cast<size_t>(below(static_cast<int>(scalars_.size())))]; }
    const Type* anyReal() { return types_[static_cast<size_t>(8 + below(2))].get(); }

    const Type* anyType()
    {
        if (below(5) < 2) {
            return anyScalar();
        }
        // Now and then one that was used already.
        return !records_.empty() && below(3) == 0 ? records_[static_cast<size_t>(below(static_cast<int>(records_.size())))] : newRecord(0);
    }

    const Type* arrayOf(const Type* element, int count)
    {
        Type* array = add(Type::Kind::array, "array of: " + element->bobName + " by: [0 to: " + std::to_string(count - 1) + "]", "");
        array->element = element;
        array->count = count;
        array->hasVector = element->hasVector;
        array->isWideVector = element->isWideVector && count == 1;
        array->hasPacked = element->hasPacked;
        array->hasAlign = element->hasAlign;
        array->alignment = element->alignment;
        return array;
    }

    // For Linux without those that GCC and clang pass differently, which bob refuses (docs/semantics.md, "ABI"): arrays
    // in a union, arrays of packed records, and an `@[align:]` in a packed one.
    const Type* newRecord(int depth)
    {
        const int shape = below(12);
        const int wrap = isLinux_ ? below(3) : 2;   // vectors in a union or a packed record
        const std::string name = "R" + std::to_string(++recordCount_);
        const bool isUnion = shape == 0 || (shape == 8 && wrap == 0);
        const bool isEnum = shape == 1;
        const bool isPacked = shape == 2 || (shape == 8 && wrap == 1);
        const bool isAligned = shape == 3;
        const bool ofReals = shape >= 4 && shape < 8;
        const bool ofVectors = shape == 8;
        const Type* real = anyReal();
        const Type* vector = vectors_[static_cast<size_t>(below(static_cast<int>(vectors_.size())))];
        const bool takesArrays = !isEnum && !(isLinux_ && isUnion);
        std::vector<Field> fields;
        for (int count = 1 + below(ofReals ? 4 : ofVectors ? 3 : 5), i = 0; i < count; ++i) {
            const int choice = below(8);
            // Mostly alike: now and then another real, so that not all of them are homogeneous.
            const Type* type = ofReals ? (below(12) == 0 ? anyReal() : real) : ofVectors ? vector : anyScalar();
            if (takesArrays && choice == 0) {
                type = arrayOf(type, 1 + below(4));
            }
            else if (choice == 1 && depth < 2) {
                type = newRecord(depth + 1);
            }
            else if (choice == 2 && takesArrays && depth < 2) {
                type = newRecord(depth + 1);
                if (!isLinux_ || !type->hasPacked) {
                    type = arrayOf(type, 1 + below(2));
                }
            }
            if (isLinux_ && isPacked && type->hasAlign) {
                type = anyScalar();
            }
            if (isEnum && type->alignment > 16) {
                type = anyScalar();   // bob has no such payload
            }
            fields.push_back({"f" + std::to_string(i), type, isAligned && below(2) == 0 ? 1 << (3 + below(3)) : 0});
        }
        Type* record = add(isUnion ? Type::Kind::unionRecord : isEnum ? Type::Kind::payloadEnum : Type::Kind::record, name, name);
        record->fields = fields;
        record->hasPacked = isPacked;
        for (const Field& field : fields) {
            record->isWideVector = record->isWideVector || (!isEnum && (isUnion || fields.size() == 1) && field.type->isWideVector);
            record->hasPacked = record->hasPacked || field.type->hasPacked;
            record->hasAlign = record->hasAlign || field.align != 0 || field.type->hasAlign;
            record->hasVector = record->hasVector || field.type->hasVector;
            record->alignment = isPacked ? 1 : std::max({record->alignment, field.type->alignment, field.align});
        }
        bobTypes_ << "    " << (isUnion ? "@[union] " : isPacked ? "@[packed] " : "") << (isEnum ? "enum " : "record ") << name << " { " << (isEnum ? "none; " : "");
        cTypes_ << "typedef " << (isUnion ? "union" : "struct") << (isPacked ? " __attribute__((packed))" : "") << " { " << (isEnum ? "uint8_t tag; union { " : "");
        for (const Field& field : fields) {
            const std::string align = std::to_string(field.align);
            bobTypes_ << (field.align != 0 ? "@[align: " + align + "] " : "") << field.name << ": " << field.type->bobName << "; ";
            const Type* element = field.type->kind == Type::Kind::array ? field.type->element : field.type;
            cTypes_ << element->cName << " " << field.name
                    << (element != field.type ? "[" + std::to_string(field.type->count) + "]" : "")
                    << (field.align != 0 ? " __attribute__((aligned(" + align + ")))" : "") << "; ";
        }
        bobTypes_ << "}\n";
        cTypes_ << (isEnum ? "} payload; " : "") << "} " << name << ";\n";
        records_.push_back(record);
        return record;
    }

    Value valueOf(const Type* type)
    {
        Value value;
        value.type = type;
        switch (type->kind) {
        case Type::Kind::integer: {
            uint64_t bits = random_() >> (64 - type->bits);
            if (below(3) == 0) {
                bits |= uint64_t(1) << (type->bits - 1);   // the bit that says how it's widened
            }
            if (type->isSigned) {
                int64_t number = static_cast<int64_t>(bits << (64 - type->bits)) >> (64 - type->bits);
                number += number == INT64_MIN ? 1 : 0;
                value.bob = std::to_string(number);
                value.c = value.bob + "LL";
            }
            else {
                value.bob = std::to_string(bits);
                value.c = value.bob + "ULL";
            }
            break;
        }
        case Type::Kind::real: {
            const int quarters = below(4000000) - 2000000;
            value.bob = (quarters < 0 ? "-" : "") + std::to_string(std::abs(quarters) / 4) + "." + std::vector<std::string>{"0", "25", "5", "75"}[static_cast<size_t>(std::abs(quarters) % 4)];
            value.c = value.bob;
            break;
        }
        case Type::Kind::boolean:
            value.bob = value.c = below(2) == 0 ? "true" : "false";
            break;
        case Type::Kind::character: {
            const char letter = static_cast<char>('a' + below(26));
            value.bob = value.c = std::string("'") + letter + "'";
            break;
        }
        case Type::Kind::enumeration: {
            const bool isSmall = type->bobName == "Small";
            const int member = below(isSmall ? 3 : 2);
            value.bob = type->bobName + " " + (isSmall ? std::vector<std::string>{"low", "middle", "high"} : std::vector<std::string>{"first", "last"})[static_cast<size_t>(member)];
            value.c = (isSmall ? std::vector<std::string>{"-100", "3", "101"} : std::vector<std::string>{"2", "60000"})[static_cast<size_t>(member)];
            break;
        }
        case Type::Kind::record:
            for (const Field& field : type->fields) {
                value.parts.push_back(valueOf(field.type));
            }
            break;
        case Type::Kind::payloadEnum:
        case Type::Kind::unionRecord:
            value.member = static_cast<size_t>(below(static_cast<int>(type->fields.size())));
            value.parts.push_back(valueOf(type->fields[value.member].type));
            break;
        case Type::Kind::array:
        case Type::Kind::vector:
            for (int i = 0; i < type->count; ++i) {
                value.parts.push_back(valueOf(type->element));
            }
            break;
        }
        return value;
    }

    // Writes what makes `value` in bob, and answers an expression for it.
    std::string bobBuild(const Value& value, std::ostream& out)
    {
        const Type* type = value.type;
        if (value.parts.empty()) {
            return value.bob;
        }
        std::vector<std::string> parts;
        for (const Value& part : value.parts) {
            parts.push_back(bobBuild(part, out));
        }
        const std::string name = "v" + std::to_string(++localCount_);
        const std::string start = "            " + name;
        if (type->kind == Type::Kind::payloadEnum) {
            out << start << " := " << type->bobName << " " << type->fields[value.member].name << ": (" << parts[0] << ");\n";
            return name;
        }
        if (type->kind == Type::Kind::vector) {
            if (type->count == 8) {
                out << start << " := real32x8 low: (real32x4 x: " << parts[0] << " y: " << parts[1] << " z: " << parts[2] << " w: " << parts[3] << ") high: (real32x4 x: " << parts[4]
                    << " y: " << parts[5] << " z: " << parts[6] << " w: " << parts[7] << ");\n";
                return name;
            }
            out << start << " := " << type->bobName << " x: " << parts[0] << " y: " << parts[1] << (type->count == 4 ? " z: " + parts[2] + " w: " + parts[3] : "") << ";\n";
            return name;
        }
        out << start << ": " << type->bobName << ";\n";
        for (size_t i = 0; i < parts.size(); ++i) {
            if (type->kind == Type::Kind::array) {
                out << start << " at: " << i << " put: " << parts[i] << ";\n";
            }
            else {
                out << start << "." << type->fields[type->kind == Type::Kind::unionRecord ? value.member : i].name << " := " << parts[i] << ";\n";
            }
        }
        return name;
    }

    void bobCheck(const Value& value, const std::string& path, std::ostream& out)
    {
        const Type* type = value.type;
        const std::string fail = "self cFail: " + std::to_string(number_) + " place: ";
        if (value.parts.empty()) {
            out << "            if (" << path << ") <> (" << value.bob << ") { " << fail << ++place_ << "; }\n";
        }
        else if (type->kind == Type::Kind::payloadEnum) {
            const std::string name = "v" + std::to_string(++localCount_);
            out << "            case " << path << " of { " << type->bobName << " " << type->fields[value.member].name << ": { [" << name << "]\n";
            const int before = place_;
            bobCheck(value.parts[0], name, out);
            place_ = std::max(place_, before + 1);
            out << "            } } else { " << fail << ++place_ << "; }\n";
        }
        else {
            for (size_t i = 0; i < value.parts.size(); ++i) {
                const bool isElement = type->kind == Type::Kind::array || type->kind == Type::Kind::vector;
                bobCheck(value.parts[i],
                         isElement ? "(" + path + " at: " + std::to_string(i) + ")" : path + "." + type->fields[type->kind == Type::Kind::unionRecord ? value.member : i].name, out);
            }
        }
    }

    // The body of an exported message or a block: checks the arguments and answers.
    void bobBody(const std::vector<Value>& values, const Value& answer, const Type* result)
    {
        for (size_t i = 0; i < values.size(); ++i) {
            bobCheck(values[i], "a" + std::to_string(i), bob_);
        }
        if (result != nullptr) {
            const std::string made = bobBuild(answer, bob_);
            bob_ << "            return " << made << ";\n";
        }
    }

    void cFill(const Value& value, const std::string& path)
    {
        if (value.parts.empty()) {
            c_ << "    " << path << " = " << value.c << ";\n";
            return;
        }
        if (value.type->kind == Type::Kind::payloadEnum) {
            c_ << "    " << path << ".tag = " << value.member + 1 << ";\n";
        }
        for (size_t i = 0; i < value.parts.size(); ++i) {
            cFill(value.parts[i], cPart(value, path, i));
        }
    }

    // `name`, a new variable with the value, and rubbish where nothing is set: C promises nothing about it.
    void cBuild(const Value& value, const std::string& name)
    {
        c_ << "    " << value.type->cName << " " << name << ";\n    memset(&" << name << ", 0xA5, sizeof " << name << ");\n";
        cFill(value, name);
    }

    void cCheck(const Value& value, const std::string& path)
    {
        if (value.parts.empty()) {
            c_ << "    EXPECT(" << path << " == (" << value.type->cName << ")" << value.c << ", " << ++place_ << ");\n";
            return;
        }
        if (value.type->kind == Type::Kind::payloadEnum) {
            c_ << "    EXPECT(" << path << ".tag == " << value.member + 1 << ", " << ++place_ << ");\n";
        }
        for (size_t i = 0; i < value.parts.size(); ++i) {
            cCheck(value.parts[i], cPart(value, path, i));
        }
    }

    static std::string cPart(const Value& value, const std::string& path, size_t i)
    {
        switch (value.type->kind) {
        case Type::Kind::array:
        case Type::Kind::vector:
            return path + "[" + std::to_string(i) + "]";
        case Type::Kind::payloadEnum:
            return path + ".payload." + value.type->fields[value.member].name;
        case Type::Kind::unionRecord:
            return path + "." + value.type->fields[value.member].name;
        default:
            return path + "." + value.type->fields[i].name;
        }
    }

    void cCallAndCheck(const std::string& function, const std::string& passed, const Value& answer, const std::string& name)
    {
        c_ << "    " << (answer.type != nullptr ? answer.type->cName + " " + name + " = " : "") << function << "(" << passed << ");\n";
        if (answer.type != nullptr) {
            cCheck(answer, name);
        }
    }

    static std::string promoted(const Type* type)
    {
        if (type->kind == Type::Kind::real) {
            return "double";
        }
        return type->bits != 0 && type->bits < 32 ? "int" : type->cName;
    }

    static std::string declared(const std::vector<const Type*>& params)
    {
        std::string text;
        for (size_t i = 0; i < params.size(); ++i) {
            const std::string name = "a" + std::to_string(i);
            text += (i == 0 ? ": (" : " p" + std::to_string(i) + ": (") + name + ": " + params[i]->bobName + ")";
        }
        return text;
    }

    static std::string keywords(const std::string& name, const std::vector<std::string>& arguments)
    {
        std::string text = name;
        for (size_t i = 0; i < arguments.size(); ++i) {
            text += (i == 0 ? ": (" : " p" + std::to_string(i) + ": (") + arguments[i] + ")";
        }
        return text;
    }

    static std::string listed(const std::vector<std::string>& arguments)
    {
        if (arguments.size() == 1) {
            return "(" + arguments[0] + ")";
        }
        std::string text;
        for (const std::string& argument : arguments) {
            text += (text.empty() ? "[" : ", ") + argument;
        }
        return text + "]";
    }

    static std::string cFunctionType(const std::vector<const Type*>& params, const Type* result)
    {
        std::string text = "cFunction { ";
        for (size_t i = 0; i < params.size(); ++i) {
            text += (i == 0 ? "" : ", ") + params[i]->bobName;
        }
        return text + (result != nullptr ? " -> " + result->bobName : "") + " }";
    }

    void bobSignature(const std::string& id, const std::vector<const Type*>& params, const Type* result, int fixed)
    {
        bob_ << "    @[extern: \"C\"" << (fixed >= 0 ? ", variadic: " + std::to_string(fixed) : "") << "] msg cGet" << id << declared(params)
             << (result != nullptr ? " -> " + result->bobName : "") << ";\n";
    }

    std::mt19937_64 random_;
    const bool isLinux_;
    const bool hasAvx_;
    std::vector<std::unique_ptr<Type>> types_;
    std::vector<const Type*> scalars_;
    std::vector<const Type*> vectors_;
    std::vector<const Type*> records_;
    std::ostringstream bobTypes_, bob_, calls_, cTypes_, c_;
    int number_ = 0;
    int place_ = 0;
    int recordCount_ = 0;
    int localCount_ = 0;
};

// A batch of signatures as the two files `signatures.bob` and `other.c` in `directory`.
void writeBatch(const std::string& directory, uint64_t seed, bool isLinux, bool hasAvx)
{
    Generator generator(seed, isLinux, hasAvx);
    for (int i = 0; i < (isLinux ? signaturesInLinuxBatch : signaturesInBatch); ++i) {
        generator.signature(i);
    }
    std::ofstream(directory + "/signatures.bob") << generator.bobText();
    std::ofstream(directory + "/other.c") << generator.cText();
}

int batches(int signatures, int inBatch)
{
    return std::max(1, environmentNumber("BOB_C_SIGNATURES", signatures) / inBatch);
}

class CSignatures : public ::testing::TestWithParam<int> {};

int run(const std::string& program, const std::vector<std::string>& arguments, const std::string& output)
{
    std::vector<llvm::StringRef> args = {program};
    args.insert(args.end(), arguments.begin(), arguments.end());
    llvm::sys::fs::remove(output);
    std::optional<llvm::StringRef> redirects[] = {std::nullopt, llvm::StringRef(output), llvm::StringRef(output)};
    return llvm::sys::ExecuteAndWait(program, args, std::nullopt, redirects, 120);
}

std::string readAll(const std::string& path)
{
    std::ifstream file(path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str().substr(0, 4000);
}

TEST_P(CSignatures, AgreeWithClang)
{
    if (bob::hostSystem != bob::TargetSystem::macos) {
        GTEST_SKIP() << "it checks the rules of macOS on arm64";
    }
    const std::string clang = BOB_TEST_CLANG;
    if (!llvm::sys::fs::can_execute(clang)) {
        GTEST_SKIP() << "no clang to compile the C side with";
    }
    const uint64_t seed = static_cast<uint64_t>(environmentNumber("BOB_C_SEED", 1)) * 100000 + static_cast<uint64_t>(GetParam());
    llvm::SmallString<128> folder;
    ASSERT_FALSE(llvm::sys::fs::createUniqueDirectory("bobSignatures", folder));
    const std::string directory(folder);
    writeBatch(directory, seed, false, false);
    const std::string output = directory + "/output.txt";
    for (const auto& [bobLevel, cLevel] : {std::pair{0, "-O2"}, std::pair{2, "-O0"}}) {
        const std::string label = "seed " + std::to_string(seed) + ", bob at -O" + std::to_string(bobLevel) + ", in " + directory;
        ASSERT_EQ(run(clang, {"-std=c11", "-w", cLevel, "-mmacosx-version-min=14.4", "-c", directory + "/other.c", "-o", directory + "/other.o"}, output), 0) << label << "\n" << readAll(output);
        bob::driver::DriverOptions options;
        options.inputPath = directory + "/signatures.bob";
        options.linkInputs = {directory + "/other.o"};
        options.outputPath = directory + "/signatures";
        options.runtimeDir = BOB_TEST_RUNTIME_DIR;
        options.optLevel = bobLevel;
        options.sdkLibPath = "";
        std::string diagnostics;
        llvm::raw_string_ostream stream(diagnostics);
        ASSERT_EQ(bob::driver::Driver(stream, stream).run(options), 0) << label << "\n" << diagnostics.substr(0, 4000);
        ASSERT_EQ(run(options.outputPath, {}, output), 0) << label << "\n" << readAll(output);
    }
    llvm::sys::fs::remove_directories(folder);
}

INSTANTIATE_TEST_SUITE_P(Batch, CSignatures, ::testing::Range(0, batches(1000, signaturesInBatch)));

struct LinuxCompiler {
    std::string name;
    bool hasAvx;
};

// Programs for Linux. The C side is compiled in WSL, where they run too.
class LinuxCSignatures : public bob::test::WorkFolder, public ::testing::WithParamInterface<std::tuple<LinuxCompiler, int>> {
protected:
    void TearDown() override
    {
        if (!HasFailure()) {
            WorkFolder::TearDown();
        }
    }

    std::string messages() const { return bob::test::readFileOrEmpty(workPath("stdout.txt")).substr(0, 4000) + bob::test::readFileOrEmpty(workPath("stderr.txt")).substr(0, 4000); }

    bool has(const std::string& compiler) const
    {
        static std::map<std::string, bool> found;
        if (auto it = found.find(compiler); it != found.end()) {
            return it->second;
        }
        std::string error;
        return found[compiler] = execute(bob::test::onLinux(std::string(workDir_), {"env", compiler, "--version"}), error) == 0;
    }
};

TEST_P(LinuxCSignatures, Agree)
{
    if (bob::hostSystem != bob::TargetSystem::windows) {
        GTEST_SKIP() << "it runs Linux programs through WSL";
    }
    if (const std::string missing = whatIsMissingForLinux(); !missing.empty()) {
        GTEST_SKIP() << missing;
    }
    const auto& [compiler, batch] = GetParam();
    if (!has(compiler.name)) {
        GTEST_SKIP() << "no " << compiler.name << " in WSL to compile the C side with";
    }
    if (compiler.hasAvx && !llvm::sys::getHostCPUFeatures().lookup("avx2")) {
        GTEST_SKIP() << "no AVX2 on this machine";
    }
    const int configuration = (compiler.name == "gcc" ? 1 : 0) + (compiler.hasAvx ? 2 : 0);
    const uint64_t seed = static_cast<uint64_t>(environmentNumber("BOB_C_SEED", 1)) * 100000 + static_cast<uint64_t>(configuration * 10000 + batch);
    const std::string directory(workDir_);
    writeBatch(directory, seed, true, compiler.hasAvx);
    for (const auto& [bobLevel, cLevel] : {std::pair{0, "-O2"}, std::pair{2, "-O0"}}) {
        const std::string label = "seed " + std::to_string(seed) + ", bob at -O" + std::to_string(bobLevel) + ", in " + directory;
        const std::vector<std::string> compile = {"env", compiler.name, "-std=c11", "-w", cLevel, "-fPIC", "-fno-stack-protector",
                                                  compiler.hasAvx ? "-march=x86-64-v3" : "-march=x86-64", "-c", "other.c", "-o", "other.o"};
        std::string error;
        ASSERT_EQ(execute(bob::test::onLinux(directory, compile), error), 0) << label << "\n" << error << messages();

        bob::driver::DriverOptions bobOptions;
        bobOptions.target = bob::TargetSystem::linuxGnu;
        bobOptions.inputPath = workPath("signatures.bob");
        bobOptions.linkInputs = {workPath("other.o")};
        bobOptions.outputPath = workPath("signatures");
        bobOptions.runtimeDir = BOB_TEST_LINUX_RUNTIME_DIR;
        bobOptions.optLevel = bobLevel;
        bobOptions.cpu = compiler.hasAvx ? "v3" : "baseline";
        std::string diagnostics;
        llvm::raw_string_ostream stream(diagnostics);
        ASSERT_EQ(bob::driver::Driver(stream, stream).run(bobOptions), 0) << label << "\n" << diagnostics.substr(0, 4000);
        // `timeout` ends the program itself: ending wsl.exe would leave it running.
        ASSERT_EQ(execute(bob::test::onLinux(directory, {"timeout", "30", "./signatures"}), error), 0) << label << "\n" << error << messages();
    }
}

INSTANTIATE_TEST_SUITE_P(Batch, LinuxCSignatures,
                         ::testing::Combine(::testing::Values(LinuxCompiler{"clang", false}, LinuxCompiler{"clang", true}, LinuxCompiler{"gcc", false}, LinuxCompiler{"gcc", true}),
                                            ::testing::Range(0, batches(linuxSignatures, signaturesInLinuxBatch))),
                         [](const auto& info) {
                             const LinuxCompiler& compiler = std::get<0>(info.param);
                             return compiler.name + (compiler.hasAvx ? "Avx" : "") + std::to_string(std::get<1>(info.param));
                         });

}
