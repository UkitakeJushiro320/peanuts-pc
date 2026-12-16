#pragma once
#include <stdint.h>
#ifdef __cplusplus
#define ALIGN_CPU alignas(64)
#else
#define ALIGN_CPU _Alignas(64)
#endif
typedef struct Arm64State {
  ALIGN_CPU uint64_t x[31];
  uint64_t sp;
  ALIGN_CPU uint8_t q[32][16];
  uint64_t pc, tpidr_el0, tpidrro_el0;
  uint32_t nzcv, fpcr, fpsr;
  uint32_t exclusive_size;
  uint64_t exclusive_address, exclusive_value, exclusive_epoch;
} Arm64State;
#undef ALIGN_CPU
