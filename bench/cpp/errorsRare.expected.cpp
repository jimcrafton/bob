#include <cstdint>
#include <expected>

enum class ParseError { empty, tooBig };

struct Reader {
    int64_t limit;

    std::expected<int64_t, ParseError> read(int64_t n) const
    {
        if (n % limit == 0) {
            return std::unexpected(ParseError::tooBig);
        }
        return n * 3;
    }

    std::expected<int64_t, ParseError> readTwice(int64_t n) const
    {
        std::expected<int64_t, ParseError> value = read(n);
        if (!value) {
            return std::unexpected(value.error());
        }
        return *value + 1;
    }
};

int main(int argc, char**)
{
    Reader reader{100 + (argc - 1)};
    int64_t total = 0;
    for (int64_t i = 1; i <= 20000000; ++i) {
        std::expected<int64_t, ParseError> value = reader.readTwice(i);
        total += value ? *value : (value.error() == ParseError::tooBig ? 7 : 1);
    }
    return static_cast<int>(total % 1000003);
}
