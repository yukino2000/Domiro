// SPDX-License-Identifier: MIT
#pragma once

#include "package_verification.hpp"
#include "scene.hpp"

#include <fstream>
#include <iterator>
#include <stdexcept>

inline domiro::SceneAsset read_shader_fixture(const std::filesystem::path& manifest) {
    std::ifstream input(manifest, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read shader fixture manifest");
    const std::string bytes{std::istreambuf_iterator<char>(input), {}};
    const auto package=domiro::package_verification::readShaderPackage(manifest,bytes);
    if (!package) throw std::runtime_error("shader fixture did not contain verified programs");
    return domiro::read_scene(manifest.parent_path()/"scene.render",&package->programs,package->scene);
}
