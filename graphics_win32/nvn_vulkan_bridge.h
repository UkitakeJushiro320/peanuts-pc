#pragma once
#include "abi_bridge_x64.h"
#include <unordered_map>
namespace pc::cpu {
class Channel {
  struct Allocation {
    uint64_t address, size;
  };
  std::unordered_map<uint32_t, Allocation> maps;
  uint32_t handle = 0, threshold = 0;
  std::array<uint32_t, 4> target{};
  std::mutex mutex;

public:
  Result submit(Arm64State &, Memory &, const Bridge &, uint32_t command);
};
} // namespace pc::cpu
