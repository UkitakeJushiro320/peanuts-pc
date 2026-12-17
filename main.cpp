#include "boot_trace_harness.h"
#include "desktop.h"
#include "desktop_launcher.h"
#include "platform_win32/platform.hpp"
#include "player.h"
#include <SDL.h>
#include <SDL_vulkan.h>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vulkan/vulkan.h>

void load_sdl_vulkan();
VkSurfaceKHR create_surface(VkInstance, SDL_Window *);

struct Desktop {
  bool loaded = false;
  SDL_Window *window{};
  VkInstance instance{};
  VkSurfaceKHR surface{};
  ~Desktop() {
    if (surface)
      vkDestroySurfaceKHR(instance, surface, nullptr);
    if (instance)
      vkDestroyInstance(instance, nullptr);
    if (window)
      SDL_DestroyWindow(window);
    if (loaded)
      SDL_Vulkan_UnloadLibrary();
    SDL_Quit();
  }
};

int main(int argc, char **argv) {
  SDL_SetMainReady();
  Desktop desktop;
  bool headless = false;
  const bool check =
      argc == 2 && std::string_view(argv[1]) == "--check-sdl-vulkan";
  const bool smoke =
      argc >= 2 && std::string_view(argv[1]) == "--check-launcher";
  try {
    if (check) {
      if (SDL_Init(SDL_INIT_VIDEO) != 0)
        throw std::runtime_error(SDL_GetError());
      load_sdl_vulkan();
      desktop.loaded = true;
      desktop.window = SDL_CreateWindow("Vulkan probe", 0, 0, 64, 64,
                                        SDL_WINDOW_HIDDEN | SDL_WINDOW_VULKAN);
      if (!desktop.window || !SDL_Vulkan_GetVkGetInstanceProcAddr())
        throw std::runtime_error(SDL_GetError());
      return 0;
    }
    auto root = pc::data_directory();

    pc::cpu::BootOptions options(smoke ? 1 : argc, argv);
    if (smoke && argc == 3)
      options.game = argv[2];
    headless = options.headless;
    auto game = options.game;
    std::unique_ptr<pc::cpu::Player> player;
    if (headless && !game.empty())
      player = std::make_unique<pc::cpu::Player>(game, root, "dm/games",
                                                 options.output, options.allow);
    if (headless) {
      if (!player)
        throw std::invalid_argument("--game is required");
      size_t frames = 0;
      player->runtime.present = [&](auto, unsigned, unsigned) { ++frames; };
      auto result = player->step(100000);
      std::cout << player->name << " status=" << int(result)
                << " frames=" << frames << " pc=" << std::hex
                << player->state.pc << '\n';
      return result == pc::cpu::Result::stopped ? 0 : 1;
    }
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0)
      throw std::runtime_error(SDL_GetError());
    load_sdl_vulkan();
    desktop.loaded = true;
    desktop.window = SDL_CreateWindow("Peanuts PC", SDL_WINDOWPOS_CENTERED,
                                      SDL_WINDOWPOS_CENTERED, 1280, 720,
                                      SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);
    if (!desktop.window)
      throw std::runtime_error(SDL_GetError());
    const char *extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo desc{};
    desc.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    desc.enabledExtensionCount = 2;
    desc.ppEnabledExtensionNames = extensions;
    if (vkCreateInstance(&desc, nullptr, &desktop.instance) != VK_SUCCESS)
      throw std::runtime_error(
          "Cannot initialize Vulkan. Check the GPU driver.");
    desktop.surface = create_surface(desktop.instance, desktop.window);
    pc::Presenter presenter(desktop.instance, desktop.surface);
    if (smoke || argc == 1 || !game.empty()) {
      pc::launcher(presenter, desktop.window, root, options, smoke);
      return 0;
    }
    pc::desktop_loop(presenter, root, !player && argc > 1 ? argv[1] : nullptr,
                     desktop.window, std::move(player));
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    if (headless || check || smoke) {
      return 1;
    }
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Peanuts PC", error.what(),
                             desktop.window);
    return 1;
  }
}
