#pragma once
#include <algorithm>
#include <cstdint>

namespace ds2build::native {

// A build switch keeps health as a share of the maximum. Keeping the absolute
// amount clamped to the new maximum made every switch to a build with less
// Vigor and back cost health; keeping the share neither costs nor heals.
struct HealthShare {
    std::int32_t hp = 0, maximum = 0;   // the share is hp / maximum

    bool valid() const { return hp > 0 && maximum > 0; }
    // Rounded down, so a switch never heals. A living character keeps at least
    // 1 HP; health above the old maximum counts as full.
    std::int32_t of(std::int32_t new_maximum) const {
        if (!valid() || new_maximum <= 0) return 0;
        const auto scaled = std::int64_t(std::min(hp, maximum)) * new_maximum / maximum;
        return std::int32_t(std::clamp<std::int64_t>(scaled, 1, new_maximum));
    }
};

// The exact share of the last switch, reused while the game has not changed
// health since: repeated switches then cannot lose health to rounding. Any hit,
// heal, rest, larger change of the maximum or another actor starts anew.
class HealthShareMemory {
public:
    HealthShare current(std::uintptr_t actor, std::int32_t hp, std::int32_t maximum) const {
        if (actor && actor == actor_ && hp == hp_ && nudged(maximum_, maximum) && share_.valid()) return share_;
        return {hp, maximum};
    }
    // Right after a switch the game moves the maximum by a few points by itself
    // while it rebuilds the level from the attributes and the shared level is put
    // back (measured in game: 546->550, 556->552, 1377->1373). Such a nudge keeps
    // the share; a ring or hollowing changes the maximum by more.
    static bool nudged(std::int32_t from, std::int32_t to) {
        const auto difference = from > to ? from - to : to - from;
        return difference <= std::max<std::int32_t>(8, from / 100);
    }
    void wrote(std::uintptr_t actor, std::int32_t hp, std::int32_t maximum, HealthShare share) {
        actor_ = actor; hp_ = hp; maximum_ = maximum; share_ = share;
    }

private:
    std::uintptr_t actor_ = 0;
    std::int32_t hp_ = 0, maximum_ = 0;
    HealthShare share_;
};

} // namespace ds2build::native
