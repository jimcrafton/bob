#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

// The input of the jsonParse benchmark: about `size` bytes of records, the same on every run.
class JsonInput {
public:
    static void write(const std::filesystem::path& path, size_t size)
    {
        JsonInput input;
        input.text_ = "[\n";
        for (int id = 1; input.text_.size() < size; ++id) {
            if (id != 1) {
                input.text_ += ",\n";
            }
            input.addRecord(id);
        }
        input.text_ += "\n]\n";
        std::ofstream file(path, std::ios::binary);
        file << input.text_;
    }

private:
    int random(int limit)
    {
        seed_ = seed_ * 16807 % 2147483647;
        return static_cast<int>(seed_ % limit);
    }

    std::string word(int shortest, int longest)
    {
        std::string result;
        for (int left = shortest + random(longest - shortest + 1); left > 0; --left) {
            result += static_cast<char>('a' + random(26));
        }
        return result;
    }

    void addRecord(int id)
    {
        text_ += "  {\"id\": " + std::to_string(id) + ", \"name\": \"" + word(3, 10) + " " + word(4, 14) + "\", \"active\": ";
        text_ += random(2) == 0 ? "true" : "false";
        text_ += ", \"score\": " + std::to_string(random(2000) - 1000) + (random(2) == 0 ? ".25" : ".5") + ", \"tags\": [";
        for (int i = random(5); i > 0; --i) {
            text_ += "\"" + word(3, 9) + (i > 1 ? "\", " : "\"");
        }
        text_ += "], \"address\": {\"city\": \"" + word(4, 12) + "\", \"zip\": " + std::to_string(10000 + random(89999)) + "}, \"note\": ";
        text_ += random(3) == 0 ? "null" : "\"" + word(5, 20) + " \\\"" + word(2, 8) + "\\\"\\n" + word(10, 40) + "\"";
        text_ += "}";
    }

    std::string text_;
    int64_t seed_ = 1;
};
