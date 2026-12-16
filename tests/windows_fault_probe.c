#include "win32_compat.h"
#include <stdint.h>
#include <stdbool.h>

// Keep SEH separate from objects needing C++ unwinding.
static __declspec(noinline) void write_guard(volatile uint8_t *ptr) { *ptr = 1; }

bool probe(volatile uint8_t *ptr) {
  __try {
    write_guard(ptr);
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                  ? EXCEPTION_EXECUTE_HANDLER
                  : EXCEPTION_CONTINUE_SEARCH) {
    return true;
  }
  return false;
}
