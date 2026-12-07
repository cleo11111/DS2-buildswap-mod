#pragma once
#include <cstdint>

namespace ds2build::native {
// Ordinary Equipment has EventWindowManager type0, just like gameplay.
// Frontend 5008E0 -> 8AA00 also checks the Ingame operator's pending job
// and its menu scene's warehouse flag (99C20). Type0 alone is insufficient.
struct NativeMenuState {
    bool verified = false;
    std::uint32_t event_type = 0;
    bool ingame_menu = false;
    bool transition = false;
    bool world() const { return verified && event_type == 0 && !ingame_menu && !transition; }
};
} // namespace ds2build::native
