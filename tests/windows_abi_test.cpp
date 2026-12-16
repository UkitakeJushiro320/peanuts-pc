#include "abi_bridge_x64.h"
#include "ipc_dispatcher.h"
#include "win32_compat.h"
#include <cstddef>
#include <type_traits>
using namespace pc::cpu;
static_assert(sizeof(void *) == 8 && sizeof(Result) == 4 &&
              sizeof(Service) == 4);
static_assert(std::is_standard_layout_v<Arm64State> &&
              alignof(Arm64State) == 64);
static_assert(offsetof(Arm64State, sp) == 248 &&
              offsetof(Arm64State, q) == 256);
static_assert(offsetof(Arm64State, pc) == 768 &&
              offsetof(Arm64State, nzcv) == 792);
static_assert(sizeof(Arm64State) == 832 && sizeof(Descriptor::address) == 8 &&
              sizeof(Message::command) == 4);
#ifdef _WIN32
static_assert(sizeof(LONG) == 4 && sizeof(SOCKET) == 8 &&
              NTDDI_VERSION == NTDDI_WIN10_19H1);
#endif
int main() {}
