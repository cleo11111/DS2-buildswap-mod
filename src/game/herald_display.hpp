#pragma once
#include "../core/build_system.hpp"

namespace ds2build::nativeui {
// Presentation only: native starting-class level plus this build's allocated
// points. Free points do not raise its displayed level. Pricing and the native
// actor still use the shared purchased SL.
inline std::int64_t allocation_level(std::uint32_t class_level, const Stats& allocation) {
    std::int64_t result=class_level;
    for(auto points:allocation)result+=points;
    return result;
}
// Original CCFF0 chooses these FE animations from the before/after values.
// Compare the displayed build levels, independently of the shared pricing SL.
constexpr std::uint32_t level_colour_animation(std::int64_t current, std::int64_t preview) {
    return preview==current ? 0x67u : preview>current ? 0x99u : 0x98u;
}
} // namespace ds2build::nativeui
