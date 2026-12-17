#include "aot_emitter_x64.h"
#include <cstring>
#include <iostream>
#include <sstream>
using namespace pc::cpu;
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      std::cerr << "failed: " #c "\n";                                         \
      return 1;                                                                \
    }                                                                          \
  } while (0)
int main() {
  alignas(16) uint8_t bytes[32]{};
  Memory m{0x1000, bytes};
  Arm64State s{};
  Bridge b;
  b.svc[1] = [](Arm64State &s, Memory &, uint32_t id, void *) noexcept {
    s.x[1] = s.x[0] + id;
    return Result::ok;
  };
  uint32_t words[] = {0xd2800500, 0x91000800, 0xd4000021};
  Block block(0, words);
  CHECK(block.run(s, m, b) == Result::ok);
  CHECK(s.x[0] == 42 && s.x[1] == 43 && s.pc == 12);
  CHECK(block.run(s, m, b) == Result::bad_pc);
  words[2] = 0x14000042;
  std::istringstream gates("0x120\tsvc\t1\t0x8\n");
  s.pc = 0;
  s.x[1] = 0;
  auto patched = rewritten(
      0, {reinterpret_cast<uint8_t *>(words), sizeof words}, 0, 3, gates);
  CHECK(patched.run(s, m, b) == Result::ok && s.x[1] == 43);
  auto run = [&](std::initializer_list<uint32_t> ops) {
    return Block(s.pc, {ops.begin(), ops.size()}).run(s, m, b);
  };
  s.x[1] = 0x1000;
  CHECK(run({0xf9000020, 0xc85f7c20, 0x91000400, 0xc802fc20, 0xf9400023}) ==
        Result::ok);
  CHECK(s.x[2] == 0 && s.x[3] == 43);
  CHECK(run({0xf100ac7f, 0x54000040}) == Result::ok);
  CHECK(s.nzcv == 0x60000000 && s.pc == 44);
  s.x[1] = 0x1020;
  CHECK(run({0xf9400023}) == Result::fault && s.pc == 44);
  float x = 2, y = 3, z;
  memcpy(s.q[1], &x, 4);
  memcpy(s.q[2], &y, 4);
  CHECK(run({0x1e222820}) == Result::ok);
  memcpy(&z, s.q[0], 4);
  CHECK(z == 5);
  CHECK(run({0xd4000041}) == Result::unbound);
  b.hle[0] = b.svc[1];
  s.x[30] = 128;
  CHECK(Block(s.pc, Service::fs, 10).run(s, m, b) == Result::ok &&
        s.pc == 128 && s.x[1] == 53);
  s.x[3] = 3;
  CHECK(run({0x9b037c04, 0xcb030085, 0x4a0400a6}) == Result::ok);
  CHECK(s.x[4] == 129 && s.x[5] == 126 && s.x[6] == 255);
  s.x[1] = 0xabc;
  s.x[2] = 0;
  CHECK(run({0x9ac20c20, 0xd3442c20}) == Result::ok && s.x[0] == 0xab);
  CHECK(run({0xb37c1c20}) == Result::ok && s.x[0] == 0xbcb);
  s.tpidr_el0 = 0x7654;
  CHECK(run({0xd53bd040}) == Result::ok && s.x[0] == s.tpidr_el0);
  s.x[1] = 0x1000;
  CHECK(run({0x4e22d420, 0xad000420, 0xad400c22}) == Result::ok);
  CHECK(!memcmp(s.q[0], s.q[2], 16) && !memcmp(s.q[1], s.q[3], 16));
  CHECK(run({0x4c007020, 0x4c407020}) == Result::ok);
  s.x[2] = 5;
  s.x[0] = 7;
  CHECK(run({0xf8220023}) == Result::ok);
  auto old = s.x[3];
  s.x[2] = old + 5;
  CHECK(run({0xc8a27c20, 0xf9400023}) == Result::ok && s.x[3] == 7);
  CHECK(run({0xc85f7c20, 0xf9000020, 0xc802fc20}) == Result::ok && s.x[2] == 1);
  bool rejected = false;
  try {
    run({0xffffffff});
  } catch (const std::invalid_argument &) {
    rejected = true;
  }
  CHECK(rejected);
  std::cout << "x64 block, gate, SVC, HLE, flags, memory, exclusive access and "
               "FP passed\n";
}
