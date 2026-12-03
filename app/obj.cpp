#include "obj.hpp"

#include <charconv>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {

template<class T> T number(std::string_view token) {
    if (token.starts_with('+')) {
        token.remove_prefix(1);
        if (token.starts_with('-')) throw std::runtime_error("Invalid OBJ number");
    }
    if (token.empty()) throw std::runtime_error("Missing OBJ number");
    T value{};
    const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (ec != std::errc{} || end != token.data() + token.size()) throw std::runtime_error("Invalid or out-of-range OBJ number");
    return value;
}

std::uint32_t index_of(std::string_view text, std::size_t count) {
    const auto index = number<std::int64_t>(text);
    const auto size = static_cast<std::int64_t>(count);
    if (index == 0 || index > size || index < -size) throw std::runtime_error("Invalid OBJ face index");
    return static_cast<std::uint32_t>(index < 0 ? size + index : index - 1);
}

std::uint32_t vertex_of(std::string_view word, const std::array<std::size_t, 3>& counts) {
    const auto separator = word.find('/');
    const auto vertex = index_of(word.substr(0, separator), counts[0]);
    if (separator == word.npos) return vertex;
    word.remove_prefix(separator + 1);
    const auto second = word.find('/');
    if (second != 0) (void)index_of(word.substr(0, second), counts[1]);
    if (second != word.npos) (void)index_of(word.substr(second + 1), counts[2]);
    return vertex;
}

} // namespace

nanite::Mesh read_obj(std::istream& input) {
    nanite::Mesh mesh;
    std::array<std::size_t, 3> counts{};
    std::size_t line_number = 0;
    std::string line;
    while (std::getline(input, line)) {
        ++line_number;
        if (line_number == 1 && line.starts_with("\xef\xbb\xbf")) line.erase(0, 3);
        if (const auto comment = line.find('#'); comment != line.npos) line.erase(comment);
        std::istringstream fields(line);
        std::string kind, token;
        if (!(fields >> kind)) continue;
        try {
            if (kind == "v") {
                nanite::Position pos{};
                for (auto& c : pos) {
                    if (!(fields >> token)) throw std::runtime_error("Expected three position components");
                    c = number<float>(token);
                    if (!std::isfinite(c)) throw std::runtime_error("Non-finite OBJ position");
                }
                if (fields >> token) throw std::runtime_error("Only three-component OBJ positions are supported");
                if (counts[0] == std::numeric_limits<std::uint32_t>::max()) throw std::overflow_error("Too many vertices");
                mesh.positions.push_back(pos);
                ++counts[0];
            } else if (kind == "vt" || kind == "vn") {
                auto& count = counts[kind == "vt" ? 1 : 2];
                if (count == std::numeric_limits<std::uint32_t>::max()) throw std::overflow_error("Too many OBJ attributes");
                ++count;
            } else if (kind == "f") {
                nanite::Triangle face{};
                for (auto& v : face) {
                    if (!(fields >> token)) throw std::runtime_error("Only triangular OBJ faces are supported");
                    v = vertex_of(token, counts);
                }
                if (fields >> token) throw std::runtime_error("Only triangular OBJ faces are supported");
                mesh.triangles.push_back(face);
            }
        } catch (const std::exception& error) {
            throw std::runtime_error("OBJ line " + std::to_string(line_number) + ": " + error.what());
        }
    }
    if (!input.eof()) throw std::runtime_error("Could not read OBJ input");
    return mesh;
}
