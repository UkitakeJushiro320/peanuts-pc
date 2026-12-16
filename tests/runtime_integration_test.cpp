#include "guest_loader.h"
#include "runtime.h"
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <iostream>
#include <thread>
#ifdef PC_PRESENT
#include "../dm/gfx/nvn/dmsh_abi_vk.h"
#include "../dm/gfx/nvn/dmsh_chain.h"
#include "../dm/gfx/nvn/dmsh_chain_vk.h"
#include "presenter.h"
// A minimal SPIR-V 1.0 compute entry point with an empty main().
static void makeLibrary(const std::filesystem::path &file) {
  struct Library {
    dmsh_vk_header h;
    dmsh_vk_entry e;
    dmsh_vk_module m;
    uint32_t code[35];
  };
  Library lib{};
  auto &h = lib.h;
  h.magic = DMSH_VK_LIB_MAGIC;
  h.version = DMSH_VK_LIB_VERSION;
  memcpy(h.chain, DMSH_CHAIN, sizeof DMSH_CHAIN);
  memcpy(h.vk_chain, DMSH_VK_CHAIN, sizeof DMSH_VK_CHAIN);
  h.entry_count = h.mod_count = 1;
  h.entry_off = offsetof(Library, e);
  h.mod_off = offsetof(Library, m);
  h.blob_off = offsetof(Library, code);
  lib.e.key = 42;
  lib.e.stage = DMSH_VK_STAGE_CS;
  lib.e.mod_count = 1;
  constexpr uint32_t words[] = {
      0x07230203, 0x10000, 0,       5,       0, 0x20011, 1,
      0x3000e,    0,       1,       0x5000f, 5, 3,       0x6e69616d,
      0,          0x60010, 3,       17,      1, 1,       1,
      0x20013,    1,       0x30021, 2,       1, 0x50036, 1,
      3,          0,       2,       0x200f8, 4, 0x100fd, 0x10038};
  static_assert(sizeof words == sizeof lib.code);
  memcpy(lib.code, words, sizeof words);
  h.blob_size = lib.m.stored = lib.m.size = sizeof words;
  std::ofstream(file, std::ios::binary).write((const char *)&lib, sizeof lib);
}
#include "headless_surface.h"
#endif
using namespace pc::cpu;
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      std::cerr << "failed: " #x "\n";                                         \
      return 1;                                                                \
    }                                                                          \
  } while (0)
int main(int argc, char **) {
#ifdef PC_PRESENT
  Headless gpu;
  if (argc > 1 && !gpu.init())
    return 77;
#endif
  auto dir = std::filesystem::temp_directory_path() /
             ("pc-test-" +
              std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count()));
  Runtime runtime(dir);
  runtime.buttons = 37;
#ifdef PC_PRESENT
  if (gpu.display) {
    auto path = dir / "dmsh_vk.lib";
    makeLibrary(path);
    auto &display = *gpu.display;
    display.library(path.string().c_str(), nullptr);
    auto first = display.shader(42, 0);
    display.library(path.string().c_str(), nullptr);
    CHECK(first != VK_NULL_HANDLE && first == display.shader(42, 0));
  }
#endif
  uint32_t colors[] = {0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff};
  std::ofstream(dir / "romfs" / "0", std::ios::binary)
      .write((char *)colors, sizeof colors);
  int frames = 0;
  runtime.present = [&](auto pixels, unsigned w, unsigned h) {
    if (w != 2 || h != 2 || memcmp(pixels.data(), colors, sizeof colors))
      throw std::runtime_error("frame mismatch");
#ifdef PC_PRESENT
    if (gpu.display)
      gpu.display->present(pixels, w, h);
#endif
    ++frames;
  };
  constexpr uint64_t base = 0x100000000;
  std::vector<uint8_t> ram(4096, 0xaa);
  Memory memory{base, ram};
  std::vector<uint8_t> nso(0x200);
  auto put = [&](size_t at, uint32_t v) { memcpy(nso.data() + at, &v, 4); };
  put(0, 0x304f534e);
  for (int i = 0; i < 3; i++) {
    put(16 + i * 16, 0x100 + i * 128);
    put(20 + i * 16, i * 128);
    put(24 + i * 16, i ? 0 : 128);
  }
  put(0x3c, 32);
  // Loop; read ROM into x20; poll HID; submit 2x2 pixels; present; exit.
  uint32_t code[] = {0xd2800064, 0xf1000484, 0x54ffffe1, 0x94000015,
                     0x94000016, 0xaa0003f3, 0xaa1403e0, 0xd2800041,
                     0xd2800042, 0x94000013, 0x94000014, 0xd4000141};
  memcpy(nso.data() + 256, code, sizeof code);
  Import imports[] = {{96, Service::fs, 1},
                      {104, Service::hid, 0},
                      {112, Service::nvdrv, 0},
                      {120, Service::vi, 0}};
  LoadOptions opts;
  opts.imports = imports;
  opts.patches = "@enabled\n00000000 840080D2\n@stop\n";
  auto module = load(memory, base, nso, opts);
  CHECK(ram[0] == 0x84 && ram[256] == 0);
  Arm64State state{};
  state.pc = base;
  state.x[0] = state.x[20] = base + 512;
  state.x[1] = 16;
  Result result{};
  // Guest bootstrap executes CreateThread and StartThread SVCs, not a host-only
  // launch.
  std::promise<Result> done;
  auto future = done.get_future();
  runtime.execute = [&](Arm64State &thread, std::stop_token) {
    auto dispatcher = module.dispatch->fork();
    thread.x[20] = thread.x[0];
    thread.x[1] = 16;
    auto status = dispatcher->run(thread, memory, runtime.bridge, 128);
    state = thread;
    done.set_value(status);
  };
  uint32_t boot[] = {0xd4000101, 0xaa0103e0, 0xd4000121, 0xd4000141};
  Dispatcher startup(base + 1024, {(uint8_t *)boot, sizeof boot});
  Arm64State parent{};
  parent.pc = base + 1024;
  parent.x[1] = base;
  parent.x[2] = base + 512;
  parent.x[3] = base + 4096;
  CHECK(startup.run(parent, memory, runtime.bridge, 10) == Result::stopped);
  CHECK(future.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
  result = future.get();
  auto service = [&](unsigned id) {
    return runtime.bridge.invoke(parent, memory, 0, id);
  };
  CHECK(service(0x45) == Result::ok);
  auto signal = parent.x[1];
  memcpy(ram.data() + 800, &parent.x[2], 4);
  parent.x[0] = signal;
  CHECK(service(0x11) == Result::ok);
  parent.x[1] = base + 800;
  parent.x[2] = 1;
  parent.x[3] = 0;
  CHECK(service(0x18) == Result::ok && parent.x[0] == 0);
  std::filesystem::remove_all(dir);
  std::cout << "status " << int(result) << " pc " << std::hex << state.pc
            << " frames " << frames << "\n";
  CHECK(result == Result::stopped && state.x[19] == 37 && frames == 1 &&
        state.x[4] == 0);
  uint32_t loop = 0x14000000;
  Dispatcher d(base, {(uint8_t *)&loop, 4});
  state.pc = base;
  CHECK(d.run(state, memory, runtime.bridge, 100000) == Result::budget &&
        d.cached() == 1);
}
