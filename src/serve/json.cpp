#include "json.h"

#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace bob::serve::json {

Value& Value::push(Value value)
{
    items_.push_back(std::move(value));
    return items_.back();
}

const Value* Value::find(std::string_view name) const
{
    for (const Member& member : members_) {
        if (member.first == name) {
            return &member.second;
        }
    }
    return nullptr;
}

Value& Value::set(std::string_view name, Value value)
{
    for (Member& member : members_) {
        if (member.first == name) {
            member.second = std::move(value);
            return member.second;
        }
    }
    members_.emplace_back(std::string(name), std::move(value));
    return members_.back().second;
}

namespace {

class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}

    std::optional<Value> parseDocument(std::string& error)
    {
        std::optional<Value> value = parseValue();
        if (value) {
            skipSpace();
            if (pos_ != text_.size()) {
                fail("unexpected text after the value");
                value.reset();
            }
        }
        if (!value) {
            error = error_ + " at offset " + std::to_string(pos_);
        }
        return value;
    }

private:
    static constexpr int kMaxDepth = 256;

    void fail(const char* message)
    {
        if (error_.empty()) {
            error_ = message;
        }
    }

    void skipSpace()
    {
        while (pos_ < text_.size() && (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\r' || text_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool literal(std::string_view word)
    {
        if (text_.substr(pos_, word.size()) == word) {
            pos_ += word.size();
            return true;
        }
        fail("unknown literal");
        return false;
    }

    std::optional<Value> parseValue()
    {
        if (++depth_ > kMaxDepth) {
            fail("nested too deeply");
            return std::nullopt;
        }
        skipSpace();
        std::optional<Value> result;
        if (pos_ >= text_.size()) {
            fail("expected a value");
        }
        else {
            char c = text_[pos_];
            if (c == '{') {
                result = parseObject();
            }
            else if (c == '[') {
                result = parseArray();
            }
            else if (c == '"') {
                std::optional<std::string> text = parseString();
                if (text) {
                    result = Value(std::move(*text));
                }
            }
            else if (c == 't') {
                if (literal("true")) {
                    result = Value(true);
                }
            }
            else if (c == 'f') {
                if (literal("false")) {
                    result = Value(false);
                }
            }
            else if (c == 'n') {
                if (literal("null")) {
                    result = Value();
                }
            }
            else {
                result = parseNumber();
            }
        }
        --depth_;
        return result;
    }

    std::optional<Value> parseNumber()
    {
        size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') {
            ++pos_;
        }
        while (pos_ < text_.size() && (std::isdigit(static_cast<unsigned char>(text_[pos_])) || text_[pos_] == '.' || text_[pos_] == 'e' ||
                                       text_[pos_] == 'E' || text_[pos_] == '+' || text_[pos_] == '-')) {
            ++pos_;
        }
        double value = 0;
        auto [end, code] = std::from_chars(text_.data() + start, text_.data() + pos_, value);
        if (pos_ == start || code != std::errc() || end != text_.data() + pos_) {
            pos_ = start;
            fail("expected a value");
            return std::nullopt;
        }
        return Value(value);
    }

    static void appendUtf8(std::string& out, uint32_t codePoint)
    {
        if (codePoint < 0x80) {
            out += static_cast<char>(codePoint);
        }
        else if (codePoint < 0x800) {
            out += static_cast<char>(0xC0 | (codePoint >> 6));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        }
        else if (codePoint < 0x10000) {
            out += static_cast<char>(0xE0 | (codePoint >> 12));
            out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        }
        else {
            out += static_cast<char>(0xF0 | (codePoint >> 18));
            out += static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (codePoint & 0x3F));
        }
    }

    std::optional<uint32_t> parseHex4()
    {
        if (pos_ + 4 > text_.size()) {
            fail("short \\u escape");
            return std::nullopt;
        }
        uint32_t value = 0;
        auto [end, code] = std::from_chars(text_.data() + pos_, text_.data() + pos_ + 4, value, 16);
        if (code != std::errc() || end != text_.data() + pos_ + 4) {
            fail("bad \\u escape");
            return std::nullopt;
        }
        pos_ += 4;
        return value;
    }

    std::optional<std::string> parseString()
    {
        ++pos_;
        std::string out;
        while (pos_ < text_.size()) {
            char c = text_[pos_++];
            if (c == '"') {
                return out;
            }
            if (static_cast<unsigned char>(c) < 0x20) {
                fail("control character in a string");
                return std::nullopt;
            }
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= text_.size()) {
                break;
            }
            char escape = text_[pos_++];
            switch (escape) {
            case '"':
            case '\\':
            case '/':
                out += escape;
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'u': {
                std::optional<uint32_t> unit = parseHex4();
                if (!unit) {
                    return std::nullopt;
                }
                uint32_t codePoint = *unit;
                if (codePoint >= 0xD800 && codePoint < 0xDC00) {
                    if (text_.substr(pos_, 2) != "\\u") {
                        fail("unpaired surrogate");
                        return std::nullopt;
                    }
                    pos_ += 2;
                    std::optional<uint32_t> low = parseHex4();
                    if (!low || *low < 0xDC00 || *low >= 0xE000) {
                        fail("unpaired surrogate");
                        return std::nullopt;
                    }
                    codePoint = 0x10000 + ((codePoint - 0xD800) << 10) + (*low - 0xDC00);
                }
                else if (codePoint >= 0xDC00 && codePoint < 0xE000) {
                    fail("unpaired surrogate");
                    return std::nullopt;
                }
                appendUtf8(out, codePoint);
                break;
            }
            default:
                fail("bad escape");
                return std::nullopt;
            }
        }
        fail("unterminated string");
        return std::nullopt;
    }

    std::optional<Value> parseArray()
    {
        ++pos_;
        Value result = Value::array();
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return result;
        }
        while (true) {
            std::optional<Value> item = parseValue();
            if (!item) {
                return std::nullopt;
            }
            result.push(std::move(*item));
            skipSpace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return result;
            }
            fail("expected ',' or ']'");
            return std::nullopt;
        }
    }

    std::optional<Value> parseObject()
    {
        ++pos_;
        Value result = Value::object();
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return result;
        }
        while (true) {
            skipSpace();
            if (pos_ >= text_.size() || text_[pos_] != '"') {
                fail("expected a member name");
                return std::nullopt;
            }
            std::optional<std::string> name = parseString();
            if (!name) {
                return std::nullopt;
            }
            skipSpace();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                fail("expected ':'");
                return std::nullopt;
            }
            ++pos_;
            std::optional<Value> value = parseValue();
            if (!value) {
                return std::nullopt;
            }
            result.set(*name, std::move(*value));
            skipSpace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return result;
            }
            fail("expected ',' or '}'");
            return std::nullopt;
        }
    }

    std::string_view text_;
    size_t pos_ = 0;
    int depth_ = 0;
    std::string error_;
};

