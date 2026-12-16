#include "platform.hpp"
#include <new>
#include <stdexcept>
namespace pc {
Region::Region(SIZE_T bytes)
    : data(VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT,
                        PAGE_READWRITE)) {
  if (!data)
    throw std::bad_alloc();
}
void Region::seal(SIZE_T bytes) {
  DWORD old;
  if (!VirtualProtect(data, bytes, PAGE_EXECUTE_READ, &old) ||
      !FlushInstructionCache(GetCurrentProcess(), data, bytes))
    throw std::runtime_error("Cannot seal native code");
}
Region::~Region() { VirtualFree(data, 0, MEM_RELEASE); }
ExceptionHandler::ExceptionHandler(PVECTORED_EXCEPTION_HANDLER callback)
    : token(AddVectoredExceptionHandler(1, callback)) {
  if (!token)
    throw std::runtime_error("Cannot register VEH");
}
ExceptionHandler::~ExceptionHandler() { RemoveVectoredExceptionHandler(token); }
} // namespace pc
#include "guest_fault.h"
namespace pc::cpu {
thread_local GuestFaultScope *GuestFaultScope::current = nullptr;
thread_local GuestFaultScope::Fault GuestFaultScope::last{};
GuestFaultScope::GuestFaultScope(const GuestVmem *vm, const uint64_t *guestPc)
    : previous(current), base(vm ? reinterpret_cast<uintptr_t>(vm->data) : 0),
      length(vm ? vm->size : 0), pc(guestPc) {
  static ExceptionHandler observer([](PEXCEPTION_POINTERS info) -> LONG {
    auto scope = current;
    auto record = info->ExceptionRecord;
    if (scope && record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        record->NumberParameters >= 2) {
      auto offset = record->ExceptionInformation[1] - scope->base;
      if (offset < scope->length) {
        last = {offset, *scope->pc, record->ExceptionInformation[0]};
        OutputDebugStringA("Peanuts: unexpected guest reservation access "
                           "violation; inspect GuestFaultScope::last\n");
      }
    }
    return EXCEPTION_CONTINUE_SEARCH;
  });
  current = this;
}
GuestFaultScope::~GuestFaultScope() { current = previous; }
} // namespace pc::cpu
