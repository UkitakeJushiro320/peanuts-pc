#include "fs_fixture.h"
#include "romfs_mount.h"
using namespace pc::cpu;
int main() {
  Workspace w("pc-rom-");
  auto root = w.root;
  auto file = root / "romfs.img";
  // DMROMFS1 with one file named 'base' at offset 32.
  uint8_t img[88]{};
  memcpy(img, "DMROMFS1", 8);
  img[8] = 36;
  img[16] = 52;
  img[24] = 2;
  memcpy(img + 32, "ABCD", 4);
  img[36] = 1;
  img[44] = 1;
  img[60] = 32;
  img[68] = 4;
  img[80] = 4;
  img[82] = 1;
  memcpy(img + 84, "base", 4);
  auto write = [&] {
    std::ofstream(file, std::ios::binary).write((char *)img, sizeof img);
  };
  write();
  for (auto name : {"mod", "update"}) {
    fs::create_directory(root / name);
    std::ofstream(root / name / "same") << name;
  }
  std::ofstream(root / "update" / "unique") << "u";
  RomfsMount m;
  m.add(root / "mod");
  m.add(root / "update");
  m.add(file);
  uint8_t buf[8]{};
  CHECK(m.list("rom:/").size() == 3);
  CHECK(m.read("rom:/same", 0, buf) == 3 && !memcmp(buf, "mod", 3));
  CHECK(m.read("rom:/base", 2, buf) == 2 && !memcmp(buf, "CD", 2));
  CHECK(m.read("rom:/base", 4, buf) == 0);
  CHECK(!m.stat("rom:/absent"));
  CHECK(m.stat("rom:/unique")->size == 1);
  for (auto name : {"rom:/../bad", "rom://bad", "rom:/a\\b", "rom:/C:/bad",
                    "rom:/.. /bad", "save:/file"}) {
    try {
      m.stat(name);
      return 1;
    } catch (const std::runtime_error &) {
    }
  }
  std::error_code ec;
  fs::create_symlink(file, root / "mod" / "link", ec);
  if (!ec) {
    try {
      m.stat("rom:/link");
      return 1;
    } catch (const std::runtime_error &) {
    }
  }
  img[44] = 3;
  write();
  try {
    RomfsMount bad;
    bad.add(file);
    return 1;
  } catch (const std::runtime_error &) {
  }
}
