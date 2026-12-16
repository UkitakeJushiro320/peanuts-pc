#pragma once
#include "win32_compat.h"
#include <filesystem>
#include <functional>
#include <span>
#include <mmreg.h>
#include <audioclient.h>

namespace pc {
struct Region {
    explicit Region(SIZE_T bytes);
    void seal(SIZE_T bytes);
    ~Region();
    Region(const Region&) = delete;
    Region& operator=(const Region&) = delete;
    void* const data;
};
struct ExceptionHandler {
    explicit ExceptionHandler(PVECTORED_EXCEPTION_HANDLER callback);
    ~ExceptionHandler();
    ExceptionHandler(const ExceptionHandler&) = delete;
    ExceptionHandler& operator=(const ExceptionHandler&) = delete;
private:
    PVOID token;
};
// Recheck the predicate after wake (including spurious wakeups).
bool wait_word(LONG& word, LONG expected, DWORD timeout);
void publish(LONG& word, LONG value);
std::filesystem::path data_directory();
// Caller initializes COM. Fill complete frames in the default endpoint mix format.
using Mixer = std::function<void(const WAVEFORMATEX&, std::span<BYTE>)>;
HRESULT play(HANDLE stop, const Mixer& mix);
}
