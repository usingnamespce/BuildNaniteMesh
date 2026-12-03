#include "obj.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;

constexpr std::string_view usage = "Usage: nanite_build <input.obj> --out <output-prefix> [--mip0-only] [--no-bvh-lod-prune]\n";

void write(const fs::path& path, std::span<const std::uint8_t> data) {
    std::ofstream output(path, std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    output.close();
}

void save_pair(const fs::path& prefix, const nanite::BuildResult& data) {
    auto mesh = prefix, bvh = prefix;
    mesh += ".nanitemesh";
    bvh += ".bvh";
    auto mesh_tmp = mesh, bvh_tmp = bvh;
    mesh_tmp += ".tmp";
    bvh_tmp += ".tmp";
    for (const auto& p : {mesh, bvh, mesh_tmp, bvh_tmp})
        if (fs::symlink_status(p).type() != fs::file_type::not_found)
            throw std::runtime_error("Refusing to overwrite: " + p.string());
    if (prefix.has_parent_path()) fs::create_directories(prefix.parent_path());
    bool mesh_renamed = false;
    try {
        write(mesh_tmp, data.mesh_bytes);
        write(bvh_tmp, data.bvh_bytes);
        fs::rename(mesh_tmp, mesh);
        mesh_renamed = true;
        fs::rename(bvh_tmp, bvh);
    } catch (...) {
        std::error_code ignored;
        fs::remove(mesh_tmp, ignored);
        fs::remove(bvh_tmp, ignored);
        if (mesh_renamed) fs::remove(mesh, ignored);
        throw;
    }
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
        save_pair(argv[3], data);
        std::cout << data.clusters << " clusters, " << data.pages << " pages, " << data.nodes << " BVH nodes\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "nanite_build: " << error.what() << '\n';
        return 1;
    }
}
