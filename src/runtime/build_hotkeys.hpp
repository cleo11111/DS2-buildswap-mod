#pragma once
#include "../core/build_system.hpp"
#include <array>

namespace ds2build::runtime {

enum class BuildKeyKind { None, Direct, Cycle };
struct BuildKeyRequest {
    BuildKeyKind kind = BuildKeyKind::None;
    std::size_t preset = 0;
};

// A native menu may release graphics/jobs over multiple frames. Consume keys
// through that interval and require fresh input after a stable return to play.
class WorldSwitchGate {
public:
    bool poll(bool clear, std::uint64_t now) {
        if(!clear) { tracking_=false; return false; }
        if(!tracking_) { tracking_=true; since_=now; return false; }
        return now>=since_ && now-since_>=250;
    }
private:
    bool tracking_=false;
    std::uint64_t since_=0;
};

// Consume physical rising edges even while focus/modifiers/menus reject input.
// Returning to the game or leaving a menu must not replay a held number key.
class BuildKeyLatch {
public:
    BuildKeyRequest poll(const std::array<bool, PresetCount>& pages, bool cycle,
                         bool direct_allowed, bool cycle_allowed) {
        BuildKeyRequest request;
        std::size_t presses = 0;
        for (std::size_t i = 0; i < PresetCount; ++i)
            if (pages[i] && !previous_pages_[i]) { ++presses; request.preset = i; }
        const bool cycle_pressed = cycle && !previous_cycle_;
        previous_pages_ = pages; previous_cycle_ = cycle;
        if (!primed_) { primed_ = true; return {}; }
        if (direct_allowed && presses) {
            if (presses == 1) request.kind = BuildKeyKind::Direct;
            return request; // Simultaneous numbers never pick an arbitrary page.
        }
        if (cycle_allowed && cycle_pressed) return {BuildKeyKind::Cycle, 0};
        return {};
    }
private:
    std::array<bool, PresetCount> previous_pages_{};
    bool previous_cycle_ = false, primed_ = false;
};

} // namespace ds2build::runtime
