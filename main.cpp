#include "desktop.h"
#include "platform_win32/platform.hpp"
#include "player.h"
#include <SDL.h>
#include <iostream>
#include <stdexcept>
#include <vulkan/vulkan.h>

VkSurfaceKHR create_surface(VkInstance, SDL_Window *);

struct Desktop {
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
    SDL_Quit();
  }
};

int main(int argc, char **argv) {
  SDL_SetMainReady();
  Desktop desktop;
  bool headless = false;
  try {
    auto root = pc::data_directory();
    std::string game;
    for (int i = 1; i < argc; i++) {
      std::string arg = argv[i];
      if (arg == "--headless")
        headless = true;
      else if (arg == "--game" && i + 1 < argc)
        game = argv[++i];
      else if (arg.starts_with("--"))
        throw std::invalid_argument("expected --game <path> [--headless]");
    }
    std::unique_ptr<pc::cpu::Player> player;
    if (!game.empty())
      player = std::make_unique<pc::cpu::Player>(game, root, "dm/games");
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
    if (player)
      SDL_SetWindowTitle(desktop.window, player->name.c_str());
    pc::desktop_loop(presenter, root, !player && argc > 1 ? argv[1] : nullptr,
                     desktop.window, std::move(player));
    return 0;
  } catch (const std::exception &error) {
    if (headless) {
      std::cerr << error.what() << '\n';
      return 1;
    }
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Peanuts PC", error.what(),
                             desktop.window);
    return 1;
  }
}
