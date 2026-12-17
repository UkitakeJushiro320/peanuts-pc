#pragma once
#include "abi_bridge_x64.h"
#include "filesystem_service.h"
#include "ipc_dispatcher.h"
#include "nvn_vulkan_bridge.h"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>
namespace pc::cpu {
// Compact register ABI for desktop imports. Each guest thread owns its context.
class Runtime {
  std::filesystem::path root;
  std::vector<uint32_t> frame;
  uint32_t width{}, height{};
  std::mutex display, kernel;
  struct Event;
  struct Thread {
    Arm64State state{};
    std::jthread worker;
  };
  struct Waiter {
    uint32_t tag;
    std::shared_ptr<Event> ready;
  };
  std::unordered_map<uint64_t, std::deque<Waiter>> mutexes;
  std::unordered_map<uint32_t, std::shared_ptr<Event>> events;
  uint64_t nextFrame{}, heapCommitted{};
  std::unordered_map<uint32_t, std::unique_ptr<Thread>> threads;
  uint32_t nextHandle = 0x100;
  Result kernelCall(Arm64State &, Memory &, uint32_t);
  std::condition_variable changed;
  Result control(Arm64State &, Memory &, uint32_t);

  static Result PC_ABI svc(Arm64State &, Memory &, uint32_t, void *) noexcept;
  template <Service S>
  static Result PC_ABI call(Arm64State &, Memory &, uint32_t, void *) noexcept;

public:
  FilesystemService files;
  Channel channel;
  Ipc ipc;
  Bridge bridge;
  uint32_t fpsLimit{}, operationMode = 1;
  uint64_t aliasBase{}, aliasSize{}, stackBase{}, stackSize{},
      tlsBase = 0x1000100000ull;
  uint64_t heapBase{}, heapLimit{};
  std::function<void(Arm64State &, std::stop_token)> execute;
  std::function<void(uint64_t, int)> shader;
  std::function<int(std::span<uint8_t>, bool)> local;
  ~Runtime();
  std::atomic<uint64_t> buttons{};
  std::atomic<bool> active{true};
  std::function<void(std::span<const uint32_t>, uint32_t, uint32_t)> present;
  std::function<void(std::span<const uint8_t>)> audio;
  explicit Runtime(std::filesystem::path);
};
} // namespace pc::cpu
