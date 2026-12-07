#pragma once
#include <cstdint>

namespace ds2build::native {
// SaveLoadSystem +8 is the current operation, +1A6 active polling, +1A2
// merely a future request (which can wait throughout the 30s cooldown).
struct NativeSaveState {
    std::uint32_t operation = 0;
    bool active = false;
    bool queued = false;
    bool idle() const { return operation == 0 && !active; }
};
} // namespace ds2build::native
