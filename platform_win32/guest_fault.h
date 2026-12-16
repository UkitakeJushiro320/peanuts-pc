#pragma once
#include "guest_vmem.h"
namespace pc::cpu {
// VM accesses normally fail in translate(). Unexpected host faults are
// diagnostic only: never resume a faulting instruction or swallow a host AV.
class GuestFaultScope {
  GuestFaultScope *previous;
  uintptr_t base;
  uint64_t length;
  const uint64_t *pc;
  static thread_local GuestFaultScope *current;

public:
  struct Fault {
    uint64_t address, pc, access;
  };
  static thread_local Fault last;
  GuestFaultScope(const GuestVmem *, const uint64_t *);
  ~GuestFaultScope();
  GuestFaultScope(const GuestFaultScope &) = delete;
  GuestFaultScope &operator=(const GuestFaultScope &) = delete;
};
} // namespace pc::cpu
