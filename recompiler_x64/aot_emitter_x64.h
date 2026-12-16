#pragma once
#include "abi_bridge_x64.h"
#include <atomic>
#include <istream>
#include <memory>
namespace pc::cpu {
struct Chain {
  uint64_t remaining, base, length;
  void **slots;
  const std::atomic_uint64_t *generation;
  uint64_t expected;
};
class Block {
  friend class Dispatcher;
  Block(uint64_t, std::span<const uint32_t>, uint64_t, std::span<void *>);
  void *native() const;
  Result chained(Arm64State &, Memory &, const Bridge &, Chain *) const;
  struct Code;
  std::unique_ptr<Code> code;

public:
  Block(uint64_t pc, std::span<const uint32_t> words);
  Block(uint64_t pc, Service service, uint32_t command);
  ~Block();
  Result run(Arm64State &, Memory &, const Bridge &) const;
};
// Image is the final patched.bin after mod overlays. Offsets are module
// relative.
void restore_gates(std::span<uint8_t>, size_t, std::istream &);
Block rewritten(uint64_t base, std::span<const uint8_t> image, size_t offset,
                size_t count, std::istream &gates);
} // namespace pc::cpu
