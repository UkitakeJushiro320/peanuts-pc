#pragma once
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>
namespace pc::cpu {
// Image is the decoded NSO in memory-offset order, excluding BSS and header.
void apply_ips(std::span<uint8_t> image, std::span<const uint8_t> patch);
void apply_build_patches(std::span<uint8_t> image,
                         std::span<const uint8_t> build,
                         std::span<const std::filesystem::path> roots);
} // namespace pc::cpu
