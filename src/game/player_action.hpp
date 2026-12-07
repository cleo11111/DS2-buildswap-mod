#pragma once
#include <cstdint>

namespace ds2build::native {

// Player action state [[PlayerCtrl+0xB8]+0x8] (field from the Bob Edition cheat
// table), measured in game: 0 idle, 2 attack (also stagger and death), 3 walk,
// 4 sprint, 5 run-to-walk transition, 6 attack recovery (also briefly in rolls).
// A build key pressed in state 2 or 6 is kept and applied once the character is
// free, so a swing is never cut short. Any other value never delays a switch.
enum class PlayerAction { Free, Attacking, Unknown };

constexpr PlayerAction classify_action(std::int32_t state) {
    switch (state) {
    case 2: case 6: return PlayerAction::Attacking;
    case 0: case 3: case 4: case 5: return PlayerAction::Free;
    default: return PlayerAction::Unknown;
    }
}

} // namespace ds2build::native
