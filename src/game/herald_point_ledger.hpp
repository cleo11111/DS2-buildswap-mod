#pragma once
#include <cstdint>

namespace ds2build::nativeui {
// Native E6/E2 are signed16; EC is a signed32 accounting base. In respec
// mode EC+E8 must equal pricing SL, even when free stat credit exceeds SL.
// Neither EC nor E8 is the independent build level shown in the header.
struct HeraldPointLedger {
    std::uint32_t budget=0;
    std::int32_t base_level=0;
    std::int16_t remaining=0;
};
inline bool herald_point_ledger(std::uint32_t pricing_level,std::uint32_t budget,
                               std::int32_t allocated,HeraldPointLedger& result) {
    result={};
    if(pricing_level<1 || pricing_level>838 || budget>0x7FFF || allocated<0 ||
       static_cast<std::uint32_t>(allocated)>budget)return false;
    result.budget=budget;
    result.base_level=static_cast<std::int32_t>(pricing_level)-static_cast<std::int32_t>(budget);
    result.remaining=static_cast<std::int16_t>(budget-static_cast<std::uint32_t>(allocated));
    return true;
}
} // namespace ds2build::nativeui
