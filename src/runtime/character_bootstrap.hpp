#pragma once
#include "../core/build_system.hpp"

namespace ds2build::runtime {
// SaveTick can expose an actor before its saved identity and class sheet have
// finished loading. Require a coherent, stable sample before opening a profile
// or calling the native model constructors. This gate never changes the actor.
class CharacterBootstrap {
public:
    bool observe(std::uint64_t now, const GameSnapshot& game, const Context& context,
                 const ClassBase* base) {
        bool valid = !game.character_id.empty() && game.soul_level >= 1 && game.soul_level <= 838 &&
            context.alive && (context.can_switch || context.at_bonfire || context.at_herald);
        for (std::size_t i = 0; i < StatCount; ++i)
            valid = valid && game.stats[i] >= 1 && game.stats[i] <= StatCap;
        if (base) {
            valid = valid && base->level >= 1 && base->level <= game.soul_level;
            std::int64_t allocated = 0;
            for (std::size_t i = 0; i < StatCount; ++i) {
                valid = valid && base->stats[i] >= 1 && base->stats[i] <= game.stats[i];
                allocated += game.stats[i] - base->stats[i];
            }
            // Pages 2..5 have full-SL credit; their allocated SL may exceed the
            // shared pricing SL by the starting-class level.
            valid = valid && allocated >= 0 && allocated <= game.soul_level;
        }
        if (!valid) { reset(); return false; }
        const ClassBase sample_base = base ? *base : ClassBase{};
        if (!observed_ || character_ != game.character_id || stats_ != game.stats ||
            level_ != game.soul_level || base_.stats != sample_base.stats || base_.level != sample_base.level) {
            character_ = game.character_id; stats_ = game.stats; level_ = game.soul_level;
            base_ = sample_base; since_ = now; observed_ = true; return false;
        }
        return now - since_ >= 500;
    }
    void reset() { observed_ = false; }
private:
    bool observed_ = false;
    std::string character_;
    Stats stats_{};
    std::uint32_t level_ = 0;
    ClassBase base_{};
    std::uint64_t since_ = 0;
};

// Only read/load/bootstrap failures use this retry window. An initialized
// Engine, pending save or ambiguous journal must retain its existing owner.
class BootstrapRetry {
public:
    bool due(std::uint64_t now, const std::string& character) {
        if (attempted_ && character_ == character && now - previous_ < 2000) return false;
        attempted_ = true; character_ = character; previous_ = now; return true;
    }
private:
    bool attempted_ = false;
    std::string character_;
    std::uint64_t previous_ = 0;
};
}
