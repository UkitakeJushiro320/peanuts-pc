#include "desktop.h"
#include "../platform_win32/platform.hpp"
#include "guest_loader.h"
#include <SDL.h>
#include <algorithm>
#include <deque>
#include <fstream>
#include <sstream>
namespace pc {
namespace {
class Audio {
  std::mutex lock;
  std::deque<uint8_t> fifo;
  HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::jthread worker;

public:
  ~Audio() {
    if (stop) {
      SetEvent(stop);
      if (worker.joinable())
        worker.join();
      CloseHandle(stop);
    }
  }
  void submit(std::span<const uint8_t> bytes) {
    if (!stop)
      throw std::runtime_error("audio event");
    std::lock_guard g(lock);
    if (bytes.size() > 4 * 1024 * 1024 - fifo.size())
      throw std::runtime_error("audio queue full");
    fifo.insert(fifo.end(), bytes.begin(), bytes.end());
    if (!worker.joinable())
      worker = std::jthread([this] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
          return;
        play(stop, [this](const WAVEFORMATEX &, std::span<BYTE> output) {
          std::lock_guard guard(lock);
          auto n = std::min(output.size(), fifo.size());
          std::copy_n(fifo.begin(), n, output.begin());
          std::fill(output.begin() + n, output.end(), 0);
          fifo.erase(fifo.begin(), fifo.begin() + n);
        });
        CoUninitialize();
      });
  }
};
class Local {
  SOCKET sock = INVALID_SOCKET;
  bool started = false;

public:
  ~Local() {
    if (sock != INVALID_SOCKET)
      closesocket(sock);
    if (started)
      WSACleanup();
  }
  void connectPeer(unsigned port, unsigned peer) {
    if (!port || port > 65535 || !peer || peer > 65535)
      throw std::runtime_error("local ports");
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data))
      throw std::runtime_error("WSAStartup");
    started = true;
    sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(u_short(port));
    if (bind(sock, (sockaddr *)&addr, sizeof addr))
      throw std::runtime_error("local bind");
    addr.sin_port = htons(u_short(peer));
    u_long nonblock = 1;
    if (connect(sock, (sockaddr *)&addr, sizeof addr) ||
        ioctlsocket(sock, FIONBIO, &nonblock))
      throw std::runtime_error("local peer");
  }
  int transfer(std::span<uint8_t> b, bool read) {
    auto p = (char *)b.data();
    return read ? recv(sock, p, int(b.size()), 0)
                : send(sock, p, int(b.size()), 0);
  }
};
std::string read(const std::filesystem::path &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    throw std::runtime_error("Cannot read " + path.string());
  return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}
} // namespace
void desktop_loop(Presenter &display, const std::filesystem::path &dir,
                  const char *module, SDL_Window *window,
                  std::unique_ptr<cpu::Player> owner,
                  std::function<void()> waiting, std::filesystem::path *dropped,
                  bool *quit) {
  using namespace cpu;
  Audio audio;
  Local local;
  constexpr uint64_t base = 0x100000000ull;
  constexpr size_t capacity = 256ull << 20;
  std::unique_ptr<Region> ram;
  Memory memory{base, {}};
  Module guest{};
  Arm64State state{};
  std::vector<uint32_t> pixels{0xff261f1b};
  bool received = false;
  unsigned width = 1, height = 1;
  std::mutex screen;
  auto player = std::move(owner);
  std::unique_ptr<Runtime> standalone;
  if (!player)
    standalone = std::make_unique<Runtime>(dir);
  auto &runtime = player ? player->runtime : *standalone;
  if (player && exists(player->directory / "dmsh_vk.lib")) {
    display.library((player->directory / "dmsh_vk.lib").string().c_str(),
                    nullptr);
    runtime.shader = [&](uint64_t key, int variant) {
      std::lock_guard g(screen);
      display.shader(key, variant);
    };
  }
  runtime.present = [&](auto frame, unsigned w, unsigned h) {
    std::lock_guard g(screen);
    received = true;
    pixels.assign(frame.begin(), frame.end());
    width = w;
    height = h;
  };
  runtime.audio = [&](auto bytes) { audio.submit(bytes); };
  if (std::ifstream config(dir / "local.ports"); config) {
    unsigned a, b;
    if (!(config >> a >> b))
      throw std::runtime_error("bad local.ports");
    local.connectPeer(a, b);
    runtime.local = [&](auto data, bool receive) {
      return local.transfer(data, receive);
    };
  }
  if (module) {
    ram = std::make_unique<Region>(capacity);
    memory.bytes = {static_cast<uint8_t *>(ram->data), capacity};
    std::filesystem::path path(module);
    auto data = read(path);
    auto side = [&](const char *suffix) {
      return std::filesystem::path(path.string() + suffix);
    };
    std::vector<Import> imports;
    std::vector<uint32_t> exports;
    LoadOptions opt;
    std::ifstream map(side(".imports"));
    std::string type;
    uint32_t offset, command;
    while (map >> std::hex >> offset >> type) {
      if (type == "fps")
        runtime.fpsLimit = offset;
      else if (type == "entry")
        opt.entry = offset;
      else if (type == "export")
        exports.push_back(offset);
      else if (type == "text")
        opt.rawTextSize = offset;
      else {
        constexpr std::string_view names[] = {"fs",     "hid", "nvdrv", "audio",
                                              "socket", "am",  "vi"};
        auto found = std::find(std::begin(names), std::end(names), type);
        if (found == std::end(names) || !(map >> command))
          throw std::runtime_error("bad import");
        imports.push_back({offset, Service(found - names), command});
      }
    }
    opt.exports = exports;
    opt.imports = imports;
    std::string patches, fps;
    if (std::filesystem::exists(side(".pchtxt")))
      opt.patches = patches = read(side(".pchtxt"));
    if (std::filesystem::exists(side(".fps.pchtxt")))
      opt.fpsPatches = fps = read(side(".fps.pchtxt"));
    auto gatePath = side(".gates.tsv");
    if (path.string().ends_with(".patched.bin")) {
      auto prefix = path.string().substr(0, path.string().size() - 12);
      gatePath = prefix + ".gates.tsv";
      std::ifstream fixups(prefix + ".fixups.tsv");
      std::string line;
      while (std::getline(fixups, line)) {
        std::istringstream fields(line);
        std::string marker, key;
        uint32_t v;
        if (fields >> marker >> key >> std::hex >> v && marker == "#" &&
            key == "TEXT_END")
          opt.rawTextSize = v;
      }
    }
    std::ifstream gates(gatePath);
    if (gates)
      opt.gates = &gates;
    auto library = path.parent_path() / "dmsh_vk.lib";
    if (std::filesystem::exists(library)) {
      display.library(library.string().c_str(), nullptr);
      runtime.shader = [&](uint64_t key, int variant) {
        std::lock_guard g(screen);
        display.shader(key, variant);
      };
    }
    guest =
        load(memory, base, {(const uint8_t *)data.data(), data.size()}, opt);
    state.pc = guest.entry;
    state.sp = base + capacity;
    auto heap = (guest.extent + 0xfff) & ~size_t(0xfff);
    if (heap + 0x200000 >= capacity)
      throw std::runtime_error("no room for guest stack");
    runtime.heapBase = base + heap;
    runtime.heapLimit = capacity - heap - 0x200000;
    runtime.execute = [&](Arm64State &child, std::stop_token stop) {
      auto d = guest.dispatch->fork();
      while (!stop.stop_requested() && runtime.active &&
             d->run(child, memory, runtime.bridge, 4096) == Result::budget) {
      }
    };
  }
  SDL_GameController *pad = nullptr;
  for (int i = 0; i < SDL_NumJoysticks() && !pad; i++)
    if (SDL_IsGameController(i))
      pad = SDL_GameControllerOpen(i);
  std::unique_ptr<SDL_GameController, decltype(&SDL_GameControllerClose)>
      controller(pad, SDL_GameControllerClose);
  while (runtime.active) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
      if (e.type == SDL_DROPFILE) {
        if (dropped)
          *dropped = std::filesystem::u8path(e.drop.file);
        SDL_free(e.drop.file);
        if (dropped)
          return;
      }
      if (e.type == SDL_QUIT && quit)
        *quit = true;
      if (e.type == SDL_QUIT ||
          (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE))
        return;
    }
    auto keyboard = SDL_GetKeyboardState(nullptr);
    uint64_t mask = 0;
    constexpr SDL_Scancode keys[] = {SDL_SCANCODE_Z,     SDL_SCANCODE_X,
                                     SDL_SCANCODE_A,     SDL_SCANCODE_S,
                                     SDL_SCANCODE_LEFT,  SDL_SCANCODE_UP,
                                     SDL_SCANCODE_RIGHT, SDL_SCANCODE_DOWN};
    constexpr SDL_GameControllerButton buttons[] = {
        SDL_CONTROLLER_BUTTON_A,          SDL_CONTROLLER_BUTTON_B,
        SDL_CONTROLLER_BUTTON_X,          SDL_CONTROLLER_BUTTON_Y,
        SDL_CONTROLLER_BUTTON_DPAD_LEFT,  SDL_CONTROLLER_BUTTON_DPAD_UP,
        SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_DOWN};
    for (int i = 0; i < 8; i++)
      if (keyboard[keys[i]] ||
          (pad && SDL_GameControllerGetButton(pad, buttons[i])))
        mask |= 1ull << (i < 4 ? i : i + 8);
    runtime.buttons = mask;
    if (player) {
      auto status = player->step(4096);
      if (status == Result::stopped)
        runtime.active = false;
      else if (status != Result::budget)
        throw std::runtime_error("Guest fault at " +
                                 std::to_string(player->state.pc));
    }
    if (guest.dispatch) {
      auto result = guest.dispatch->run(state, memory, runtime.bridge, 4096);
      if (result == Result::stopped)
        runtime.active = false;
      else if (result != Result::budget)
        throw std::runtime_error("Guest stopped at PC " +
                                 std::to_string(state.pc) + " status " +
                                 std::to_string(int(result)));
    }
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
      SDL_Delay(30);
      continue;
    }
    std::lock_guard guard(screen);
    if (waiting && !received)
      waiting();
    else
      display.present(pixels, width, height);
  }
  if (player && player->trace.halted)
    throw std::runtime_error("Guest worker stopped");
}
} // namespace pc