void writeString(std::string& out, const std::string& text)
{
    out += '"';
    for (char c : text) {
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char escape[8];
                std::snprintf(escape, sizeof escape, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += escape;
            }
            else {
                out += c;
            }
        }
    }
    out += '"';
}

void writeValue(std::string& out, const Value& value)
{
    switch (value.kind()) {
    case Value::Kind::null:
        out += "null";
        break;
    case Value::Kind::boolean:
        out += value.asBool() ? "true" : "false";
        break;
    case Value::Kind::number: {
        double number = value.asNumber();
        if (!std::isfinite(number)) {
            out += "null";
        }
        else if (number == std::floor(number) && std::fabs(number) < 1e15) {
            out += std::to_string(static_cast<int64_t>(number));
        }
        else {
            char buffer[32];
            auto [end, code] = std::to_chars(buffer, buffer + sizeof buffer, number);
            out.append(buffer, end);
        }
        break;
    }
    case Value::Kind::string:
        writeString(out, value.asString());
        break;
    case Value::Kind::array: {
        out += '[';
        bool first = true;
        for (const Value& item : value.items()) {
            if (!first) {
                out += ',';
            }
            first = false;
            writeValue(out, item);
        }
        out += ']';
        break;
    }
    case Value::Kind::object: {
        out += '{';
        bool first = true;
        for (const Value::Member& member : value.members()) {
            if (!first) {
                out += ',';
            }
            first = false;
            writeString(out, member.first);
            out += ':';
            writeValue(out, member.second);
        }
        out += '}';
        break;
    }
    }
}

}

std::optional<Value> parse(std::string_view text, std::string& error)
{
    return Parser(text).parseDocument(error);
}

std::string write(const Value& value)
{
    std::string out;
    writeValue(out, value);
    return out;
}

}
