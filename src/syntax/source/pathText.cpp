#include "source/pathText.h"

#include <system_error>

namespace bob {

std::filesystem::path pathFromUtf8(std::string_view text)
{
    try {
        return std::filesystem::path(std::u8string(text.begin(), text.end()));
    }
    catch (const std::system_error&) {
        std::string ascii(text);
        for (char& c : ascii) {
            if (static_cast<unsigned char>(c) >= 0x80) {
                c = '?';
            }
        }
        return std::filesystem::path(ascii);
    }
}

std::string utf8FromPath(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

bool fileExists(const std::filesystem::path& path)
{
    std::error_code error;
    return std::filesystem::exists(path, error);
}

}
