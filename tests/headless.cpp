#include "boot_trace_harness.h"
#include "player.h"
#include <iostream>
int main(int argc, char **argv) {
  try {
    pc::cpu::BootOptions options(argc, argv);
    if (options.game.empty())
      throw std::invalid_argument("expected --game");
    pc::cpu::Player p(options.game, "PeanutsData", "dm/games", options.output,
                      options.allow);
    size_t frames = 0;
    p.runtime.present = [&](auto, unsigned, unsigned) { ++frames; };
    auto status = p.step(100000);
    std::cout << p.name << " status=" << int(status) << " pc=" << std::hex
              << p.state.pc << " frames=" << frames << '\n';
    return status == pc::cpu::Result::stopped ? 0 : 1;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
