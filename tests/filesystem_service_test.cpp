#include "fs_fixture.h"
#include "runtime.h"
using namespace pc::cpu;
int main() {
  Workspace w("pc-fs-");
  Runtime r(w.root);
  std::ofstream(w.root / "romfs" / "file") << "abcdef";
  r.files.rom.add(w.root / "romfs");
  uint8_t ram[8192]{};
  Memory m{0x1000, ram};
  Arm64State s{};
  auto call = [&](unsigned cmd, std::initializer_list<uint64_t> args) {
    std::copy(args.begin(), args.end(), s.x);
    return r.bridge.invoke(s, m, 1, cmd) == Result::ok && !s.x[0];
  };
  auto get = [&]() {
    uint64_t v;
    memcpy(&v, ram + 256, 8);
    return v;
  };
  strcpy((char *)ram, "rom");
  CHECK(call(5, {0x1000}));
  strcpy((char *)ram, "rom:/file");
  CHECK(!call(8, {0x1100, 0x1000, 2}));
  CHECK(call(8, {0x1100, 0x1000, 1}));
  auto h = get();
  CHECK(call(10, {0x1100, h}) && get() == 6);
  CHECK(call(9, {0x1100, h, 3, 0x1200, 8}) && get() == 3 &&
        !memcmp(ram + 512, "def", 3));
  CHECK(!call(17, {h, 3, 0x1200, 8}));
  CHECK(!call(9, {0x1100, h, 0, 0x3000, 1}));
  CHECK(call(11, {h}));
  CHECK(!call(10, {0x1100, h}));
  strcpy((char *)ram, "rom:/");
  CHECK(call(12, {0x1100, 0x1000, 2}));
  h = get();
  CHECK(call(14, {0x1100, h}) && get() == 1);
  CHECK(call(13, {0x1100, 0x1200, h, 8}) && get() == 1 &&
        !strcmp((const char *)ram + 512, "file"));
  CHECK(call(15, {h}));
  strcpy((char *)ram, "save:/../file");
  CHECK(!call(16, {0x1000, 1}));
  strcpy((char *)ram, "save:/slot");
  CHECK(call(16, {0x1000, 3}));
  CHECK(call(8, {0x1100, 0x1000, 3}));
  h = get();
  CHECK(call(18, {h, 0, 0x1200, 3}));
  CHECK(call(17, {h, 0, 0x1300, 3}) && !memcmp(ram + 768, "fil", 3));
}
