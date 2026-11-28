#include <cstdint>
#include <cstdio>
#include <vector>

// fopen/fread/fwrite with whole-file reads sized by fseek/ftell: the fast C++ route.
int main()
{
    const char* path = "bobBenchFileIo.tmp";
    std::vector<unsigned char> chunk(65536);
    for (int i = 0; i < 65536; ++i) {
        chunk[static_cast<size_t>(i)] = static_cast<unsigned char>(i % 251);
    }
    FILE* out = std::fopen(path, "wb");
    if (out == nullptr) {
        return 1;
    }
    for (int block = 1; block <= 1024; ++block) {
        std::fwrite(chunk.data(), 1, chunk.size(), out);
    }
    std::fclose(out);
    int64_t total = 0;
    FILE* in = std::fopen(path, "rb");
    std::vector<unsigned char> buffer(65536);
    for (;;) {
        size_t n = std::fread(buffer.data(), 1, buffer.size(), in);
        if (n == 0) {
            break;
        }
        total += static_cast<int64_t>(n) + buffer[7];
    }
    std::fclose(in);
    for (int pass = 1; pass <= 4; ++pass) {
        FILE* file = std::fopen(path, "rb");
        std::fseek(file, 0, SEEK_END);
        long size = std::ftell(file);
        std::fseek(file, 0, SEEK_SET);
        std::vector<unsigned char> whole(static_cast<size_t>(size));
        std::fread(whole.data(), 1, whole.size(), file);
        std::fclose(file);
        total += static_cast<int64_t>(whole.size()) + whole[1000];
    }
    std::fclose(std::fopen(path, "wb"));
    return static_cast<int>(total % 1000003);
}
