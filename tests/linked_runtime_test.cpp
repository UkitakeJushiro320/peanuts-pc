#include "player.h"
#ifdef PC_PRESENT
#include "headless_surface.h"
#endif
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
namespace fs = std::filesystem;
using namespace pc::cpu;
using W = uint32_t;
using U = uint64_t;
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      std::cerr << "Failed: " #x "\n";                                         \
      return 1;                                                                \
    }                                                                          \
  } while (0)
// Two small NSOs with MOD0, one undefined symbol, RELA and PLT tables.
void writeModule(fs::path file, bool sdk) {
  std::vector<uint8_t> bytes(0x1100);
  auto write = [&](size_t p, auto v) {
    memcpy(bytes.data() + p, &v, sizeof v);
  };
  write(0, 0x304f534eu);
  write(16, 0x100u);
  write(24, 0x1000u);
  write(32, 0x1100u);
  write(36, 0x1000u);
  write(48, 0x1100u);
  write(52, 0x1000u);
  auto word = [&](unsigned p, W v) { write(0x100 + p, v); };
  auto ptr = [&](unsigned p, U v) { write(0x100 + p, v); };
  word(0, sdk ? 0xd65f03c0 : 0x14000008);
  word(4, 0x80);
  word(0x20, 0xd40000e1);
  word(0x24, 0xd4000421);
  word(0x28, 0xd40000e1);
  word(0x80, 0x30444f4d);
  word(0x84, 0x80);
  unsigned pos = 0x100;
  auto tag = [&](U k, U v) {
    ptr(pos, k);
    ptr(pos + 8, v);
    pos += 16;
  };
  tag(6, 0x200);
  tag(5, 0x230);
  tag(10, 8);
  tag(11, 24);
  word(0x218, 1);
  word(0x21c, sdk ? 0x10012 : 0x12);
  ptr(0x220, 0);
  memcpy(bytes.data() + 0x331, "render", 7);
  if (!sdk) {
    tag(7, 0x300);
    tag(8, 72);
    tag(23, 0x348);
    tag(2, 24);
    tag(20, 7);
    unsigned n = 0;
    for (W type : {1027, 257, 1025, 1026}) {
      auto off = 0x300 + n * 24;
      ptr(off, 0x400 + n * 8);
      ptr(off + 8, (type == 1027 ? 0 : 1ull << 32) | type);
      ptr(off + 16, n == 0 ? 32 : n == 1 ? 4 : 0);
      ++n;
    }
  }
  std::ofstream(file, std::ios::binary)
      .write((char *)bytes.data(), bytes.size());
}
int main(int argc, char **) {
#ifdef PC_PRESENT
  Headless gpu;
  if (argc > 1 && !gpu.init())
    return 77;
#endif
  auto dir = fs::temp_directory_path() /
             ("linked-test-" +
              std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  struct Cleanup {
    fs::path path;
    ~Cleanup() {
      std::error_code e;
      fs::remove_all(path, e);
    }
  } cleanup{dir};
  writeModule(dir / "sdk", true);
  writeModule(dir / "main", false);
  Player p(dir, dir / "data", dir);
  auto &m = p.memory;
  auto &vm = p.vm;
  auto at = p.program.bases.at("main"), sdk = p.program.bases.at("sdk");
  auto read = [&](U a) {
    U v;
    memcpy(&v, m.map(a, 8), 8);
    return v;
  };
  CHECK(sdk == at + 4096 && p.program.symbols.at("render") == sdk);
  CHECK(read(at + 0x400) == at + 32 && read(at + 0x408) == sdk + 4 &&
        read(at + 0x410) == sdk && read(at + 0x418) == sdk);
  CHECK(p.step(8) == Result::stopped);
  CHECK(!m.map(at, 1, 2));
  CHECK(!m.map(p.state.sp - 0x200001, 1));
  // Alias write to executable backing forces an exit and a recompile.
  U alias = 0x200000000;
  CHECK(vm.mirror(alias, at, 4096) && vm.protect(alias, 4096, 3));
  W code = 0x14000000;
  memcpy(m.map(alias, 4, 2), &code, 4);
  p.state.pc = at;
  CHECK(p.step(8) == Result::budget && p.state.pc == at);
  CHECK(vm.unmirror(alias, at, 4096));
  auto &rt = p.runtime;
  auto &s = p.state;
  auto tls = s.tpidrro_el0;
  auto write = [&](U addr, auto v) {
    memcpy(m.map(addr, sizeof v, 2), &v, sizeof v);
  };
  auto request = [&](W session, W command, std::initializer_list<U> args) {
    std::array<W, 64> data{};
    data[0] = 4;
    data[1] = 6 + W(args.size() * 2);
    data[4] = 0x49434653;
    data[6] = command;
    unsigned j = 8;
    for (auto arg : args) {
      memcpy(&data[j], &arg, 8);
      j += 2;
    }
    write(tls, data);
    s.x[0] = session;
    s.pc = at + 0x24;
    return p.step(4) == Result::stopped && s.x[0] == 0 &&
           read(tls + 16) == 0x4f434653 && read(tls + 24) == 0;
  };
  auto sm = rt.ipc.connect("sm:");
  CHECK(request(sm, 1, {0x767264766e}));
  W nv = W(read(tls + 8) >> 32);
  CHECK(nv != 0);
  U entries = tls + 256, commands = tls + 512, colors = tls + 768;
  write(colors, U(0xff00ff00ff0000ffull));
  write(commands, std::array<W, 5>{(1u << 29) | (4u << 16) | 0x200,
                                   W(colors >> 32), W(colors), 8, 1});
  write(entries, commands | (5ull << 42));
  CHECK(request(nv, 0x4808, {entries, 1}));
  bool presented = false;
  rt.present = [&](auto pixels, W width, W height) {
#ifdef PC_PRESENT
    if (gpu.display)
      gpu.display->present(pixels, width, height);
#endif
    presented = width == 2 && height == 1 && pixels[0] == 0xff0000ff &&
                pixels[1] == 0xff00ff00;
  };
  CHECK(request(rt.ipc.connect("vi:u"), 0, {}) && presented);
  CHECK(request(rt.ipc.connect("hid"), 0, {}));
  // TIPC command zero and every HIPC descriptor class.
  std::array<W, 32> packet{};
  packet[0] = 0x11110010;
  packet[1] = 2u << 10;
  packet[2] = 16u << 16;
  packet[3] = 16;
  for (int i = 0; i < 3; i++) {
    packet[4 + i * 3] = 32;
    packet[5 + i * 3] = W(64 + i * 32);
  }
  packet[13] = 192;
  packet[14] = 64u << 16;
  auto parsed = Message::parse(packet, false);
  CHECK(parsed.tipc && parsed.command == 0 && parsed.buffers.size() == 5 &&
        parsed.buffers[4].size == 64);
  packet[1] = 0x3ff;
  bool bad = false;
  try {
    Message::parse(packet, false);
  } catch (const std::invalid_argument &) {
    bad = true;
  }
  CHECK(bad);
  // Convert SM to domain and create a child HID session in that domain.
  std::array<W, 64> domain{};
  domain[0] = 5;
  domain[1] = 6;
  domain[4] = 0x49434653;
  write(tls, domain);
  s.x[0] = sm;
  s.pc = at + 0x24;
  CHECK(p.step(4) == Result::stopped && read(tls + 32) == 1);
  domain.fill(0);
  domain[0] = 4;
  domain[1] = 12;
  domain[4] = 1;
  domain[5] = 1;
  domain[8] = 0x49434653;
  domain[10] = 1;
  domain[12] = 0x646968;
  write(tls, domain);
  s.x[0] = sm;
  s.pc = at + 0x24;
  CHECK(p.step(4) == Result::stopped && read(tls + 16) == 1 &&
        read(tls + 56) == 2);
  domain[5] = 2;
  domain[10] = 0;
  write(tls, domain);
  rt.buttons = 0x1234;
  s.x[0] = sm;
  s.pc = at + 0x24;
  CHECK(p.step(4) == Result::stopped && read(tls + 48) == 0x1234);

  std::cout << "Multi-NSO RELA, VM, CMIF, GPFIFO and VI passed\n";
}
