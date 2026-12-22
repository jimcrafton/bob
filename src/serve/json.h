#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The JSON the server speaks (docs/serve.md): a value tree, a parser for one line and a writer.
namespace bob::serve::json {

class Value {
public:
    enum class Kind : uint8_t {
        null,
        boolean,
        number,
        string,
        array,
        object,
    };
    using Member = std::pair<std::string, Value>;

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool value) : kind_(Kind::boolean), bool_(value) {}
    Value(double value) : kind_(Kind::number), number_(value) {}
    Value(int value) : kind_(Kind::number), number_(value) {}
    Value(int64_t value) : kind_(Kind::number), number_(static_cast<double>(value)) {}
    Value(uint32_t value) : kind_(Kind::number), number_(value) {}
    Value(uint64_t value) : kind_(Kind::number), number_(static_cast<double>(value)) {}
    Value(std::string value) : kind_(Kind::string), string_(std::move(value)) {}
    Value(std::string_view value) : kind_(Kind::string), string_(value) {}
    Value(const char* value) : kind_(Kind::string), string_(value) {}

    static Value array() { return Value(Kind::array); }
    static Value object() { return Value(Kind::object); }

    Kind kind() const { return kind_; }
    bool isNull() const { return kind_ == Kind::null; }
    bool isBool() const { return kind_ == Kind::boolean; }
    bool isNumber() const { return kind_ == Kind::number; }
    bool isString() const { return kind_ == Kind::string; }
    bool isArray() const { return kind_ == Kind::array; }
    bool isObject() const { return kind_ == Kind::object; }

    bool asBool() const { return bool_; }
    double asNumber() const { return number_; }
    const std::string& asString() const { return string_; }
    const std::vector<Value>& items() const { return items_; }
    const std::vector<Member>& members() const { return members_; }

    // Arrays.
    Value& push(Value value);
    // Objects: a member by name, or null when there is none (or this isn't an object).
    const Value* find(std::string_view name) const;
    // Objects: sets a member, replacing one of the same name.
    Value& set(std::string_view name, Value value);

private:
    explicit Value(Kind kind) : kind_(kind) {}

    Kind kind_ = Kind::null;
    bool bool_ = false;
    double number_ = 0;
    std::string string_;
    std::vector<Value> items_;
    std::vector<Member> members_;
};

// One JSON text; trailing whitespace is allowed, anything else after the value is an error.
std::optional<Value> parse(std::string_view text, std::string& error);

// Compact, on one line, non-ASCII written as is (UTF-8).
std::string write(const Value& value);

}
