#pragma once
#include <atomic>
#include <cstdint>
#include <shared_mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>
namespace pc::cpu {
class GuestFaultScope;
class GuestVmem {
  friend class GuestFaultScope;
  static constexpr uint64_t page = 4096;
  struct Page {
    uint64_t backing;
    unsigned rights;
  };
  uint8_t *data;
  uint64_t size;
  std::unordered_map<uint64_t, Page> pages;
  std::unordered_set<uint64_t> mirrored;
  mutable std::shared_mutex mutex;
  bool valid(uint64_t, uint64_t) const;

public:
  enum { none = 0, r = 1, rw = 3, rx = 5 };
  mutable std::atomic_uint64_t revision{};
  explicit GuestVmem(unsigned bits);
  ~GuestVmem();
  GuestVmem(const GuestVmem &) = delete;
  bool commit(uint64_t, uint64_t, unsigned = rw);
  bool protect(uint64_t, uint64_t, unsigned);
  bool mirror(uint64_t dst, uint64_t src, uint64_t bytes);
  bool unmirror(uint64_t dst, uint64_t src, uint64_t bytes);
  uint8_t *translate(uint64_t, size_t, unsigned) const noexcept;
};
} // namespace pc::cpu
