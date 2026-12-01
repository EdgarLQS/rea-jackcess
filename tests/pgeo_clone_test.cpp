// Clones the real PGeo sample verbatim and verifies the copy opens with the same layer list.

#include "rea_jackcess/pgeo/layer_reader.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: pgeo_clone_test <sample.mdb>\n";
        return 2;
    }
    if (!std::filesystem::exists(argv[1])) {
        std::cout << "PGeo sample is missing: " << argv[1] << '\n';
        return 77;
    }
    try {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        auto directory = std::filesystem::temp_directory_path() /
                         ("rea-jackcess-pgeo-clone-" + std::to_string(stamp));
        std::filesystem::create_directories(directory);
        struct Cleanup {
            std::filesystem::path p;
            ~Cleanup() {
                std::error_code ignored;
                std::filesystem::remove_all(p, ignored);
            }
        } cleanup{directory};

        const auto source = rea_jackcess::pgeo::Dataset::open(argv[1]);
        const auto target = directory / "clone.mdb";
        source.clone_to(target);
        if (!std::filesystem::exists(target)) {
            throw std::runtime_error("clone_to did not create the target");
        }
        const auto copy = rea_jackcess::pgeo::Dataset::open(target);
        if (copy.layers().size() != source.layers().size()) {
            throw std::runtime_error("the clone has a different layer count");
        }
        for (const auto& layer : source.layers()) {
            bool found = false;
            for (const auto& candidate : copy.layers()) {
                if (candidate.name == layer.name && candidate.table_name == layer.table_name) {
                    found = true;
                }
            }
            if (!found) {
                throw std::runtime_error("the clone is missing layer " + layer.name);
            }
        }
        std::cout << "PGeo clone test passed (" << source.layers().size() << " layers)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "PGeo clone test failed: " << error.what() << '\n';
        return 1;
    }
}
