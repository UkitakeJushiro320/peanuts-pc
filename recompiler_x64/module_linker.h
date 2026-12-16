#pragma once
#include "guest_loader.h"
#include <atomic>
#include <filesystem>
#include <map>
namespace pc::cpu {
struct Object {
  std::string name;
  Image image;
};
struct Thunk {
  Service group;
  uint32_t command;
};
struct Program {
  Module module;
  std::map<std::string, uint64_t> bases, symbols;
};
using Overrides = std::map<std::string, Thunk>;
Program link_modules(Memory &, uint64_t, std::vector<Object>,
                     const Overrides &overrides = {});
Program load_directory(Memory &, uint64_t, const std::filesystem::path &,
                       const Overrides &overrides = {},
                       const std::filesystem::path &modRoot = {},
                       const std::filesystem::path &profile = {},
                       std::atomic<int> *stage = nullptr);
} // namespace pc::cpu
