#include "guest_fault.h"
#include "win32_compat.h"
using namespace pc::cpu;
extern "C" bool probe(volatile uint8_t *ptr);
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
