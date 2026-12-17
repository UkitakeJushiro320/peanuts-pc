#include "platform.hpp"
namespace pc {
bool wait_word(LONG& word, LONG expected, DWORD timeout) {
    return WaitOnAddress(&word, &expected, sizeof expected, timeout) != FALSE;
}
void publish(LONG& word, LONG value) {
    InterlockedExchange(&word, value);
    WakeByAddressAll(&word);
}
}
