#include "guest_vmem.h"
#include "win32_compat.h"
using namespace pc::cpu;
int main() {
  for (auto width : {36, 39}) {
    GuestVmem vm(width);
    for (uint64_t a :
         {0x1000ull, 0xf000ull, 0x10000ull, (1ull << width) - 4096}) {
      if (!vm.commit(a, 4096) || !vm.translate(a, 4096, 3) ||
          vm.translate(a, 4097, 1))
        return 1;
      auto ptr = vm.translate(a, 1, 2);
      *ptr = 42;
#ifdef _WIN32
      MEMORY_BASIC_INFORMATION mbi{};
      SYSTEM_INFO info{};
      GetSystemInfo(&info);
      if (!VirtualQuery(ptr, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT ||
          uintptr_t(mbi.AllocationBase) % info.dwAllocationGranularity ||
          uintptr_t(ptr) - uintptr_t(mbi.AllocationBase) != a)
        return 2;
      if (a == 4096 && (!VirtualQuery(ptr + 4096, &mbi, sizeof mbi) ||
                        mbi.State != MEM_RESERVE))
        return 3;
#endif
      if (!vm.protect(a, 4096, GuestVmem::rx) || vm.translate(a, 1, 2) ||
          *vm.translate(a, 1, 5) != 42)
        return 4;
    }
    if (vm.commit(123, 4096) || vm.commit(0x2000, 1) ||
        vm.commit(1ull << width, 4096))
      return 5;
  }
}
