#include "fs_fixture.h"
#include "player.h"
using namespace pc::cpu;
int main() {
  Workspace w("pc-trace-");
  auto game = w.root / "0100000000000001";
  fs::create_directories(game / "exefs");
  std::ofstream(game / "game.tsv")
      << "title_id\t0100000000000001\nfps_limit\t30\n";
  uint32_t file[0x1100 / 4]{};
  file[0] = 0x304f534e;
  file[4] = 256;
  file[6] = 4096;
  file[8] = file[12] = 0x1100;
  file[9] = file[13] = 4096;
  file[64] = 0x14000002;
  file[66] = 0xd4000421;
  file[67] = 0xd40000e1;
  for (auto name : {"main", "sdk"})
    std::ofstream(game / "exefs" / name, std::ios::binary)
        .write((char *)file, sizeof file);
  char exe[] = "pc_headless", flag[] = "--allow-stub-ipc", input[] = "--game",
       id[] = "0100000000000001";
  char *args[] = {exe, input, id, flag};
  for (bool allow : {false, true}) {
    auto path = w.root / "trace.json";
    {
      BootOptions options(allow ? 4 : 3, args);
      Player p(game, w.root / "data", w.root, path, options.allow);
      CHECK(p.runtime.fpsLimit == 30);
      uint32_t data[64]{};
      data[0] = 4;
      data[1] = 6;
      data[4] = 0x49434653;
      data[6] = 2;
      memcpy(p.memory.map(p.state.tpidrro_el0, sizeof data, 2), data,
             sizeof data);
      p.state.x[0] = p.runtime.ipc.connect("apm");
      auto r = p.step(8);
      CHECK(r == (allow ? Result::stopped : Result::unbound));
      CHECK(p.trace.missing == 1 && p.trace.stubbed == unsigned(allow));
    }
    std::ifstream f(path);
    std::string text(std::istreambuf_iterator<char>(f), {});
    auto mainPos = text.find("\"main\""), sdk = text.find("\"sdk\""),
         svc = text.find("\"svc_id\":33"),
         ipc = text.find("\"service\":\"apm\""),
         last = text.find(allow ? "\"ipc_stub\"" : "\"blocker\"");
    CHECK(mainPos < sdk && sdk < svc && svc < ipc && ipc < last &&
          last < text.find("\"summary\"") && text.ends_with("}}\n"));
    CHECK((text.find("\"svc_id\":7") != text.npos) == allow);
  }
  // Diagnostic IPC must never turn an unknown GPU method into a successful
  // frame.
  {
    Player p(game, w.root / "data", w.root, w.root / "gpu.json", true);
    auto tls = p.state.tpidrro_el0, entries = tls + 256, words = tls + 512;
    uint32_t data[64]{};
    data[0] = 4;
    data[1] = 10;
    data[4] = 0x49434653;
    data[6] = 0x4808;
    memcpy(data + 8, &entries, 8);
    data[10] = 1;
    memcpy(p.memory.map(tls, sizeof data, 2), data, sizeof data);
    uint64_t entry = words | (2ull << 42);
    memcpy(p.memory.map(entries, 8, 2), &entry, 8);
    uint32_t commands[2] = {(1u << 29) | (1u << 16) | (3u << 13) | 0x345, 42};
    memcpy(p.memory.map(words, 8, 2), commands, 8);
    p.state.x[0] = p.runtime.ipc.connect("nvdrv");
    CHECK(p.step(8) == Result::unbound);
    CHECK(p.trace.first.find("\"method\":837") != std::string::npos &&
          p.trace.first.find("\"subchannel\":3") != std::string::npos);
    CHECK(!p.trace.stubbed && !p.trace.frames);
  }
  // Don't reject a valid prefix just because a later instruction cannot decode.
  file[66] = 0xd2800540;
  file[67] = 0xffffffff;
  std::ofstream(game / "exefs" / "main", std::ios::binary)
      .write((char *)file, sizeof file);
  {
    Player p(game, w.root / "data", w.root, w.root / "opcode.json");
    CHECK(p.step(8) == Result::bad_pc);
    CHECK(p.state.x[0] == 42 && p.state.pc == p.program.bases.at("main") + 12);
    CHECK(p.trace.first.find("\"opcode\":4294967295") != std::string::npos);
  }
  // SVC 6 at boot: query an unaligned code address into a guest stack record.
  file[66] = 0xd40000c1;
  file[67] = 0xd40000e1;
  std::ofstream(game / "exefs" / "main", std::ios::binary)
      .write((char *)file, sizeof file);
  {
    Player p(game, w.root / "data", w.root);
    auto &s = p.state;
    auto out = s.sp - 64;
    s.x[0] = out;
    s.x[1] = 123;
    s.x[2] = p.memory.base + 33;
    CHECK(p.step(8) == Result::stopped && !s.x[0] && !s.x[1]);
    GuestVmem::MemoryInfo info{};
    memcpy(&info, p.memory.map(out, sizeof info), sizeof info);
    CHECK(info.base == p.memory.base && info.length == 8192 &&
          info.state == GuestVmem::code && info.permission == GuestVmem::rx);
    CHECK(p.vm.query(out).state == GuestVmem::stack);
    CHECK(p.vm.query(s.tpidrro_el0).state == GuestVmem::tls);
    CHECK(p.vm.query(0).length == p.memory.base);
    CHECK(p.vm.query(UINT64_MAX).state == GuestVmem::inaccessible);
    s.x[0] = p.memory.base;
    CHECK(p.runtime.bridge.invoke(s, p.memory, 0, 6) == Result::fault);
  }
}
