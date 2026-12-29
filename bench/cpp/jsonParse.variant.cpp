#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

struct Json;
using List = std::vector<Json>;
using Object = std::unordered_map<std::string, Json>;

struct Json {
    std::variant<std::monostate, bool, double, std::string, List, Object> value;
};

enum class TokenKind { end, openBrace, closeBrace, openBracket, closeBracket, comma, colon, word, number, flag, null };

struct Token {
    TokenKind kind = TokenKind::end;
    std::string word;
    double number = 0.0;
    bool flag = false;
};

class Lexer {
public:
    explicit Lexer(std::vector<uint8_t> source) : source_(std::move(source)) {}

    Token next()
    {
        while (position_ < source_.size() && source_[position_] <= 32) {
            ++position_;
        }
        if (position_ == source_.size()) {
            return {TokenKind::end};
        }
        uint8_t c = source_[position_++];
        switch (c) {
        case '{':
            return {TokenKind::openBrace};
        case '}':
            return {TokenKind::closeBrace};
        case '[':
            return {TokenKind::openBracket};
        case ']':
            return {TokenKind::closeBracket};
        case ',':
            return {TokenKind::comma};
        case ':':
            return {TokenKind::colon};
        case '"':
            return {TokenKind::word, string()};
        case 't':
            position_ += 3;
            return {TokenKind::flag, {}, 0.0, true};
        case 'f':
            position_ += 4;
            return {TokenKind::flag, {}, 0.0, false};
        case 'n':
            position_ += 3;
            return {TokenKind::null};
        default:
            --position_;
            return {TokenKind::number, {}, number()};
        }
    }

private:
    std::string string()
    {
        std::string text;
        while (true) {
            uint8_t c = source_[position_++];
            if (c == '"') {
                return text;
            }
            if (c == '\\') {
                uint8_t escaped = source_[position_++];
                text += static_cast<char>(escaped == 'n' ? '\n' : escaped);
            }
            else {
                text += static_cast<char>(c);
            }
        }
    }

    double number()
    {
        bool negative = source_[position_] == '-';
        if (negative) {
            ++position_;
        }
        int64_t whole = 0;
        int64_t scale = 1;
        bool fraction = false;
        while (position_ < source_.size()) {
            uint8_t c = source_[position_];
            if (c == '.') {
                fraction = true;
            }
            else if (c >= '0' && c <= '9') {
                whole = whole * 10 + (c - '0');
                if (fraction) {
                    scale *= 10;
                }
            }
            else {
                break;
            }
            ++position_;
        }
        double value = static_cast<double>(whole) / static_cast<double>(scale);
        return negative ? -value : value;
    }

    std::vector<uint8_t> source_;
    size_t position_ = 0;
};

class Parser {
public:
    explicit Parser(Lexer lexer) : lexer_(std::move(lexer)) {}

    Json parse(Token token)
    {
        switch (token.kind) {
        case TokenKind::word:
            return {std::move(token.word)};
        case TokenKind::number:
            return {token.number};
        case TokenKind::flag:
            return {token.flag};
        case TokenKind::null:
            return {};
        case TokenKind::openBracket:
            return {list()};
        case TokenKind::openBrace:
            return {object()};
        default:
            throw std::runtime_error("unexpected token");
        }
    }

    Json parse() { return parse(lexer_.next()); }

private:
    List list()
    {
        List items;
        Token token = lexer_.next();
        if (token.kind == TokenKind::closeBracket) {
            return items;
        }
        while (true) {
            items.push_back(parse(std::move(token)));
            Token after = lexer_.next();
            if (after.kind == TokenKind::closeBracket) {
                return items;
            }
            if (after.kind != TokenKind::comma) {
                throw std::runtime_error("unexpected token");
            }
            token = lexer_.next();
        }
    }

    Object object()
    {
        Object members;
        Token token = lexer_.next();
        if (token.kind == TokenKind::closeBrace) {
            return members;
        }
        while (true) {
            if (token.kind != TokenKind::word || lexer_.next().kind != TokenKind::colon) {
                throw std::runtime_error("unexpected token");
            }
            members[std::move(token.word)] = parse(lexer_.next());
            Token after = lexer_.next();
            if (after.kind == TokenKind::closeBrace) {
                return members;
            }
            if (after.kind != TokenKind::comma) {
                throw std::runtime_error("unexpected token");
            }
            token = lexer_.next();
        }
    }

    Lexer lexer_;
};

struct Weigh {
    int64_t operator()(std::monostate) const { return 1; }
    int64_t operator()(bool b) const { return b ? 3 : 2; }
    int64_t operator()(double n) const { return static_cast<int64_t>(n * 4.0); }
    int64_t operator()(const std::string& s) const { return static_cast<int64_t>(s.size()); }

    int64_t operator()(const List& items) const
    {
        int64_t total = 5;
        for (const Json& item : items) {
            total += std::visit(*this, item.value);
        }
        return total;
    }

    int64_t operator()(const Object& members) const
    {
        int64_t total = 7;
        for (const auto& [key, member] : members) {
            total += static_cast<int64_t>(key.size()) + std::visit(*this, member.value);
        }
        return total;
    }
};

int main(int argc, char** argv)
{
    if (argc < 2) {
        return 1;
    }
    std::ifstream file(argv[1], std::ios::binary | std::ios::ate);
    std::vector<uint8_t> source(static_cast<size_t>(file.tellg()));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(source.data()), static_cast<std::streamsize>(source.size()));
    try {
        Json tree = Parser(Lexer(std::move(source))).parse();
        return static_cast<int>(std::visit(Weigh(), tree.value) % 1000003);
    }
    catch (const std::runtime_error&) {
        return 2;
    }
}
