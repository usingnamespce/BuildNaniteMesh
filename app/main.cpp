#include "obj.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;

constexpr std::string_view usage = "Usage: nanite_build <input.obj> --out <output[.nanitemesh]> [--mip0-only] [--no-bvh-lod-prune]\n";

void write_bytes(const fs::path& path, std::span<const std::uint8_t> data) {
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    output.close();
}

fs::path save_single(const fs::path& target, const nanite::BuildResult& data) {
    fs::path out_path = target;
    if (out_path.extension() != ".nanitemesh") {
        out_path += ".nanitemesh";
    }
    fs::path tmp_path = out_path;
    tmp_path += ".tmp";

    for (const auto& p : {out_path, tmp_path}) {
        if (fs::symlink_status(p).type() != fs::file_type::not_found) {
            throw std::runtime_error("Refusing to overwrite: " + p.string());
        }
    }
    if (out_path.has_parent_path()) {
        fs::create_directories(out_path.parent_path());
    }
    try {
        write_bytes(tmp_path, data.bytes);
        fs::rename(tmp_path, out_path);
    } catch (...) {
        std::error_code ignored;
        fs::remove(tmp_path, ignored);
        throw;
    }
    return out_path;
}

} // namespace

int main(int argc, char* argv[]) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    if (argc < 4 || std::string_view(argv[2]) != "--out" || argv[3][0] == '\0') {
        std::cerr << usage;
        return 2;
    }
    nanite::BuildSettings settings;
    for (int i = 4; i < argc; ++i) {
        const std::string_view flag(argv[i]);
        if (flag == "--mip0-only") settings.mip0_only = true;
        else if (flag == "--no-bvh-lod-prune") settings.bvh_lod_prune = false;
        else { std::cerr << usage; return 2; }
    }
    try {
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) throw std::runtime_error("Could not open OBJ input");
        const auto data = nanite::build(read_obj(input), settings);
        const auto written = save_single(argv[3], data);
        std::cout << "Wrote " << written.string() << " (" << data.bytes.size() << " bytes): "
                  << data.clusters << " clusters, " << data.pages << " pages, "
                  << data.nodes << " BVH nodes (maxDepth=" << data.max_bvh_depth
                  << ", winding=" << (data.ccw_outward ? "CCW" : "CW") << ")\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "nanite_build: " << error.what() << '\n';
        return 1;
    }
}
