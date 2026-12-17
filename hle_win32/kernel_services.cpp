#include "boot_trace_harness.h"
#include "guest_vmem.h"
#include "runtime.h"
#include <cstring>
namespace pc::cpu {
Result Runtime::kernelCall(Arm64State &s, Memory &m, uint32_t id) {
  if (id == 6) { // QueryMemory: X0 = MemoryInfo*, X2 = address, X1 returns PageInfo.
    if (!m.vm)
      return Result::unbound;
    std::lock_guard guard(m.lock);
    auto out = m.map(s.x[0], sizeof(GuestVmem::MemoryInfo), 2);
    if (!out)
      return Result::fault;
    auto info = m.vm->query(s.x[2]);
    std::memcpy(out, &info, sizeof info);
    ++m.epoch;
    s.x[0] = s.x[1] = 0;
    return Result::ok;
  }
  if (id == 0x29) {
    switch (s.x[1]) {
    case 2:
      s.x[1] = aliasBase;
      break;
    case 3:
      s.x[1] = aliasSize;
      break;
    case 4:
      s.x[1] = heapBase;
      break;
    case 5:
      s.x[1] = heapLimit;
      break;
    case 12:
      s.x[1] = aliasBase;
      break;
    case 13:
      s.x[1] = stackBase ? stackBase + stackSize - aliasBase : 0;
      break;
    case 14:
      s.x[1] = stackBase;
      break;
    case 15:
      s.x[1] = stackSize;
      break;
    default:
      return Result::unbound;
    }
    if (!s.x[1])
      return Result::unbound;
    s.x[0] = 0;
    return Result::ok;
  }
  if (id == 0x21)
    return ipc.request(s, m, bridge);
  if (id == 0x1f) {
    std::string name;
    {
      std::lock_guard guard(m.lock);
      for (unsigned i = 0; i < 12; i++) {
        auto p = m.map(s.x[1] + i, 1);
        if (!p)
          return Result::fault;
        if (!*p)
          break;
        name += char(*p);
      }
    }
    s.x[1] = ipc.connect(name);
    if (auto t = BootTrace::current) {
      auto fields =
          ",\"service\":" + quote(name) + ",\"handle\":" + num(s.x[1]);
      t->event("connect", fields);
      if (!s.x[1]) {
        t->stop("connect", fields);
        return Result::unbound;
      }
    }
    s.x[0] = s.x[1] ? 0 : 0xf601;
    return Result::ok;
  }
  if (id == 0x16 && ipc.close(uint32_t(s.x[0]))) {
    s.x[0] = 0;
    return Result::ok;
  }
  if (id == 2 || id == 4 || id == 5) {
    if (!m.vm)
      return Result::unbound;
    std::lock_guard guard(m.lock);
    auto x = s.x;
    bool ok = id == 2   ? m.vm->protect(x[0], x[1], unsigned(x[2]))
              : id == 4 ? m.vm->mirror(x[0], x[1], x[2])
                        : m.vm->unmirror(x[0], x[1], x[2]);
    s.x[0] = ok ? 0 : 0xd401;
    return Result::ok;
  }
  return control(s, m, id);
}
} // namespace pc::cpu
