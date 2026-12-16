#pragma once
#include "block_dispatcher.h"
#include <filesystem>
#include <string_view>
namespace pc::cpu {
struct Module {
  uint64_t entry;
  size_t extent;
  std::unique_ptr<Dispatcher> dispatch;
};
struct Import {
  uint32_t offset;
  Service service;
  uint32_t command;
};
struct LoadOptions {
  uint32_t entry = 0, rawTextSize = 0;
  std::span<const uint32_t> exports{};
  std::span<const Import> imports{};
  std::string_view patches{}, fpsPatches{};
  std::istream *gates = nullptr;
  std::span<const std::filesystem::path> patchRoots{};
};
struct Image {
  std::vector<uint8_t> bytes;
  size_t start, size, roOffset = 0, roSize = 0;
};
Image unpack(std::span<const uint8_t>, const LoadOptions &, size_t limit);
Module load(Memory &, uint64_t base, std::span<const uint8_t> file,
            const LoadOptions &options = {});
} // namespace pc::cpu
