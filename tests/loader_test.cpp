#include "guest_loader.h"
#include <cstring>
#include <iostream>
#include <sstream>
using namespace pc::cpu;
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      std::cerr << "failed " #c "\n";                                          \
      return 1;                                                                \
    }                                                                          \
  } while (0)
int main() {
  std::vector<uint8_t> ram(4096, 0xcc), image(512);
  Memory m{0x8000, ram};
  Bridge b;
  auto set = [&](size_t at, uint32_t word) {
    memcpy(image.data() + at, &word, 4);
  };
  auto rejected = [&](LoadOptions opt = {}) {
    auto copy = ram;
    try {
      load(m, m.base, image, opt);
    } catch (const std::invalid_argument &) {
      return copy == ram;
    }
    return false;
  };
  constexpr uint32_t loop = 0x14000000;
  // NRO entry branches over the header. Both text and initialized data use file
  // offsets.
  set(0, 0x14000020);
  set(16, 0x304f524e);
  set(0x24, 132);
  set(0x28, 132);
  set(0x2c, 4);
  set(0x30, 136);
  set(0x34, 4);
  set(0x38, 8);
  set(128, loop);
  set(132, 1);
  set(136, 2);
  uint32_t symbols[] = {128};
  LoadOptions opt;
  opt.exports = symbols;
  auto nro = load(m, m.base, image, opt);
  CHECK(nro.dispatch->cached() == 2 && ram[132] == 1 && ram[136] == 2 &&
        ram[147] == 0);
  set(0x34, 0xffffffff);
  CHECK(rejected());
  // Uncompressed KIP with a separated data segment and zero-initialized BSS.
  image.assign(512, 0);
  set(0, 0x3150494b);
  for (int i = 0; i < 3; i++) {
    set(32 + 16 * i, 16 * i);
    set(36 + 16 * i, 4);
    set(40 + 16 * i, 4);
  }
  set(80, 48);
  set(84, 16);
  set(256, loop);
  set(260, 12);
  set(264, 34);
  auto kip = load(m, m.base, image);
  CHECK(kip.extent == 64 && ram[16] == 12 && ram[32] == 34 && ram[63] == 0);
  image[31] = 1;
  CHECK(rejected());
  // LZ4 literal-only text and a mismatched build-id rejection.
  image.assign(512, 0);
  set(0, 0x304f534e);
  set(12, 1);
  set(16, 256);
  set(24, 4);
  set(36, 4);
  set(52, 4);
  set(96, 5);
  image[256] = 0x40;
  set(257, loop);
  auto nso = load(m, m.base, image);
  CHECK(nso.entry == m.base);
  opt = {};
  opt.patches = "@nsobid FF\n@enabled\n00000000 00000014";
  CHECK(rejected(opt));
  opt.patches = "@enabled\n0g 00"; // Reject a partially parsed hex offset.
  CHECK(rejected(opt));
  opt.patches = "@enabled\nffffffff 00";
  CHECK(rejected(opt));
  // Rewritten SVC gate, then an explicit fps overlay replacing it with a
  // branch.
  opt = {};
  opt.rawTextSize = 4;
  set(0, loop);
  std::istringstream gates("0x100 svc 7 0x0\n");
  opt.gates = &gates;
  Arm64State s{};
  s.pc = m.base;
  auto raw = load(m, m.base, image, opt);
  CHECK(raw.dispatch->run(s, m, b, 1) == Result::unbound);
  opt.gates = nullptr;
  opt.fpsPatches = "@enabled\n00000000 00000014";
  auto fps = load(m, m.base, image, opt);
  CHECK(fps.dispatch->run(s, m, b, 32) == Result::budget);
  // BLR X1 -> RET -> BR X2 -> CBZ, CBNZ, TBZ, TBNZ; skipped words are invalid.
  uint32_t code[] = {0xd63f0020, 0xd61f0040, 0xd65f03c0, 0xb4000040,
                     0,          0xb5000041, 0,          0x36000040,
                     0,          0x37000043, 0,          loop};
  s.x[1] = m.base + 8;
  s.x[2] = m.base + 12;
  s.x[3] = 1;
  Dispatcher branches(m.base, {(uint8_t *)code, sizeof code});
  CHECK(branches.run(s, m, b, 20) == Result::budget && s.pc == m.base + 44 &&
        s.x[30] == m.base + 4);
}
