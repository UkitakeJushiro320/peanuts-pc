#pragma once
#include "abi_bridge_x64.h"
#include <atomic>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <string_view>
namespace pc::cpu {
struct BootOptions {
  std::filesystem::path game, output;
  bool allow = false, headless = false, trace = false;
  BootOptions(int, char **);
};
std::string quote(std::string_view);
inline std::string num(uint64_t v) { return std::to_string(v); }
struct BootTrace {
  static inline thread_local BootTrace *current = nullptr;
  Memory *memory = nullptr;
  static inline thread_local Arm64State *guest = nullptr;
  struct Scope {
    BootTrace *old = current;
    Arm64State *prior = guest;
    Scope(BootTrace *t, Arm64State *s = nullptr) {
      current = t;
      guest = s;
    }
    ~Scope() {
      current = old;
      guest = prior;
    }
  };
  std::set<uint64_t> visited;
  std::map<uint64_t, std::string> presents;
  void enter(uint64_t pc, uint32_t opcode);
  std::ofstream out;
  std::mutex mutex;
  uint64_t seq = 0;
  std::map<uint64_t, std::pair<std::string, uint64_t>> modules;
  std::map<uint64_t, std::string> symbols;
  std::atomic<uint64_t> blocks{}, svcs{}, handled{}, missing{}, shaders{},
      frames{}, stubbed{};
  std::atomic<bool> halted{};
  bool allow;
  bool detailed = true;
  std::string *finalSummary = nullptr;
  std::string first;
  BootTrace(const std::filesystem::path &, bool);
  ~BootTrace();
  void event(std::string_view, std::string fields = {});
  void stop(std::string_view, std::string fields = {});
  void call(unsigned, uint32_t, const Arm64State &, bool, Result = Result::ok);
};
} // namespace pc::cpu
