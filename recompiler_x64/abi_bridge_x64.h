#pragma once
#include "arm64_state.h"
#include <array>
#include <mutex>
#include <span>
#ifdef _WIN32
#define PC_ABI __fastcall
#else
#define PC_ABI
#endif
namespace pc::cpu {
enum class Service : uint32_t { fs, hid, nvdrv, audio, socket, am, vi };
enum class Result : uint32_t { ok, fault, unbound, bad_pc, stopped, budget };
class GuestVmem;
struct Memory {
  uint64_t base;
  std::span<uint8_t> bytes;
  std::mutex lock;
  uint64_t epoch = 0;
  GuestVmem *vm = nullptr;
  uint8_t *map(uint64_t address, size_t length,
               unsigned access = 1) const noexcept;
};
using Handler = Result(PC_ABI *)(Arm64State &, Memory &, uint32_t,
                                 void *) noexcept;
struct Bridge {
  std::array<Handler, 128> svc{};
  std::array<Handler, 7> hle{};
  void *user = nullptr;
  Result invoke(Arm64State &, Memory &, unsigned group,
                uint32_t id) const noexcept;
};
} // namespace pc::cpu
