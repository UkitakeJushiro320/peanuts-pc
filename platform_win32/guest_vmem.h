#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <span>
#include <map>
#include <unordered_set>
namespace pc::cpu {
class GuestFaultScope;
class GuestVmem {
  friend class GuestFaultScope;
  static constexpr uint64_t page = 4096;
  struct Page {
    uint64_t backing;
    unsigned rights, state;
  };
  uint8_t *data;
  uint64_t size;
  std::map<uint64_t, Page> pages;
  std::unordered_set<uint64_t> mirrored;
  mutable std::shared_mutex mutex;
  bool valid(uint64_t, uint64_t) const;

public:
  enum { none = 0, r = 1, rw = 3, rx = 5 };
  mutable std::atomic_uint64_t revision{};
  explicit GuestVmem(unsigned bits);
  ~GuestVmem();
  GuestVmem(const GuestVmem &) = delete;
  enum State : uint32_t { code = 3, codeData = 4, heap = 5, stack = 11, tls = 12, inaccessible = 16 };
  struct MemoryInfo {
    uint64_t base, length;
    uint32_t state, attributes, permission, ipc, device, reserved;
  };
  static_assert(sizeof(MemoryInfo) == 40 && offsetof(MemoryInfo, permission) == 24);
  MemoryInfo query(uint64_t address) const;
  bool commit(uint64_t, uint64_t, unsigned = rw, State = heap);
  bool protect(uint64_t, uint64_t, unsigned);
  bool mirror(uint64_t dst, uint64_t src, uint64_t bytes);
  bool unmirror(uint64_t dst, uint64_t src, uint64_t bytes);
  uint8_t *translate(uint64_t, size_t, unsigned) const noexcept;
};
} // namespace pc::cpu
