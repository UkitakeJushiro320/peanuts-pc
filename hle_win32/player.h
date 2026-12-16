#pragma once
#include "boot_trace_harness.h"
#include "guest_vmem.h"
#include "module_linker.h"
#include "runtime.h"
namespace pc::cpu {
// The UI reads only stage during async import. Metadata and summary become
// available after future::get() and after worker shutdown, respectively.
struct BootFeedback {
  std::atomic<int> stage{};
  std::string name, titleId, summary;
  bool profiled = false, detailed = true;
};
struct Player {
  BootTrace trace;
  GuestVmem vm{39};
  Memory memory{0x100000000ull, {}};
  Program program;
  Arm64State state{};
  std::string name, titleId;
  bool profiled = false;
  std::filesystem::path directory;
  Runtime runtime;
  Player(std::filesystem::path game, const std::filesystem::path &data,
         const std::filesystem::path &profiles,
         const std::filesystem::path &output = {}, bool allow = false,
         BootFeedback *feedback = nullptr);
  Result step(uint64_t budget);
};
} // namespace pc::cpu
