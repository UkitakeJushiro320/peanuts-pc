#pragma once
#include "player.h"
#include "presenter.h"
struct SDL_Window;
namespace pc {
// Run on the window thread. Module path is optional for a display-only launch.
void desktop_loop(Presenter &, const std::filesystem::path &,
                  const char *module, SDL_Window *,
                  std::unique_ptr<cpu::Player>,
                  std::function<void()> waiting = {},
                  std::filesystem::path *dropped = nullptr,
                  bool *quit = nullptr);
} // namespace pc
