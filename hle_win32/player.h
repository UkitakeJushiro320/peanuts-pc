#pragma once
#include "guest_vmem.h"
#include "module_linker.h"
#include "runtime.h"
namespace pc::cpu {
struct Player {
  GuestVmem vm{39};
  Memory memory{0x100000000ull, {}};
  Program program;
  Arm64State state{};
  std::string name;
  std::filesystem::path directory;
  Runtime runtime;
  Player(std::filesystem::path game, const std::filesystem::path &data,
         const std::filesystem::path &profiles);
  Result step(uint64_t budget);
};
} // namespace pc::cpu
