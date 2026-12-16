#include "boot_trace_harness.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstring>
#include <iostream>
#include <thread>
namespace pc::cpu {
BootOptions::BootOptions(int argc, char **argv) {
  std::filesystem::path positional;
  for (int i = 1; i < argc; i++) {
    std::string_view a = argv[i];
    if (a == "--headless")
      headless = true;
    else if (a == "--trace-boot")
      trace = true;
    else if (a == "--allow-stub-ipc")
      allow = trace = true;
    else if (a == "--stop-on-first-unsupported")
      allow = false;
    else if (a == "--trace-output" && i + 1 < argc) {
      trace = true;
      output = argv[++i];
    } else if (a == "--game" && i + 1 < argc)
      game = argv[++i];
    else if (a.starts_with("--"))
      throw std::invalid_argument("invalid option: " + std::string(a));
    else
      positional = argv[i];
  }
  if (game.empty() && !positional.empty()) {
    auto ext = positional.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    auto id = positional.string();
    bool tid = id.size() == 16 &&
               std::all_of(id.begin(), id.end(),
                           [](unsigned char c) { return std::isxdigit(c); });
    if (trace || headless || tid || std::filesystem::is_directory(positional) ||
        ext == ".nsp" || ext == ".nsz" || ext == ".xci" || ext == ".xcz")
      game = positional;
  }
  if (trace && output.empty())
    output = "boot-trace.json";
  if ((trace || headless) && game.empty())
    throw std::invalid_argument("expected --game <dump, title ID or folder>");
  if (!output.empty() && output.extension() != ".json")
    throw std::invalid_argument("trace output must be a .json file");
  if (!output.empty() && std::filesystem::exists(game) &&
      std::filesystem::exists(output) &&
      std::filesystem::equivalent(game, output))
    throw std::invalid_argument("trace would overwrite input");
}
std::string quote(std::string_view s) {
  std::string r = "\"";
  constexpr char hex[] = "0123456789abcdef";
  for (unsigned char c : s) {
    if (c < 32) {
      r += "\\u00";
      r += hex[c / 16];
      r += hex[c % 16];
    } else {
      if (c == '"' || c == '\\')
        r += '\\';
      r += char(c);
    }
  }
  return r + '"';
}
BootTrace::BootTrace(const std::filesystem::path &path, bool a) : allow(a) {
  if (!path.empty()) {
    out.open(path, std::ios::binary);
    if (!out)
      throw std::runtime_error("cannot create trace");
    out << "{\"events\":[";
  }
}
void BootTrace::event(std::string_view type, std::string fields) {
  if (!detailed && type != "blocker" && type != "profile" && type != "module" &&
      type != "ipc_stub")
    return;
  std::lock_guard l(mutex);
  if (!out.is_open())
    return;
  auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count();
  if (seq)
    out << ',';
  out << "\n{\"seq\":" << ++seq << ",\"ns\":" << ns << ",\"thread\":"
      << std::hash<std::thread::id>{}(std::this_thread::get_id())
      << ",\"type\":" << quote(type);
  if (guest) {
    auto pc = guest->pc;
    out << ",\"pc\":" << pc << ",\"tls\":" << guest->tpidrro_el0;
    auto it = modules.upper_bound(pc);
    if (it != modules.begin()) {
      --it;
      if (pc - it->first < it->second.second)
        out << ",\"module\":" << quote(it->second.first)
            << ",\"offset\":" << pc - it->first;
    }
  }
  out << fields << '}';
  if (!out)
    halted = true;
}
void BootTrace::stop(std::string_view why, std::string fields) {
  if (halted.exchange(true))
    return;
  if (guest) {
    fields += ",\"pc\":" + num(guest->pc) + ",\"callstack\":[" + num(guest->pc);
    auto lr = guest->x[30], fp = guest->x[29];
    if (lr)
      fields += "," + num(lr);
    // Follow only ascending, aligned AAPCS64 frame records within a bounded
    // stack window.
    for (unsigned i = 0; memory && i < 30 && fp >= guest->sp &&
                         fp - guest->sp < 0x1000000 && fp % 16 == 0;
         i++) {
      auto ptr = memory->map(fp, 16);
      if (!ptr)
        break;
      uint64_t frame[2];
      memcpy(frame, ptr, 16);
      if (frame[1] && frame[1] != lr)
        fields += "," + num(frame[1]);
      lr = frame[1];
      if (frame[0] <= fp)
        break;
      fp = frame[0];
    }
    fields += "]";
  }
  first = "{\"reason\":" + quote(why) + fields + "}";
  event("blocker", ",\"detail\":" + first);
  std::cerr << "Boot blocker: " << first << '\n';
}
void BootTrace::enter(uint64_t pc, uint32_t opcode) {
  bool fresh;
  {
    std::lock_guard lock(mutex);
    fresh = visited.insert(pc).second;
  }
  if (fresh)
    event("block", ",\"opcode\":" + num(opcode));
  if (auto it = presents.find(pc); it != presents.end())
    event("nvn_present_call",
          ",\"symbol\":" + quote(it->second) + ",\"texture_index\":" +
              num(guest->x[it->second == "nvnQueuePresentTexture" ? 2 : 1]));
}
void BootTrace::call(unsigned group, uint32_t id, const Arm64State &s,
                     bool done, Result r) {
  if (!group && !done)
    ++svcs;
  if (!out.is_open() && r != Result::unbound)
    return;
  std::string fields =
      group ? ",\"group\":" + num(group) + ",\"command\":" + num(id)
            : ",\"svc_id\":" + num(id);
  if (group && group <= 7) {
    constexpr const char *groups[] = {"fs",     "hid", "nvdrv", "audio",
                                      "socket", "am",  "vi"};
    fields += ",\"interface\":" + quote(groups[group - 1]);
  }
  if (group && symbols.contains(s.pc))
    fields += ",\"symbol\":" + quote(symbols.at(s.pc));
  if (done) {
    fields += ",\"status\":" + num(unsigned(r)) + ",\"result\":" + num(s.x[0]);
    if (r == Result::unbound && (!group || guest == &s))
      stop(group ? "hle" : "svc", fields);
  } else {
    fields += ",\"args\":[";
    for (int i = 0; i < 8; i++) {
      if (i)
        fields += ',';
      fields += num(s.x[i]);
    }
    fields += ']';
  }
  event(group ? (done ? "hle_return" : "hle") : (done ? "svc_return" : "svc"),
        fields);
}
BootTrace::~BootTrace() {
  if (!out.is_open())
    return;
  auto summary = "{\"blocks\":" + num(blocks) + ",\"svcs\":" + num(svcs) +
                 ",\"ipc_handled\":" + num(handled) +
                 ",\"ipc_missing\":" + num(missing) +
                 ",\"ipc_stubbed\":" + num(stubbed) +
                 ",\"shaders\":" + num(shaders) + ",\"frames\":" + num(frames) +
                 ",\"first_blocker\":" + (first.empty() ? "null" : first) + "}";
  out << "\n],\"summary\":" << summary << "}\n";
  if (finalSummary)
    *finalSummary = summary;
  out.close();
  std::cerr << "Boot summary: " << summary << '\n';
  if (!out)
    std::cerr << "Trace write failed\n";
}
} // namespace pc::cpu
