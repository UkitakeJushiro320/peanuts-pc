#pragma once
#include "aot_emitter_x64.h"
#include <unordered_map>
#include <vector>
namespace pc::cpu {
// One dispatcher per execution thread. VM-backed snapshots refresh on
// invalidation.
class Dispatcher {
  struct Binding {
    uint64_t pc;
    Service service;
    uint32_t id;
  };
  std::vector<Binding> bindings;
  mutable std::mutex snapshot;
  uint64_t version = UINT64_MAX;
  uint64_t base;
  std::vector<uint32_t> text;
  std::vector<void *> slots;
  std::unordered_map<uint64_t, std::unique_ptr<Block>> blocks;
  void insert(uint64_t, std::unique_ptr<Block>);

public:
  Dispatcher(uint64_t, std::span<const uint8_t>);
  std::unique_ptr<Dispatcher> fork() const;
  void bind(uint64_t, Service, uint32_t);
  void compile(uint64_t);
  Result run(Arm64State &, Memory &, const Bridge &, uint64_t budget);
  size_t cached() const { return blocks.size(); }
};
} // namespace pc::cpu
