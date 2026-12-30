#include <cstdint>

enum class ParseError { empty, tooBig };

struct Reader {
    int64_t limit;

    int64_t read(int64_t n) const
    {
        if (n % limit == 0) {
            throw ParseError::tooBig;
        }
        return n * 3;
    }

    int64_t readTwice(int64_t n) const { return read(n) + 1; }
};

int main(int argc, char**)
{
    Reader reader{100 + (argc - 1)};
    int64_t total = 0;
    for (int64_t i = 1; i <= 20000000; ++i) {
        try {
            total += reader.readTwice(i);
        }
        catch (ParseError e) {
            total += e == ParseError::tooBig ? 7 : 1;
        }
    }
    return static_cast<int>(total % 1000003);
}
