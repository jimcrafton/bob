// Vector value types (design §6.10): real64x2, real64x4, real32x4, real32x8.

#include "analyzerInternal.h"

#include <cctype>

namespace bob::sema::detail {

namespace {

const std::string laneNames = "xyzw";

std::string constructorList(const Type* vector)
{
    std::string list = "'all:'";
    if (vector->count == 2) {
        list += ", 'x:y:'";
    }
    if (vector->count == 4) {
        list += ", 'x:y:z:w:'";
    }
    if (vector->count >= 4) {
        list += ", 'low:high:'";
    }
    return list;
}

}

const Type* Analyzer::checkVectorUnary(const UnarySend* send, const Type* receiver)
{
    const Type* type = canonical(receiver);
    if (!isVector(type)) {
        return nullptr;
    }
    const std::string& selector = send->selector;
    if (selector.size() == 1) {
        size_t lane = laneNames.find(selector[0]);
        if (lane != std::string::npos && lane < type->count) {
            addSend(send, SendKind::vectorOperation, selector, type, type->inner);
            return type->inner;
        }
    }
    if (selector == "negated") {
        addSend(send, SendKind::negate, selector, type, type);
        return type;
    }
    if (selector == "abs") {
        addSend(send, SendKind::absolute, selector, type, type);
        return type;
    }
    if (selector == "sqrt") {
        addSend(send, SendKind::squareRoot, selector, type, type);
        return type;
    }
    if (selector == "reciprocalSqrtEstimate") {
        addSend(send, SendKind::vectorOperation, selector, type, type);
        return type;
    }
    if (selector == "sum") {
        addSend(send, SendKind::vectorOperation, selector, type, type->inner);
        return type->inner;
    }
    if ((selector == "low" || selector == "high") && type->count >= 4) {
        const Type* half = types_.vector(type->inner->bits, type->count / 2);
        addSend(send, SendKind::vectorOperation, selector, type, half);
        return half;
    }
    if (selector.size() > 2 && selector.rfind("as", 0) == 0) {
        std::string targetName = selector.substr(2);
        targetName[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(targetName[0])));
        const Type* target = types_.builtin(targetName);
        if (isVector(target) && target->count == type->count) {
            addSend(send, SendKind::conversion, selector, type, target);
            return target;
        }
    }
    std::string lanes = type->count == 2 ? "x, y" : "x, y, z, w";
    std::string halves = type->count >= 4 ? ", low, high" : "";
    error(send->selectorRange, "sema.unknownMessage",
          "'" + type->name + "' doesn't understand '" + selector + "'; a vector understands + - * /, " + lanes +
              ", at:, negated, abs, sqrt, reciprocalSqrtEstimate, sum, min:, max:" + halves +
              " and conversions to the vector of the other real with as many lanes");
    return types_.error();
}

const Type* Analyzer::checkVectorKeyword(const KeywordSend* send, const Type* receiver)
{
    const std::string& selector = send->selector;
    SourceRange selectorRange = send->partRanges.empty() ? send->range : send->partRanges.front();
    const Type* type = canonical(receiver);
    if (type->kind == TypeKind::meta && isVector(type->instance)) {
        const Type* vector = canonical(type->instance);
        const Type* part = nullptr;
        if (selector == "all:" || (selector == "x:y:" && vector->count == 2) || (selector == "x:y:z:w:" && vector->count == 4)) {
            part = vector->inner;
        }
        else if (selector == "low:high:" && vector->count >= 4) {
            part = types_.vector(vector->inner->bits, vector->count / 2);
        }
        if (part == nullptr) {
            for (const Node* argument : send->arguments) {
                check(argument, nullptr);
            }
            error(selectorRange, "sema.unknownMessage",
                  "'" + vector->name + "' is made with " + constructorList(vector) + ", not '" + selector + "'");
            return types_.error();
        }
        for (const Node* argument : send->arguments) {
            checkArgument(argument, part);
        }
        addSend(send, SendKind::vectorOperation, selector, vector, vector);
        return vector;
    }
    if (!isVector(type)) {
        return nullptr;
    }
    if (selector == "at:") {
        checkArgument(send->arguments[0], types_.int64());
        uint64_t lane = 0;
        if (send->arguments[0]->kind == NodeKind::integerLiteral && constantBits(send->arguments[0], lane) && lane >= type->count) {
            error(send->arguments[0], "sema.literalOutOfRange",
                  "'" + type->name + "' has lanes 0 to " + std::to_string(type->count - 1) + ", not " + std::to_string(lane));
            return types_.error();
        }
        addSend(send, SendKind::vectorOperation, selector, type, type->inner);
        return type->inner;
    }
    if (selector == "min:" || selector == "max:") {
        checkArgument(send->arguments[0], type);
        addSend(send, selector == "min:" ? SendKind::minimum : SendKind::maximum, selector, type, type);
        return type;
    }
    for (const Node* argument : send->arguments) {
        check(argument, nullptr);
    }
    error(selectorRange, "sema.unknownMessage",
          "'" + type->name + "' doesn't understand '" + selector + "'; its keyword messages are at:, min: and max:");
    return types_.error();
}

const Type* Analyzer::vectorOperands(const Type* left, const Type* right, const char* what, const Node* site)
{
    const Type* vector = isVector(left) ? canonical(left) : canonical(right);
    const Type* other = isVector(left) ? decay(right) : decay(left);
    if (canonical(other) == vector || (isReal(other) && canWiden(other, vector->inner))) {
        return vector;
    }
    error(site, "sema.typeMismatch",
          std::string("mismatched types in ") + what + ": '" + typeName(left) + "' and '" + typeName(right) + "'; a '" + vector->name +
              "' combines with another '" + vector->name + "' or with a '" + vector->inner->name + "', which goes to every lane");
    return types_.error();
}

}
