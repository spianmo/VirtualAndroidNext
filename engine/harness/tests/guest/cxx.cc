// SPDX-License-Identifier: GPL-2.0-or-later
// Guest program: C++ exceptions unwound through several frames (DWARF
// unwinding reads .eh_frame through the engine), RTTI, virtual calls,
// std::function, and the standard containers and algorithms.
#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

struct Shape {
    virtual ~Shape() = default;
    virtual double area() const = 0;
    virtual std::string name() const = 0;
};
struct Rect : Shape {
    double w, h;
    Rect(double a, double b) : w(a), h(b) {}
    double area() const override { return w * h; }
    std::string name() const override { return "rect"; }
};
struct Circle : Shape {
    double r;
    explicit Circle(double a) : r(a) {}
    double area() const override { return 3.25 * r * r; }
    std::string name() const override { return "circle"; }
};

struct Error : std::runtime_error {
    int depth;
    Error(const std::string& m, int d) : std::runtime_error(m), depth(d) {}
};

uint64_t state = 88172645463325252ull;
uint64_t next() {
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

int recurse(int depth, int throw_at) {
    std::string guard = "frame" + std::to_string(depth);  // destroyed while unwinding
    std::vector<int> local(depth + 1, depth);
    if (depth == throw_at) {
        if (depth % 3 == 0) throw Error("custom at " + guard, depth);
        if (depth % 3 == 1) throw std::out_of_range(guard);
        throw depth;
    }
    return recurse(depth + 1, throw_at) + local.back();
}

}  // namespace

int main() {
    int caught = 0, sum = 0;
    for (int i = 0; i < 300; ++i) {
        try {
            sum += recurse(0, i % 40);
        } catch (const Error& e) {
            caught += 1;
            sum += e.depth;
        } catch (const std::exception& e) {
            caught += 2;
            sum += static_cast<int>(std::string(e.what()).size());
        } catch (int d) {
            caught += 3;
            sum += d;
        }
    }
    std::cout << "exceptions caught=" << caught << " sum=" << sum << "\n";

    std::vector<std::unique_ptr<Shape>> shapes;
    for (int i = 0; i < 1000; ++i) {
        if (next() & 1) shapes.push_back(std::make_unique<Rect>(double(next() % 100), double(next() % 50)));
        else shapes.push_back(std::make_unique<Circle>(double(next() % 30)));
    }
    double total = 0;
    std::map<std::string, int> kinds;
    for (const auto& s : shapes) {
        total += s->area();
        kinds[s->name()]++;
        if (dynamic_cast<const Circle*>(s.get())) total += 0.5;
    }
    std::cout << "shapes total=" << total << " rect=" << kinds["rect"] << " circle=" << kinds["circle"] << "\n";

    std::vector<uint64_t> v(200000);
    for (auto& x : v) x = next() % 1000000;
    std::sort(v.begin(), v.end());
    const auto uniq = std::unique(v.begin(), v.end()) - v.begin();
    std::cout << "sort min=" << v.front() << " unique=" << uniq << " acc="
              << std::accumulate(v.begin(), v.begin() + uniq, uint64_t(0)) << "\n";

    std::unordered_map<std::string, int> words;
    std::istringstream text("the quick brown fox jumps over the lazy dog the fox");
    for (std::string w; text >> w;) words[w]++;
    std::vector<std::pair<std::string, int>> wv(words.begin(), words.end());
    std::sort(wv.begin(), wv.end());
    for (const auto& [w, c] : wv) std::cout << w << ":" << c << " ";
    std::cout << "\n";

    std::function<uint64_t(int)> fib = [&](int n) -> uint64_t { return n < 2 ? uint64_t(n) : fib(n - 1) + fib(n - 2); };
    std::cout << "fib(27)=" << fib(27) << "\n";
    std::ostringstream os;
    os.precision(17);
    os << 1.0 / 3.0 << " " << 2.5e-300 << " " << std::hex << 0xdeadbeef;
    std::cout << os.str() << "\n";
    return 0;
}
