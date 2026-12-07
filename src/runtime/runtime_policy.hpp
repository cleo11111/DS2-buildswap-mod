#pragma once
#include "../core/build_system.hpp"

namespace ds2build::runtime {
// Stat transactions need SharedLevelsLive. The SharedLevels UI flag alone keeps
// real gear swaps: a UI flag never authorizes stat transactions.
constexpr SwapMode actor_swap_mode(bool equipment_swap, bool shared_level_ui, bool shared_levels_live = false) {
    return shared_levels_live ? SwapMode::SharedLevels : equipment_swap || shared_level_ui ? SwapMode::EquipmentOnly : SwapMode::FullBuild;
}
}
