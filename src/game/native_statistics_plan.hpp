#pragma once
#include "../core/build_system.hpp"
#include "herald_point_ledger.hpp"
#include <algorithm>

namespace ds2build::native {
// Pure preparation shared by the real apply path and its local native dry run.
struct StatisticsTargetPlan {
    Stats allocation_base{};
    Stats allocation{};
    std::uint32_t allocated=0;
    std::uint32_t budget=0;
    nativeui::HeraldPointLedger validation;
};
inline Result prepare_statistics_target(const ClassBase& base,const Stats& target,
        std::uint32_t level,SwapMode mode,StatisticsTargetPlan& out) {
    out={};
    if(mode==SwapMode::EquipmentOnly)
        return Result::failure(Error::InvalidState,"Equipment-only mode cannot prepare native statistics");
    if(base.level<1 || base.level>838 || level<1 || level>838)
        return Result::failure(Error::InvalidState,"Native target or starting-class level is outside limits");
    bool below_class=false;
    std::int64_t class_credit=0;
    for(std::size_t i=0;i<StatCount;++i) {
        if(base.stats[i]<1 || base.stats[i]>StatCap)
            return Result::failure(Error::StatLimit,"Native starting-class stats are outside limits");
        below_class=below_class || target[i]<base.stats[i];
        class_credit+=base.stats[i]-1;
    }
    const bool unit=mode==SwapMode::SharedLevels && below_class;
    out.allocation_base=base.stats;
    if(unit)out.allocation_base.fill(1);
    if(level<(unit?1:base.level))
        return Result::failure(Error::InvalidState,"Native target level is below its baseline");
    for(std::size_t i=0;i<StatCount;++i) {
        if(target[i]<out.allocation_base[i] || target[i]>StatCap)
            return Result::failure(Error::StatLimit,"Native target attribute is outside its baseline limits");
        out.allocation[i]=target[i]-out.allocation_base[i];
        out.allocated+=static_cast<std::uint32_t>(out.allocation[i]);
    }
    // Signed subtraction also supports the exact SL endpoint rebuilt by DS2
    // on reload, without unsigned wrap when native SL is below class SL.
    const auto pool=unit ? class_credit+static_cast<std::int64_t>(level)-base.level
                        : static_cast<std::int64_t>(level)-base.level;
    if(pool<0 || pool>0x7FFF)
        return Result::failure(Error::InvalidState,"Native target stat-point budget is outside limits");
    // Preserve the former class-based SharedLevels bound for legacy journal
    // endpoints. Engine owns exact per-profile allocations before this adapter.
    out.budget=mode==SwapMode::SharedLevels && !unit ? level : static_cast<std::uint32_t>(pool);
    if(out.allocated>out.budget)
        return Result::failure(Error::InvalidState,"Native target spends more points than its stat-point budget");
    // Original native apply requires E8>0/E6=0, even for unspent points and
    // an unchanged starting-class sheet. The Engine owns the free balances.
    const auto interval=std::max<std::uint32_t>(1,static_cast<std::uint32_t>(pool));
    if(!nativeui::herald_point_ledger(level,interval,static_cast<std::int32_t>(interval),out.validation))
        return Result::failure(Error::InvalidState,"Native target validation interval is outside limits");
    return Result::success();
}
} // namespace ds2build::native
