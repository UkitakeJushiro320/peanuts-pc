#include "guest_fault.h"
#include "win32_compat.h"
using namespace pc::cpu;
// Keep SEH separate from objects needing C++ unwinding.
static bool probe(volatile uint8_t *ptr) {
  __try {
    *ptr = 1;
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                  ? EXCEPTION_EXECUTE_HANDLER
                  : EXCEPTION_CONTINUE_SEARCH) {
    return true;
  }
  return false;
}
int main() {
  GuestVmem vm(36);
  uint64_t pc = 123;
  if (!vm.commit(4096, 4096))
    return 1;
  auto guard = vm.translate(4096, 1, 1) + 4096;
  {
    GuestFaultScope scope(&vm, &pc);
    if (!probe(guard) || GuestFaultScope::last.address != 8192 ||
        GuestFaultScope::last.pc != 123 || GuestFaultScope::last.access != 1)
      return 2;
  }
  pc = 456;
  if (!probe(guard) || GuestFaultScope::last.pc != 123)
    return 3;
}
