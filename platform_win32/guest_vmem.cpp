#include "guest_vmem.h"
#include <mutex>
#include <stdexcept>
#ifdef _WIN32
#include "win32_compat.h"
#else
#include <sys/mman.h>
#endif
namespace pc::cpu {
GuestVmem::GuestVmem(unsigned bits) {
  if (bits != 36 && bits != 39)
    throw std::invalid_argument("address width");
  size = 1ull << bits;
#ifdef _WIN32
  SYSTEM_INFO info{};
  GetSystemInfo(&info);
  if (info.dwPageSize != page || !info.dwAllocationGranularity ||
      size % info.dwAllocationGranularity)
    throw std::runtime_error("Unsupported Windows VM granularity");
  // One aligned reservation. MEM_COMMIT inside it uses dwPageSize, not
  // dwAllocationGranularity.
  data = (uint8_t *)VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_NOACCESS);
  if (!data)
    throw std::bad_alloc();
#else
  data = (uint8_t *)mmap(nullptr, size, PROT_NONE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (data == MAP_FAILED)
    throw std::bad_alloc();
#endif
}
GuestVmem::~GuestVmem() {
#ifdef _WIN32
  VirtualFree(data, 0, MEM_RELEASE);
#else
  munmap(data, size);
#endif
}
bool GuestVmem::valid(uint64_t a, uint64_t n) const {
  return a && n && a % page == 0 && n % page == 0 && a < size && n <= size - a;
}
GuestVmem::MemoryInfo GuestVmem::query(uint64_t address) const {
  std::shared_lock lock(mutex);
  if (address >= size)
    return {size, uint64_t(0) - size, inaccessible};
  const auto key = address - address % page;
  auto it = pages.lower_bound(key);
  // Jump directly across sparse holes, including the gap before the first NSO.
  if (it == pages.end() || it->first != key) {
    auto end = it == pages.end() ? size : it->first;
    auto start = it == pages.begin() ? 0 : std::prev(it)->first + page;
    return {start, end - start};
  }
  const auto &entry = it->second;
  auto same = [&](const Page &p) {
    return p.rights == entry.rights && p.state == entry.state;
  };
  auto start = key, end = key + page;
  for (auto left = it; left != pages.begin();) {
    --left;
    if (left->first + page != start || !same(left->second))
      break;
    start -= page;
  }
  while (++it != pages.end() && it->first == end && same(it->second))
    end += page;
  return {start, end - start, entry.state, 0, entry.rights};
}
bool GuestVmem::commit(uint64_t a, uint64_t n, unsigned rights, State state) {
  std::unique_lock l(mutex);
  if (!valid(a, n) ||
      (rights != rw && rights != r && rights != none && rights != rx))
    return false;
  for (auto i = a; i < a + n; i += page)
    if (pages.contains(i))
      return false;
  // Guest execute permission never grants host execute permission. Only the
  // emitter owns executable buffers.
#ifdef _WIN32
  if (VirtualAlloc(data + a, n, MEM_COMMIT, PAGE_READWRITE) != data + a)
    return false;
#else
  if (mprotect(data + a, n, PROT_READ | PROT_WRITE))
    return false;
#endif
  for (auto i = a; i < a + n; i += page)
    pages.emplace(i, Page{i, rights, state});
  ++revision;
  return true;
}
bool GuestVmem::protect(uint64_t a, uint64_t n, unsigned rights) {
  std::unique_lock l(mutex);
  if (!valid(a, n) ||
      (rights != rw && rights != rx && rights != r && rights != none))
    return false;
  for (auto i = a; i < a + n; i += page)
    if (!pages.contains(i))
      return false;
  for (auto i = a; i < a + n; i += page)
  {
    auto &p = pages.at(i);
    p.rights = rights;
    if (p.state == codeData || p.state == code)
      p.state = rights == rw ? codeData : code;
  }
  ++revision;
  return true;
}
bool GuestVmem::mirror(uint64_t dst, uint64_t src, uint64_t n) {
  std::unique_lock l(mutex);
  if (!valid(dst, n) || !valid(src, n) || !(dst + n <= src || src + n <= dst))
    return false;
  for (uint64_t i = 0; i < n; i += page)
    if (pages.contains(dst + i) || !pages.contains(src + i) ||
        pages.at(src + i).backing != src + i)
      return false;
  for (uint64_t i = 0; i < n; i += page) {
    pages.emplace(dst + i, Page{src + i, pages.at(src + i).rights, stack});
    mirrored.insert(src + i);
  }
  ++revision;
  return true;
}
bool GuestVmem::unmirror(uint64_t dst, uint64_t src, uint64_t n) {
  std::unique_lock l(mutex);
  if (!valid(dst, n) || !valid(src, n) || dst == src)
    return false;
  for (uint64_t i = 0; i < n; i += page)
    if (!pages.contains(dst + i) || pages.at(dst + i).backing != src + i)
      return false;
  for (uint64_t i = 0; i < n; i += page)
    pages.erase(dst + i);
  ++revision;
  return true;
}
uint8_t *GuestVmem::translate(uint64_t a, size_t n,
                              unsigned access) const noexcept {
  std::shared_lock l(mutex);
  if (!n || a >= size || n > size - a)
    return nullptr;
  auto first = a - a % page;
  uint64_t physical = 0;
  for (auto i = first; i < a + n; i += page) {
    auto it = pages.find(i);
    if (it == pages.end() || (it->second.rights & access) != access)
      return nullptr;
    if (i == first)
      physical = it->second.backing;
    else if (it->second.backing != physical + i - first)
      return nullptr;
  }
  // An RW alias may refer to an RX page. Treat writable translations as
  // invalidating when there are aliases, before exposing the pointer.
  if (access & 2) {
    for (auto i = first; i < a + n; i += page) {
      auto b = pages.at(i).backing;
      if (b != i || mirrored.contains(i)) {
        ++revision;
        break;
      }
    }
  }
  return data + physical + (a - first);
}
} // namespace pc::cpu
