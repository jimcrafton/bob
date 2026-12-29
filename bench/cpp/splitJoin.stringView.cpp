#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

static std::vector<std::string_view> split(std::string_view text, char separator)
{
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        size_t end = text.find(separator, start);
        if (end == std::string_view::npos) {
            parts.push_back(text.substr(start));
            return parts;
        }
        parts.push_back(text.substr(start, end - start));
        start = end + 1;
    }
}

static std::string join(const std::vector<std::string_view>& parts, std::string_view separator)
{
    size_t size = parts.empty() ? 0 : separator.size() * (parts.size() - 1);
    for (std::string_view part : parts) {
        size += part.size();
    }
    std::string text;
    text.reserve(size);
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i != 0) {
            text += separator;
        }
        text += parts[i];
    }
    return text;
}

int main()
{
    std::string line;
    for (int i = 1; i <= 200000; ++i) {
        if (i != 1) {
            line += ',';
        }
        line += std::to_string(i);
    }
    int64_t total = 0;
    for (int pass = 1; pass <= 20; ++pass) {
        std::vector<std::string_view> fields = split(line, ',');
        std::string joined = join(fields, "; ");
        total += static_cast<int64_t>(fields.size() + joined.size()) + static_cast<unsigned char>(joined[pass * 1000]);
    }
    return static_cast<int>(total % 1000003);
}
