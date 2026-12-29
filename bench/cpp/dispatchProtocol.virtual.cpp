#include <cstdint>
#include <memory>
#include <vector>

struct Shape {
    virtual ~Shape() = default;
    virtual int64_t area(int64_t scale) const = 0;
};

struct Square : Shape {
    explicit Square(int64_t s) : side(s) {}
    int64_t area(int64_t scale) const override { return side * side + scale; }
    int64_t side;
};

struct Box : Shape {
    Box(int64_t w, int64_t h) : width(w), height(h) {}
    int64_t area(int64_t scale) const override { return width * height + scale; }
    int64_t width;
    int64_t height;
};

struct Strip : Shape {
    explicit Strip(int64_t l) : length(l) {}
    int64_t area(int64_t scale) const override { return length - scale; }
    int64_t length;
};

int main()
{
    std::vector<std::unique_ptr<Shape>> shapes;
    int64_t seed = 1;
    for (int64_t i = 1; i <= 1000; ++i) {
        seed = (seed * 16807) % 2147483647;
        if (seed % 3 == 0) {
            shapes.push_back(std::make_unique<Square>(i));
        }
        else if (seed % 3 == 1) {
            shapes.push_back(std::make_unique<Box>(i, 3));
        }
        else {
            shapes.push_back(std::make_unique<Strip>(i));
        }
    }
    int64_t total = 0;
    for (int64_t pass = 1; pass <= 100000; ++pass) {
        for (const auto& shape : shapes) {
            total += shape->area(pass);
        }
    }
    return static_cast<int>(total % 1000003);
}
