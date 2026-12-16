#include "win32_compat.h"
#include <stdint.h>
#include <stdbool.h>

// Keep SEH separate from objects needing C++ unwinding.
__declspec(noinline) bool probe(volatile uint8_t *ptr) {
  __try {
    *ptr = 1;
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION
                  ? EXCEPTION_EXECUTE_HANDLER
                  : EXCEPTION_CONTINUE_SEARCH) {
    return true;
  }
  return false;
}
