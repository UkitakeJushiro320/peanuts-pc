#pragma once
#include "abi_bridge_x64.h"
#include <map>
#include <string>
#include <vector>
namespace pc::cpu {
struct Descriptor {
  char type;
  uint64_t address, size;
};
struct Message {
  uint32_t type, command, object = 0, domainOp = 0;
  bool tipc;
  std::vector<Descriptor> buffers;
  std::vector<uint32_t> payload;
  static Message parse(std::span<const uint32_t>, bool domain);
};
class Ipc {
  struct Session {
    std::string name;
    std::map<uint32_t, std::string> objects;
    uint32_t next = 2;
  };
  std::mutex mutex;
  uint32_t next = 0x4000;
  std::map<uint32_t, Session> sessions;

public:
  uint32_t connect(std::string name);
  bool close(uint32_t);
  Result request(Arm64State &, Memory &, const Bridge &);
};
} // namespace pc::cpu
