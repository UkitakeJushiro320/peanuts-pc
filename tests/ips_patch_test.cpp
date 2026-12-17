#include "guest_loader.h"
#include "runtime_patches.h"
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
using namespace pc::cpu;
namespace fs = std::filesystem;
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      std::cerr << #x << '\n';                                                 \
      return 1;                                                                \
    }                                                                          \
  } while (0)
int main() {
  std::array<uint8_t, 4> small{};
  std::vector<uint8_t> cross = {'P', 'A', 'T', 'C', 'H', 0,   0,   254, 0,
                                4,   1,   2,   3,   4,   'E', 'O', 'F'};
  apply_ips(small, cross);
  CHECK(small[0] == 3 && small[1] == 4);
  for (unsigned n = 0; n < 3; n++) {
    auto bad = cross;
    bad[12] = 55;
    bad.resize(bad.size() - 3);
    if (n)
      bad.insert(bad.end(),
                 {0, 1, 3, 0, 0, 0, uint8_t(n == 1 ? 0 : 2), 9, 'E', 'O', 'F'});
    try {
      apply_ips(small, bad);
      return 1;
    } catch (const std::invalid_argument &) {
    }
    CHECK(small[0] == 3);
  }
  auto dir = fs::temp_directory_path() /
             ("pc-ips-" +
              std::to_string(
                  std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(dir);
  struct Cleanup {
    fs::path dir;
    ~Cleanup() {
      std::error_code e;
      fs::remove_all(dir, e);
    }
  } cleanup{dir};
  // Compressed segments have 5-byte physical records but virtual offsets
  // 0,0x1000,0x2000.
  std::vector<uint8_t> file(0x140);
  auto put = [&](size_t p, uint32_t v) { memcpy(file.data() + p, &v, 4); };
  put(0, 0x304f534e);
  put(12, 7);
  put(0x3c, 16);
  file[0x40] = 0xab;
  for (int i = 0; i < 3; i++) {
    put(16 + i * 16, 256 + i * 5);
    put(20 + i * 16, i * 4096);
    put(24 + i * 16, 4);
    put(96 + i * 4, 5);
    file[256 + i * 5] = 0x40;
    put(257 + i * 5, i ? i : 0x14000000);
  }
  auto save = [&](auto name, std::vector<uint8_t> bytes) {
    std::ofstream(dir / name, std::ios::binary)
        .write((char *)bytes.data(), bytes.size());
  };
  save("AB00000000000000.ips32",
       {'I', 'P', 'S',  '3', '2', 0, 0, 0x11, 1, 0,   2,   9,   8,
        0,   0,   0x21, 0,   0,   0, 0, 4,    7, 'E', 'E', 'O', 'F'});
  save("CD00000000000000.ips", {0});
  LoadOptions opts;
  opts.patchRoots = {&dir, 1};
  auto image = unpack(file, opts, 0x4000);
  CHECK(image.bytes[4096] == 1 && image.bytes[4097] == 9 &&
        image.bytes[4098] == 8 && image.bytes[8192] == 7 &&
        image.bytes[8195] == 7 && image.bytes[8196] == 0);
}
