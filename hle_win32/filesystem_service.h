#pragma once
#include "abi_bridge_x64.h"
#include "romfs_mount.h"
#include <map>
namespace pc::cpu {
class FilesystemService {
  struct Handle {
    std::string path;
    uint64_t size;
    uint32_t mode;
    bool directory;
    std::vector<FileEntry> entries;
    size_t cursor = 0;
  };
  std::map<uint64_t, Handle> handles;
  uint64_t next = 1;
  bool mounted = false;
  std::filesystem::path saves;

public:
  RomfsMount rom;
  void saveRoot(std::filesystem::path dir);
  Result invoke(Arm64State &, Memory &, uint32_t);
};
} // namespace pc::cpu
