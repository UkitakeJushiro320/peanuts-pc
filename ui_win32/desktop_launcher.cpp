#include "desktop_launcher.h"
#include "desktop.h"
#include "win32_compat.h"
#include <SDL.h>
#include <SDL_syswm.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <future>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>
#include <nlohmann/json.hpp>
#include <shobjidl.h>
#include <utility>
#include <wrl/client.h>
namespace pc {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
namespace ui = ImGui;
std::string utf8(const fs::path &p) {
  auto s = p.u8string();
  return {reinterpret_cast<const char *>(s.data()), s.size()};
}
struct Apartment {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  ~Apartment() {
    if (SUCCEEDED(hr))
      CoUninitialize();
  }
};
fs::path pick(SDL_Window *window, int kind) {
  Microsoft::WRL::ComPtr<IFileOpenDialog> dlg;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                              CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(dlg.GetAddressOf()))))
    throw std::runtime_error("Windows file picker unavailable");
  COMDLG_FILTERSPEC filters[] = {{L"Game files", L"*.nsp;*.nsz;*.xci;*.xcz"},
                                 {L"Keys", L"prod.keys"},
                                 {L"Firmware", L"*.zip"}};
  DWORD flags = 0;
  dlg->GetOptions(&flags);
  dlg->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                  (kind == 3 ? FOS_PICKFOLDERS : 0));
  if (kind != 3)
    dlg->SetFileTypes(1, filters + kind);
  SDL_SysWMinfo info{};
  SDL_VERSION(&info.version);
  SDL_GetWindowWMInfo(window, &info);
  auto hr = dlg->Show(info.info.win.window);
  if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
    return {};
  Microsoft::WRL::ComPtr<IShellItem> item;
  PWSTR raw = nullptr;
  if (FAILED(hr) || FAILED(dlg->GetResult(&item)) ||
      FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
    throw std::runtime_error("Cannot open selection");
  fs::path result(raw);
  CoTaskMemFree(raw);
  return result;
}
void save(const fs::path &path, const Json &data) {
  auto tmp = path;
  tmp += ".tmp";
  {
    std::ofstream f(tmp, std::ios::binary);
    if (!(f << data.dump(2)).flush())
      throw std::runtime_error(
          "Cannot write PeanutsData. Check folder permissions.");
  }
  fs::rename(tmp, path);
}
// SDL rasterizes the UI into the presenter's existing Vulkan upload format.
struct Canvas {
  Presenter &display;
  SDL_Window *window;
  std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)> pixels{
      nullptr, SDL_FreeSurface};
  std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer{
      nullptr, SDL_DestroyRenderer};
  ImFont *body{}, *heading{};
  Canvas(Presenter &d, SDL_Window *w) : display(d), window(w) {
    pixels.reset(SDL_CreateRGBSurfaceWithFormat(0, 1280, 720, 32,
                                                SDL_PIXELFORMAT_RGBA32));
    if (pixels)
      renderer.reset(SDL_CreateSoftwareRenderer(pixels.get()));
    if (!renderer)
      throw std::runtime_error(SDL_GetError());
    ui::CreateContext();
    auto &io = ui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    auto font = [&](const char *file, float size) {
      std::string path = std::string("C:/Windows/Fonts/") + file;
      if (fs::exists(path))
        return io.Fonts->AddFontFromFileTTF(path.c_str(), size);
      ImFontConfig cfg;
      cfg.SizePixels = size;
      return io.Fonts->AddFontDefault(&cfg);
    };
    body = font("segoeui.ttf", 21);
    heading = font("seguisb.ttf", 34);
    auto &style = ui::GetStyle();
    style.FrameRounding = 9;
    style.ChildRounding = 15;
    style.FramePadding = {17, 10};
    style.ItemSpacing = {12, 14};
    style.WindowPadding = {24, 20};
    style.Colors[ImGuiCol_Button] = {.16f, .23f, .32f, .95f};
    style.Colors[ImGuiCol_ButtonHovered] = {.22f, .37f, .45f, 1};
    style.Colors[ImGuiCol_ButtonActive] = {.14f, .45f, .44f, 1};
    style.Colors[ImGuiCol_Text] = {.94f, .96f, 1, 1};
    style.Colors[ImGuiCol_TextDisabled] = {.63f, .69f, .78f, 1};
    style.Colors[ImGuiCol_Border] = {.69f, .81f, 1, .14f};
    style.Colors[ImGuiCol_ChildBg] = {.12f, .17f, .24f, .68f};
    style.Colors[ImGuiCol_PlotHistogram] = {.43f, .88f, .76f, 1};
    if (!ImGui_ImplSDL2_InitForSDLRenderer(window, renderer.get()) ||
        !ImGui_ImplSDLRenderer2_Init(renderer.get()))
      throw std::runtime_error("Cannot start launcher renderer");
  }
  ~Canvas() {
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ui::DestroyContext();
  }
  void begin() {
    ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    auto &io = ui::GetIO();
    if (io.DisplaySize.x > 0 && io.DisplaySize.y > 0) {
      int x, y;
      SDL_GetMouseState(&x, &y);
      io.AddMousePosEvent(x * 1280.f / io.DisplaySize.x,
                          y * 720.f / io.DisplaySize.y);
    }
    io.DisplaySize = {1280, 720};
    io.DisplayFramebufferScale = {1, 1};
    ui::NewFrame();
    ui::SetNextWindowPos({0, 0});
    ui::SetNextWindowSize({1280, 720});
    ui::Begin("Peanuts", nullptr,
              ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground |
                  ImGuiWindowFlags_NoMove);
    auto draw = ui::GetWindowDrawList();
    draw->AddRectFilledMultiColor({0, 0}, {1280, 720}, 0xff473022, 0xff32221b,
                                  0xff211615, 0xff271912);
    draw->AddRectFilled({0, 0}, {235, 720}, 0xaa201710);
    draw->AddLine({235, 0}, {235, 720}, 0x222fffff);
    draw->AddCircleFilled({49, 51}, 16, 0xff86baff);
    draw->AddCircleFilled({62, 40}, 11, 0xffb7dfff);
    ui::SetCursorPos({86, 26});
    ui::PushFont(heading);
    ui::TextUnformatted("Peanuts");
    ui::PopFont();
  }
  void end() {
    ui::End();
    ui::Render();
    SDL_SetRenderDrawColor(renderer.get(), 16, 23, 33, 255);
    SDL_RenderClear(renderer.get());
    ImGui_ImplSDLRenderer2_RenderDrawData(ui::GetDrawData(), renderer.get());
    SDL_RenderPresent(renderer.get());
    display.present({static_cast<const uint32_t *>(pixels->pixels), 1280 * 720},
                    1280, 720);
  }
  void title(const char *label) {
    ui::PushFont(heading);
    ui::TextUnformatted(label);
    ui::PopFont();
  }
};
bool primary(const char *label) {
  ui::PushStyleColor(ImGuiCol_Button, ImVec4(.48f, .9f, .78f, 1));
  ui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.62f, .98f, .87f, 1));
  ui::PushStyleColor(ImGuiCol_Text, ImVec4(.04f, .13f, .16f, 1));
  bool click = ui::Button(label);
  ui::PopStyleColor(3);
  return click;
}
} // namespace
void launcher(Presenter &display, SDL_Window *window, const fs::path &root,
              const cpu::BootOptions &options, bool smoke) {
  Apartment apartment;
  Canvas canvas(display, window);
  auto db = root / "library.json";
  Json state = Json::object();
  if (std::ifstream input(db); input) {
    auto parsed = Json::parse(input, nullptr, false);
    if (parsed.is_object())
      state = std::move(parsed);
  }
  auto &games = state["games"];
  if (!games.is_array())
    games = Json::array();
  int mode = std::clamp(state.value("mode", 0), 0, 2),
      scale = std::clamp(state.value("scale", 1), 0, 3),
      fps = std::clamp(state.value("fps", 0), 0, 4);
  bool diagnostic = options.allow, quit = false, trace = options.trace;
  int page = 0;
  fs::path pending = smoke ? fs::path{} : options.game, log;
  bool injected = false;
  std::string message, report;
  cpu::BootFeedback feedback;
  auto &stage = feedback.stage;
  std::future<std::unique_ptr<cpu::Player>> task;
  std::string current;
  auto remember = [&](std::string id, std::string name, bool profile) {
    auto it = std::find_if(games.begin(), games.end(), [&](auto &g) {
      return g.value("path", "") == current;
    });
    Json row = {
        {"path", current}, {"title", name}, {"id", id}, {"profile", profile}};
    if (it != games.end()) {
      if (name.empty())
        row = *it;
      games.erase(it);
    }
    games.insert(games.begin(), row);
    save(db, state);
  };
  auto error = [&](const std::exception &e) {
    message = e.what();
    report = Json{{"error", message}}.dump(2, ' ', false,
                                           Json::error_handler_t::replace);
    if (!log.empty() && !feedback.summary.empty()) {
      auto summary = Json::parse(feedback.summary, nullptr, false);
      if (summary.is_object() && !summary["first_blocker"].is_null()) {
        auto &blocker = summary["first_blocker"];
        auto reason = blocker.value("reason", "");
        report = feedback.summary;
        if (reason == "loader")
          message = blocker.value("error", message) +
                    ". Check the base game, update and patch versions.";
        else
          message = "Guest stopped: " + reason +
                    ". Copy this report for diagnosis, or open the trace for "
                    "the preceding calls.";
      }
    }
  };
  while (!quit) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
      ImGui_ImplSDL2_ProcessEvent(&ev);
      if (ev.type == SDL_QUIT)
        quit = true;
      if (ev.type == SDL_DROPFILE) {
        pending = fs::u8path(ev.drop.file);
        SDL_free(ev.drop.file);
        trace = true;
        message.clear();
      }
    }
    if (quit)
      break;
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) {
      SDL_Delay(40);
      continue;
    }
    try {
      if (task.valid() &&
          task.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        auto p = task.get();
        remember(p->titleId, p->name, p->profiled);
        if (mode)
          p->runtime.operationMode = mode == 1;
        constexpr int caps[] = {0, 30, 60, 90, 120};
        if (fps)
          p->runtime.fpsLimit = caps[fps];
        constexpr float sizes[] = {.75f, 1, 1.5f, 2};
        int height =
            int((p->runtime.operationMode ? 1080 : 720) * sizes[scale]);
        SDL_SetWindowSize(window, height * 16 / 9, height);
        SDL_SetWindowTitle(window, p->name.c_str());
        auto waiting = [&] {
          canvas.begin();
          ui::SetCursorPos({310, 100});
          boot_progress(stage, utf8(fs::u8path(current).filename()));
          canvas.end();
        };
        stage = 4;
        waiting();
        stage = 5;
        waiting();
        desktop_loop(
            display, root, nullptr, window, std::move(p),
            [&] {
              stage = 6;
              waiting();
            },
            &pending, &quit);
        if (quit)
          break;
        if (!pending.empty())
          trace = true;
        SDL_SetWindowTitle(window, "Peanuts PC");
        SDL_SetWindowSize(window, 1280, 720);
      }
      if (!task.valid() && !pending.empty()) {
        auto path = std::exchange(pending, fs::path{});
        message.clear();
        log.clear();
        stage = 0;
        feedback.name.clear();
        feedback.titleId.clear();
        feedback.profiled = false;
        feedback.summary.clear();
        feedback.detailed = trace || diagnostic;
        if (!fs::is_directory(path) && path.has_extension()) {
          auto ext = utf8(path.extension());
          std::transform(ext.begin(), ext.end(), ext.begin(),
                         [](unsigned char c) { return char(std::tolower(c)); });
          if (ext != ".nsp" && ext != ".nsz" && ext != ".xci" && ext != ".xcz")
            throw std::runtime_error(
                "Drop a base NSP, NSZ, XCI, XCZ or extracted game folder.");
        }
        current = utf8(path);
        remember("", "", false);
        fs::create_directories(root / "traces");
        log = options.output.empty()
                  ? root / "traces" /
                        (std::string(trace ? "trace-" : "boot-") +
                         std::to_string(std::chrono::system_clock::now()
                                            .time_since_epoch()
                                            .count()) +
                         ".json")
                  : options.output;
        task = std::async(
            std::launch::async, [path, root, log, diagnostic, &feedback] {
              return std::make_unique<cpu::Player>(path, root, "dm/games", log,
                                                   diagnostic, &feedback);
            });
      }
    } catch (const std::exception &e) {
      SDL_SetWindowTitle(window, "Peanuts PC");
      SDL_SetWindowSize(window, 1280, 720);
      if (!task.valid() && !feedback.name.empty()) {
        try {
          remember(feedback.titleId, feedback.name, feedback.profiled);
        } catch (const std::exception &saveError) {
          SDL_Log("%s", saveError.what());
        }
      }
      error(e);
    }
    canvas.begin();
    bool busy = task.valid();
    ui::BeginDisabled(busy || !message.empty());
    ui::SetCursorPos({21, 123});
    ui::BeginGroup();
    const char *tabs[] = {"Library", "Recent games", "Settings"};
    for (int i = 0; i < 3; i++) {
      if (page == i)
        ui::PushStyleColor(ImGuiCol_Button, ImVec4(.17f, .38f, .38f, 1));
      bool clicked = ui::Button(tabs[i], {192, 48});
      if (page == i)
        ui::PopStyleColor();
      if (clicked)
        page = i;
    }
    ui::EndGroup();
    ui::SetCursorPos({25, 643});
    ui::TextColored({.54f, .91f, .8f, 1}, "Vulkan   /   x64");
    ui::SetCursorPos({25, 671});
    ui::TextDisabled(diagnostic ? "Diagnostic IPC" : "Strict boot");
    ui::EndDisabled();
    ui::SetCursorPos({275, 32});
    ui::BeginChild("workspace", {965, 657},
                   ImGuiChildFlags_AlwaysUseWindowPadding);
    try {
      if (busy)
        boot_progress(stage, utf8(fs::u8path(current).filename()));
      else if (!message.empty()) {
        if (blocker_card(message, report, log)) {
          message.clear();
          page = 0;
        }
      } else if (page == 2) {
        canvas.title("Settings");
        ui::TextDisabled("Setup   /   Files stay on this PC");
        for (int i = 1; i <= 2; i++) {
          auto dest = root / (i == 1 ? "prod.keys" : "firmware.zip");
          if (ui::Button(i == 1 ? "Import prod.keys" : "Import firmware ZIP")) {
            auto src = pick(window, i);
            if (!src.empty()) {
              if (!fs::is_regular_file(src) || !fs::file_size(src))
                throw std::runtime_error("Choose a non-empty file.");
              if (i == 2) {
                std::ifstream zip(src, std::ios::binary);
                char magic[4];
                if (!zip.read(magic, 4) ||
                    std::string_view(magic, 4) != "PK\x03\x04")
                  throw std::runtime_error(
                      "Select a non-empty firmware ZIP archive.");
              } else if (src.filename() != L"prod.keys")
                throw std::runtime_error("Choose your prod.keys file.");
              if (!fs::exists(dest) || !fs::equivalent(src, dest))
                fs::copy_file(src, dest, fs::copy_options::overwrite_existing);
            }
          }
          ui::SameLine();
          ui::TextDisabled(fs::exists(dest) ? "Saved locally"
                                            : "Not installed");
        }
        ui::Separator();
        ui::TextDisabled("Playback   /   Applied on next launch");
        ui::PushItemWidth(310);
        bool changed =
            ui::Combo("Operation mode", &mode,
                      "Game profile\0Docked (1080p)\0Handheld (720p)\0");
        changed |= ui::Combo("Presentation scale", &scale,
                             "0.75x\0Native\0 1.5x\0 2x\0");
        changed |=
            ui::Combo("FPS cap", &fps, "Game profile\0 30\0 60\0 90\0 120\0");
        ui::PopItemWidth();
        if (changed) {
          state["mode"] = mode;
          state["fps"] = fps;
          state["scale"] = scale;
          save(db, state);
        }
        ui::Checkbox("Diagnostic IPC (this session only)", &diagnostic);
        ui::TextDisabled("Off by default. Only allowlisted queries receive "
                         "synthetic replies.");
      } else {
        canvas.title(tabs[page]);
        ui::SameLine(580);
        if (primary("Open Game")) {
          pending = pick(window, 0);
          trace = false;
        }
        ui::SameLine();
        if (ui::Button("Open Folder")) {
          pending = pick(window, 3);
          trace = false;
        }
        ui::TextDisabled("Drop a game here to launch and trace   /   NSP, NSZ, "
                         "XCI, XCZ or extracted folder");
        ui::Separator();
        if (games.empty()) {
          ui::Dummy({0, 65});
          ui::BeginChild("welcome", {0, 280}, ImGuiChildFlags_Borders);
          auto a = ui::GetWindowPos();
          auto draw = ui::GetWindowDrawList();
          for (int i = 0; i < 6; i++)
            draw->AddCircle({a.x + 750 + i * 10, a.y + 138}, 118.f - i * 11,
                            IM_COL32(114, 222, 201, 145 - i * 16), 80, 3);
          draw->AddCircleFilled({a.x + 758, a.y + 139}, 41,
                                IM_COL32(253, 181, 115, 255));
          ui::SetCursorPos({42, 55});
          canvas.title("Your library starts here");
          ui::SetCursorPos({42, 115});
          ui::TextDisabled(
              "Add a game folder, or set up keys for your own dumps.");
          ui::SetCursorPos({42, 177});
          if (ui::Button("Set up keys and firmware"))
            page = 2;
          ui::EndChild();
        }
        size_t i = 0;
        for (auto &g : games) {
          if (page == 1 && i == 10)
            break;
          ui::PushID(int(i++));
          auto path = fs::u8path(g.at("path").get<std::string>());
          auto name = g.value("title", "");
          if (name.empty())
            name = utf8(path.filename());
          ui::BeginChild("game", {0, 100}, ImGuiChildFlags_Borders,
                         ImGuiWindowFlags_NoScrollbar);
          ui::BeginChild("meta", {550, 65});
          ui::TextUnformatted(name.c_str());
          auto id = g.value("id", "");
          ui::TextDisabled("%s   /   %s",
                           id.empty() ? "Unknown ID" : id.c_str(),
                           g.value("profile", false) ? "Native profile"
                                                     : "No matched profile");
          ui::EndChild();
          ui::SameLine();
          if (primary("Play")) {
            pending = path;
            trace = false;
          }
          ui::SameLine();
          if (ui::Button("Trace Boot")) {
            pending = path;
            trace = true;
          }
          ui::EndChild();
          ui::PopID();
        }
      }
    } catch (const std::exception &e) {
      log.clear();
      error(e);
    }
    ui::EndChild();
    canvas.end();
    if (smoke) {
      if (options.game.empty())
        return;
      if (!injected) {
        SDL_Event drop{};
        drop.type = SDL_DROPFILE;
        drop.drop.file = SDL_strdup(utf8(options.game).c_str());
        if (!drop.drop.file || SDL_PushEvent(&drop) != 1) {
          SDL_free(drop.drop.file);
          throw std::runtime_error("SDL drop unavailable");
        }
        injected = true;
      } else if (!message.empty()) {
        if (report != feedback.summary || report.empty())
          throw std::runtime_error(message);
        return;
      }
    }
    SDL_Delay(12);
  }
}
} // namespace pc
