#include "fs_fixture.h"
#include "romfs_mount.h"
#include <map>
#include <sstream>
using namespace pc::cpu;
int main(int argc, char **argv) {
  CHECK(argc == 2);
  fs::path root(argv[1]);
  std::map<std::string, RomfsMount> mounts;
  for (std::string tag : {"plain", "lz4", "card"}) {
    std::ifstream manifest(root / ("direct_" + tag) / "nsp-direct.tsv");
    std::string line, base, update;
    while (std::getline(manifest, line)) {
      if (line.starts_with("base\t"))
        base = line.substr(5);
      if (line.starts_with("update\t"))
        update = line.substr(7);
    }
    CHECK(!base.empty() && !update.empty());
    mounts[tag].direct("nsp:" + base + "|" + update);
    CHECK(!mounts[tag].list("rom:/").empty());
  }
  std::ifstream expected(root / "expected.tsv");
  std::string line;
  size_t checked = 0;
  while (std::getline(expected, line)) {
    std::istringstream row(line);
    std::string tag, path, length, source;
    std::getline(row, tag, '\t');
    if (tag == "dlc1")
      continue;
    std::getline(row, path, '\t');
    std::getline(row, length, '\t');
    std::getline(row, source);
    std::ifstream f(source, std::ios::binary);
    CHECK(f);
    std::vector<uint8_t> reference(std::istreambuf_iterator<char>(f), {}),
        got(reference.size());
    auto &mount = mounts.at(tag);
    auto name = "rom:/" + path;
    CHECK(reference.size() == std::stoull(length));
    auto entry = mount.stat(name);
    CHECK(entry && !entry->directory && entry->size == reference.size());
    CHECK(mount.read(name, 0, got) == got.size() && got == reference);
    checked++;
  }
  std::cout << checked << " imported files matched\n";
  CHECK(checked > 0);
}
