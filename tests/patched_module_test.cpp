#include "fs_fixture.h"
#include "player.h"
using namespace pc::cpu;
int main() {
  Workspace w("pc-boot-");
  auto data = w.root / "data", game = w.root / "0100000000010000",
       mods = data / "mods" / game.filename();
  fs::create_directories(game / "exefs");
  fs::create_directory(game / "romfs");
  fs::create_directories(mods / "exefs_patches" / "fixture");
  fs::create_directory(mods / "romfs");
  std::ofstream(game / "romfs" / "settings") << "base";
  std::ofstream(mods / "romfs" / "settings") << "data";
  uint8_t file[0x1100]{};
  auto put = [&](size_t off, uint32_t word) { memcpy(file + off, &word, 4); };
  put(0, 0x304f534e);
  put(16, 256);
  put(24, 4096);
  put(32, 0x1100);
  put(36, 4096);
  put(48, 0x1100);
  put(52, 4096);
  file[64] = 0x12;
  // Guest code calls three SDK thunks through the automatically linked exports.
  auto word = [&](size_t off, uint32_t v) { put(256 + off, v); };
  word(0, 0x14000008);
  word(4, 0x100);
  word(0x100, 0x30444f4d);
  word(0x104, 0x40);
  word(0x140, 6);
  word(0x148, 0x200);
  word(0x150, 5);
  word(0x158, 0x260);
  word(0x160, 10);
  word(0x168, 0x100);
  unsigned i = 1, n = 1;
  for (auto sym :
       {"_ZN2nn2fs8MountRomEPKc", "_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci",
        "_ZN2nn2fs8ReadFileENS0_10FileHandleElPvm"}) {
    word(0x200 + 24 * i, n);
    word(0x204 + 24 * i, 0x12);
    strcpy((char *)file + 256 + 0x260 + n, sym);
    n += unsigned(strlen(sym)) + 1;
    ++i;
  }
  unsigned pc = 32;
  auto emit = [&](uint32_t ins) {
    word(pc, ins);
    pc += 4;
  };
  auto call = [&](unsigned idx) {
    emit(0x94000000 | ((4096 + idx * 4 - pc) / 4));
  };
  call(0);
  emit(0xaa1303e0);
  emit(0xaa1403e1);
  emit(0xd2800022);
  call(1);
  emit(0xf9400260);
  emit(0xd2800001);
  emit(0xaa1503e2);
  emit(0xd2800083);
  call(2);
  emit(0xffffffff);
  emit(0xd40000e1);
  std::ofstream(game / "exefs" / "main", std::ios::binary)
      .write((char *)file, sizeof file);
  // Replace the unsupported word at virtual +0x48 with MOVZ X22,#42.
  uint8_t ips[] = {'P', 'A',  'T', 'C',  'H',  0,   1,   0x48, 0,
                   4,   0x56, 5,   0x80, 0xd2, 'E', 'O', 'F'};
  std::ofstream(mods / "exefs_patches" / "fixture" / "1200000000000000.ips",
                std::ios::binary)
      .write((char *)ips, sizeof ips);
  Player player(game, data, w.root / "profiles");
  auto &s = player.state;
  auto addr = s.sp - 1024;
  auto ptr = player.memory.map(addr, 256, 3);
  CHECK(ptr);
  strcpy((char *)ptr, "rom");
  strcpy((char *)ptr + 32, "rom:/settings");
  s.x[0] = addr;
  s.x[19] = addr + 64;
  s.x[20] = addr + 32;
  s.x[21] = addr + 96;
  CHECK(player.step(64) == Result::stopped);
  CHECK(s.x[22] == 42);
  CHECK(!memcmp(ptr + 96, "data", 4));
}
