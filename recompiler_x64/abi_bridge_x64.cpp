#include "abi_bridge_x64.h"
#include "boot_trace_harness.h"
#include "guest_vmem.h"
namespace pc::cpu {
uint8_t *Memory::map(uint64_t address, size_t length,
                     unsigned access) const noexcept {
  if (vm)
    return vm->translate(address, length, access);
  auto offset = address - base;
  if (address < base || offset > bytes.size() ||
      length > bytes.size() - offset || !length ||
      address > UINT64_MAX - (length - 1))
    return nullptr;
  return bytes.data() + offset;
}
Result Bridge::invoke(Arm64State &s, Memory &m, unsigned group,
                      uint32_t id) const noexcept {
  Handler call = nullptr;
  if (group == 0 && id && id < svc.size())
    call = svc[id];
  if (group && group <= hle.size())
    call = hle[group - 1];
  try {
    auto t = BootTrace::current;
    if (t)
      t->call(group, id, s, false);
    s.exclusive_size = 0;
    auto result = call ? call(s, m, id, user) : Result::unbound;
    if (t)
      t->call(group, id, s, true, result);
    return result;
  } catch (...) {
    return Result::fault;
  }
}
} // namespace pc::cpu
