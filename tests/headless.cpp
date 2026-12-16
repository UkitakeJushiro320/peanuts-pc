#include "player.h"
#include <iostream>
int main(int argc, char **argv) {
  try {
    if (argc != 3 || std::string_view(argv[1]) != "--game")
      throw std::invalid_argument("--game <exefs directory>");
    pc::cpu::Player p(argv[2], "PeanutsData", "dm/games");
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
