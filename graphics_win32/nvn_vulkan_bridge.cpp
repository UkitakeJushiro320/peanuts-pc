#include "nvn_vulkan_bridge.h"
#include "boot_trace_harness.h"
#include <cstring>
namespace pc::cpu {
// Inline linear colour target path. Refuse draw methods rather than presenting
// stale pixels as if an unsupported GPU program had completed.
Result Channel::submit(Arm64State &s, Memory &m, const Bridge &bridge,
                       uint32_t cmd) {
  std::lock_guard guard(mutex);
  auto t = BootTrace::current;
  if (t)
    t->event("ioctl", ",\"id\":" + num(cmd));
  auto x = s.x;
  std::unique_lock memory(m.lock);
  switch (cmd & 0xffff) {
  case 0x0101:
    if (!x[0] || x[0] > UINT32_MAX)
      return Result::fault;
    maps.emplace(++handle, Allocation{0, x[0]});
    x[0] = handle;
    return Result::ok;
  case 0x0104: {
    auto it = maps.find(uint32_t(x[0]));
    if (it == maps.end() || !m.map(x[1], it->second.size))
      return Result::fault;
    it->second.address = x[1];
    x[0] = 0;
    return Result::ok;
  }
  case 0x0105:
    return maps.erase(uint32_t(x[0])) ? Result::ok : Result::fault;
  case 0x0016:
  case 0x0019:
    x[0] = int32_t(threshold - uint32_t(x[1])) >= 0 ? 0 : 0xea01;
    return Result::ok;
  case 0x4808:
  case 0x481b:
    break;
  default:
    return Result::unbound;
  }
  auto read = [](const uint8_t *p) {
    uint32_t w;
    memcpy(&w, p, 4);
    return w;
  };
  if (!x[1] || x[1] > 4096)
    return Result::fault;
  auto entries = m.map(x[0], 8 * x[1]);
  if (!entries)
    return Result::fault;
  auto regs = target;
  size_t work = 0;
  for (size_t j = 0; j < x[1]; j++) {
    uint64_t entry;
    memcpy(&entry, entries + 8 * j, 8);
    auto address = entry & 0xfffffffffcull;
    auto count = (entry >> 42) & 0x1fffff;
    if (!count || (work += count) > 0x400000)
      return Result::fault;
    auto p = m.map(address, count * 4);
    if (!p)
      return Result::fault;
    if (t)
      t->event("gpfifo",
               ",\"address\":" + num(address) + ",\"words\":" + num(count));
    for (size_t k = 0; k < count;) {
      auto h = read(p + 4 * k++);
      if (!h)
        continue;
      unsigned mode = h >> 29, method = h & 8191, n = h >> 16 & 8191;
      auto location = [&] {
        return ",\"subchannel\":" + num(h >> 13 & 7) +
               ",\"method\":" + num(method) +
               ",\"byte_offset\":" + num(method * 4) + ",\"header\":" + num(h);
      };
      if (mode != 1 && mode != 3 && mode != 5) {
        if (t)
          t->stop("gpu_packet", location());
        return Result::unbound;
      }
      if (n > count - k)
        return Result::fault;
      for (unsigned l = 0; l < n; l++) {
        auto value = read(p + 4 * k++);
        if (t && t->out.is_open())
          t->event("method", location() + ",\"value\":" + num(value));
        if (method >= 0x200 && method < 0x204)
          regs[method - 0x200] = value;
        else if (method != 0) {
          if (t)
            t->stop("gpu_method", location());
          return Result::unbound;
        }
        if (mode == 1 || (mode == 5 && !l))
          ++method;
      }
    }
  }
  if (!regs[2] || regs[2] % 4 || !regs[3])
    return Result::fault;
  Arm64State call{};
  call.x[0] = (uint64_t(regs[0]) << 32) | regs[1];
  call.x[1] = regs[2] / 4;
  call.x[2] = regs[3];
  memory.unlock();
  auto result = bridge.invoke(call, m, unsigned(Service::nvdrv) + 1, 0);
  if (result == Result::ok) {
    target = regs;
    x[0] = 0;
    x[1] = ++threshold;
  }
  return result;
}
} // namespace pc::cpu
