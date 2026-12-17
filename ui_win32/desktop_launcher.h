#pragma once
#include "boot_trace_harness.h"
#include "presenter.h"
struct SDL_Window;
namespace pc {
void launcher(Presenter &, SDL_Window *, const std::filesystem::path &,
              const cpu::BootOptions &, bool smoke);
void boot_progress(int stage, const std::string &game);
bool blocker_card(const std::string &message, const std::string &report,
                  const std::filesystem::path &log);
} // namespace pc
