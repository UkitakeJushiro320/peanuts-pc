#include "player.h"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#ifdef _WIN32
#include "win32_compat.h"
#endif
namespace pc::cpu {
namespace fs = std::filesystem;
namespace {
#ifdef _WIN32
// Invoke the existing command-line importer without a shell. Only use the
// executable installed beside the player, never one from a game directory.
std::string importCommand(const std::wstring &args) {
  wchar_t exe[32768];
  auto len = GetModuleFileNameW(nullptr, exe, 32768);
  if (!len || len >= 32768)
    throw std::runtime_error("player location");
  auto cli = fs::path(exe).parent_path() / "nximport_cli.exe";
  auto cmd = L"\"" + cli.wstring() + L"\" " + args;
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE reader, writer;
  if (!CreatePipe(&reader, &writer, &sa, 0))
    throw std::runtime_error("import pipe");
  SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si{};
  si.cb = sizeof si;
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = si.hStdError = writer;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  PROCESS_INFORMATION proc{};
  auto ok = CreateProcessW(cli.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &proc);
  CloseHandle(writer);
  if (!ok) {
    CloseHandle(reader);
    throw std::runtime_error("Install nximport_cli.exe beside the player");
  }
  CloseHandle(proc.hThread);
  char buf[4096];
  DWORD n;
  std::string output;
  while (ReadFile(reader, buf, sizeof buf, &n, nullptr) && n)
    if (output.size() < 1024 * 1024)
      output.append(buf, n);
  CloseHandle(reader);
  WaitForSingleObject(proc.hProcess, INFINITE);
  DWORD status = 1;
  GetExitCodeProcess(proc.hProcess, &status);
  CloseHandle(proc.hProcess);
  if (status)
    throw std::runtime_error("nximport failed: " + output);
  return output;
}
#endif
std::string title(std::string value) {
  if (value.size() != 16)
    return {};
  for (auto &c : value) {
    if (!std::isxdigit((unsigned char)c))
      return {};
    c = char(std::toupper((unsigned char)c));
  }
  return value;
}
} // namespace
Player::Player(fs::path game, const fs::path &data, const fs::path &profiles,
               const fs::path &output, bool allow, BootFeedback *feedback)
    : trace(output, allow), runtime(data) {
  BootTrace::Scope boot(&trace);
  auto stage = feedback ? &feedback->stage : nullptr;
  if (feedback) {
    trace.detailed = feedback->detailed;
    trace.finalSummary = &feedback->summary;
  }
  std::string displayName;
#ifdef _WIN32
  auto keys = fs::absolute(data / "prod.keys");
  if (fs::is_regular_file(keys)) {
    _wputenv_s(L"NX_KEYS", keys.c_str());
    _wputenv_s(L"DM_NX_KEYS", keys.c_str());
  }
#endif
  std::string id = title(game.filename().string());
  if (!id.empty() && !exists(game))
    game = data / "imports" / id;
  if (!fs::is_directory(game)) {
#ifdef _WIN32
    if (!fs::is_regular_file(game))
      throw std::runtime_error(
          "Game not found. Open the game or extracted folder again.");
    if (!GetEnvironmentVariableW(L"NX_KEYS", nullptr, 0) &&
        !fs::exists(
            fs::path(getenv("USERPROFILE") ? getenv("USERPROFILE") : "") /
            ".switch/prod.keys"))
      throw std::runtime_error("Missing prod.keys. Open Settings and import "
                               "your own prod.keys file.");
    auto file = L"\"" + fs::absolute(game).wstring() + L"\"";
    auto outputText = importCommand(L"probe " + file);
    std::istringstream probe(outputText);
    std::string line;
    while (std::getline(probe, line)) {
      std::istringstream row(line);
      std::string marker, tid, app, base, kind, type;
      if (row >> marker >> tid >> app >> base >> kind >> type &&
          marker == "title" && app == "app" && type == "base") {
        id = title(base);
        auto begin = line.find("name \"");
        if (begin != line.npos) {
          begin += 6;
          displayName = line.substr(begin, line.find('"', begin) - begin);
        }
        break;
      }
    }
    if (id.empty())
      throw std::runtime_error(
          "No base application found. Check your dump and prod.keys. " +
          outputText.substr(0, 512));
    game = fs::absolute(data / "imports" / id);
    fs::create_directories(game);
    importCommand(L"exefs \"" + game.wstring() + L"\" " +
                  std::wstring(id.begin(), id.end()) + L" " + file);
#else
    throw std::runtime_error(
        "Use an extracted ExeFS directory on this platform");
#endif
  }
  auto importRoot = game;
  std::string baseDump, updateDump;
  if (std::ifstream manifest(game / "nsp-direct.tsv"); manifest) {
    unsigned version = 0;
    std::string line;
    while (std::getline(manifest, line)) {
      if (line.ends_with('\r'))
        line.pop_back();
      auto tab = line.find('\t');
      if (tab == line.npos)
        continue;
      auto key = line.substr(0, tab), v = line.substr(tab + 1);
      if (key == "title_id")
        id = title(v);
      if (key == "version")
        version = std::stoul(v);
      if (key == "base")
        baseDump = v;
      if (key == "update")
        updateDump = v;
    }
    game = version ? game / "updates" / std::to_string(version) : game / "base";
  }
  directory = is_directory(game / "exefs") ? game / "exefs" : game;
  if (id.empty()) {
    std::ifstream tid(game / "title_id.txt");
    std::string v;
    tid >> v;
    id = title(v);
  }
  titleId = id;
  uint64_t reserve = 0, alias = 0, stack = 0;
  uint64_t heap = 0x10000000;
  name = displayName.empty() ? game.filename().string() : displayName;
  bool modded =
      !id.empty() && (is_directory(data / "mods" / id / "exefs") ||
                      is_directory(data / "mods" / id / "exefs_patches"));
#ifdef PC_NATIVE_REGISTRY
  struct Profile {
    const char *id, *name;
    bool modded;
    uint64_t reserve, alias, stack, heap;
    uint32_t fps, mode;
  };
  static constexpr Profile registry[] = {
#include "pc_profiles.inc"
  };
  for (auto &p : registry)
    if (id == p.id && modded == p.modded) {
      profiled = true;
      name = p.name;
      reserve = p.reserve;
      alias = p.alias;
      stack = p.stack;
      heap = p.heap;
      runtime.fpsLimit = p.fps;
      runtime.operationMode = p.mode;
      break;
    }
#endif
  if (!id.empty()) {
    std::ifstream profile(profiles / id / "game.tsv");
    if (profile)
      profiled = true;
    std::string line;
    while (std::getline(profile, line)) {
      std::istringstream row(line);
      std::string k, v;
      if (!std::getline(row, k, '\t') || !std::getline(row, v, '\t'))
        continue;
      if (k == "name")
        name = v;
      else if (k == "op_mode")
        runtime.operationMode = (v == "handheld" || v == "0") ? 0 : 1;
      else if (k == "fps_limit")
        runtime.fpsLimit = std::stoul(v);
      else if (k == "mem_reserve")
        reserve = std::stoull(v, nullptr, 0);
      else if (k == "mem_stack")
        stack = std::stoull(v, nullptr, 0);
      else if (k == "mem_alias")
        alias = std::stoull(v, nullptr, 0);
      else if (k == "app_pool")
        heap = std::stoull(v, nullptr, 0);
      else if (k == "title_id" && title(v) != id)
        throw std::runtime_error("profile mismatch");
    }
  }
  if (modded) {
    std::ifstream overrides(profiles.parent_path() /
                            "peanuts/profile/mod_memory.tsv");
    std::string line;
    while (std::getline(overrides, line)) {
      std::istringstream row(line);
      std::string tid, k, v;
      if (row >> tid >> k >> v && tid == id) {
        auto n = std::stoull(v, nullptr, 0);
        if (k == "app_pool")
          heap = n;
        if (k == "mem_alias")
          alias = n;
        if (k == "mem_reserve")
          reserve = n;
      }
    }
  }
  if (feedback) {
    feedback->name = name;
    feedback->titleId = id;
    feedback->profiled = profiled;
  }
  trace.event("profile",
              ",\"title_id\":" + quote(id) +
                  ",\"fps\":" + num(runtime.fpsLimit) +
                  ",\"app_pool\":" + num(heap) + ",\"alias\":" + num(alias) +
                  ",\"reserve\":" + num(reserve) + ",\"stack\":" + num(stack));
  if (heap > 0x100000000ull)
    throw std::runtime_error("invalid app pool");
  Overrides hooks;
  std::ifstream bindings(directory / "hle.tsv");
  std::string symbol;
  unsigned group, cmd;
  while (bindings >> symbol >> group >> cmd) {
    if (group > unsigned(Service::vi))
      throw std::runtime_error("unknown HLE group");
    hooks[symbol] = {Service(group), cmd};
  }
  if (stage)
    *stage = 1;
  auto &rom = runtime.files.rom;
  auto mount = [&](const fs::path &folder) {
    for (auto leaf : {"romfs", "romfs.img", "romfs.bin"})
      if (fs::exists(folder / leaf))
        rom.add(folder / leaf);
  };
  fs::path modRoot;
  if (!id.empty()) {
    runtime.files.saveRoot(data / "saves" / id);
    modRoot = data / "mods" / id;
    mount(modRoot);
  }
  mount(game);
  if (game.filename() == "exefs")
    mount(game.parent_path());
  if (importRoot != game && game != importRoot / "base")
    mount(importRoot / "base");
  if (!baseDump.empty())
    rom.direct("nsp:" + baseDump +
               (updateDump.empty() ? "" : "|" + updateDump));
  memory.vm = &vm;
  trace.memory = &memory;
  try {
    if (stage)
      *stage = 2;
    program = load_directory(memory, memory.base, directory, hooks, modRoot,
                             id.empty() ? fs::path{} : profiles / id, stage);
  } catch (const std::exception &e) {
    trace.stop("loader", ",\"error\":" + quote(e.what()));
    throw;
  }
  state.pc = program.module.entry;
  runtime.heapBase = memory.base + program.module.extent;
  runtime.heapLimit = heap;
  state.sp = 0x1000000000ull;
  if (reserve && stack) {
    if (reserve > (1ull << 38) || alias > reserve || stack > reserve - alias ||
        stack < 0x200000 || (reserve | alias | stack) % 4096)
      throw std::invalid_argument("profile layout");
    runtime.aliasBase = state.sp;
    runtime.aliasSize = alias;
    runtime.stackBase = state.sp + reserve - stack;
    runtime.stackSize = stack;
    state.sp += reserve;
  }
  runtime.tlsBase = state.sp + 0x100000;
  state.tpidrro_el0 = state.sp + 4096;
  state.tpidr_el0 = state.tpidrro_el0;
  if (!vm.commit(state.sp - 0x200000, 0x200000, GuestVmem::rw, GuestVmem::stack) ||
      !vm.commit(state.tpidrro_el0, 4096, GuestVmem::rw, GuestVmem::tls))
    throw std::bad_alloc();
  runtime.execute = [this](Arm64State &s, std::stop_token stop) {
    BootTrace::Scope scope(&trace, &s);
    auto d = program.module.dispatch->fork();
    while (!stop.stop_requested() && runtime.active) {
      auto result = d->run(s, memory, runtime.bridge, 4096);
      if (result == Result::stopped)
        return;
      if (result != Result::budget)
        throw std::runtime_error("worker fault");
    }
  };
}
Result Player::step(uint64_t budget) {
  BootTrace::Scope scope(&trace, &state);
  auto result =
      program.module.dispatch->run(state, memory, runtime.bridge, budget);
  if (result == Result::bad_pc || result == Result::fault)
    trace.stop("guest_fault");
  if (trace.halted && result == Result::budget)
    return Result::unbound;
  return result;
}
} // namespace pc::cpu
