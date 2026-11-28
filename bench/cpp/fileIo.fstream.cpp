#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

int main()
{
    const char* path = "bobBenchFileIo.tmp";
    std::vector<char> chunk(65536);
    for (int i = 0; i < 65536; ++i) {
        chunk[static_cast<size_t>(i)] = static_cast<char>(i % 251);
    }
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        for (int block = 1; block <= 1024; ++block) {
            out.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        }
    }
    int64_t total = 0;
    {
        std::ifstream in(path, std::ios::binary);
        std::vector<char> buffer(65536);
        for (;;) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            std::streamsize n = in.gcount();
            if (n == 0) {
                break;
            }
            total += n + static_cast<unsigned char>(buffer[7]);
        }
    }
    for (int pass = 1; pass <= 4; ++pass) {
        std::ifstream in(path, std::ios::binary);
        std::vector<char> whole((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        total += static_cast<int64_t>(whole.size()) + static_cast<unsigned char>(whole[1000]);
    }
    std::ofstream(path, std::ios::binary | std::ios::trunc);
    return static_cast<int>(total % 1000003);
}
