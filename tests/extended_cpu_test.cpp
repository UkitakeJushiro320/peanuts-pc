#include "aot_emitter_x64.h"
#include <cstring>
#include <iostream>
using namespace pc::cpu;
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      std::cerr << "Failed: " #x "\n";                                         \
      return 1;                                                                \
    }                                                                          \
  } while (0)
int main() {
  Arm64State s{};
  uint8_t ram[256]{};
  Memory m{0x1000, ram};
  Bridge b;
  auto run = [&](uint32_t word) {
    Block block(s.pc, {&word, 1});
    if (block.run(s, m, b) != Result::ok)
      throw std::runtime_error("fault");
    return s.x[0];
  };
  s.tpidrro_el0 = 91;
  CHECK(run(0xd53bd060) == 91);
  CHECK(run(0xd53be000) == 19200000);
  auto t = run(0xd53be040);
  CHECK(run(0xd53be040) >= t);
  s.x[0] = 42;
  run(0xd51b4400);
  CHECK(run(0xd53b4400) == 42);
  run(0xd5033bbf);
  run(0xd5033f9f);
  run(0xd5033fdf);
  s.x[1] = 1;
  CHECK(run(0xdac01020) == 63);
  CHECK(run(0xdac01420) == 62);
  CHECK(run(0xdac00020) == 1ull << 63);
  CHECK(run(0xdac00420) == 256);
  CHECK(run(0xdac00c20) == 1ull << 56);
  s.x[1] = UINT64_MAX;
  s.x[2] = 2;
  CHECK(run(0x9b427c20) == UINT64_MAX);
  CHECK(run(0x9bc27c20) == 1);
  CHECK(run(0x9b227c20) == UINT64_MAX - 1);
  s.x[1] = 0x12345678;
  run(0x4e040c20);
  CHECK(s.q[0][0] == 0x78 && s.q[0][15] == 0x12);
  for (int i = 0; i < 16; i++) {
    s.q[1][i] = i;
    s.q[2][i] = i + 16;
  }
  run(0x6e022020);
  CHECK(s.q[0][0] == 4 && s.q[0][15] == 19);
  run(0x4e823820);
  CHECK(s.q[0][4] == 16 && s.q[0][8] == 4);
  float x = 2, y = 3, z = 4;
  memcpy(s.q[0], &z, 4);
  memcpy(s.q[1], &x, 4);
  memcpy(s.q[2], &y, 4);
  run(0x4e22cc20);
  memcpy(&z, s.q[0], 4);
  CHECK(z == 10);
  s.x[1] = 0x1000;
  for (int i = 0; i < 32; i++)
    ram[i] = i;
  run(0x4c408020);
  CHECK(s.q[0][15] == 30 && s.q[1][15] == 31);
}
