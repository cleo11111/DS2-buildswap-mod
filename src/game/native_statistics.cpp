#include "native_adapter.hpp"
#include "herald_point_ledger.hpp"
#include "native_statistics_plan.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <sstream>

namespace ds2build::native {
namespace {

constexpr std::size_t SheetSize = 0xCC;
constexpr std::size_t ParamSize = 0x210;
constexpr std::array<std::size_t, StatCount> NativeStatOffsets{0, 2, 4, 6, 8, 10, 16, 12, 14};

struct alignas(16) ModelBuffer { std::array<std::uint8_t, 0x110> bytes{}; };
struct alignas(16) SheetBuffer { std::array<std::uint8_t, 0xD0> bytes{}; };
struct alignas(16) MetadataBuffer { std::array<std::uint8_t, 16> bytes{}; };

bool safe_copy(std::uintptr_t source, void* target, std::size_t length) {
    if (!source || !target) return false;
    SIZE_T copied = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(source),
                             target, length, &copied) && copied == length;
}

template<class T> bool safe_value(std::uintptr_t source, T& value) {
    return safe_copy(source, &value, sizeof value);
}

template<class T> T field(const std::uint8_t* source, std::size_t offset) {
    T value{};
    std::memcpy(&value, source + offset, sizeof value);
    return value;
}

template<class T> void set_field(std::uint8_t* target, std::size_t offset, T value) {
    std::memcpy(target + offset, &value, sizeof value);
}

Stats stats(const std::uint8_t* source) {
    Stats result{};
    for (std::size_t i = 0; i < StatCount; ++i)
        result[i] = field<std::uint16_t>(source, NativeStatOffsets[i]);
    return result;
}

std::string stats_text(const Stats& values) {
    std::ostringstream out;
    out << '[';
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i) out << ',';
        out << values[i];
    }
    out << ']';
    return out.str();
}

std::size_t first_difference(const std::uint8_t* a, const std::uint8_t* b, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) if (a[i] != b[i]) return i;
    return count;
}

bool executable(std::uintptr_t pointer, std::uintptr_t base) {
    if (pointer < base || pointer >= base + 30892032u) return false;
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(reinterpret_cast<const void*>(pointer), &region, sizeof region) || region.State != MEM_COMMIT)
        return false;
    const DWORD permission = region.Protect & 0xFF;
    return !(region.Protect & PAGE_GUARD) && (permission == PAGE_EXECUTE ||
        permission == PAGE_EXECUTE_READ || permission == PAGE_EXECUTE_READWRITE || permission == PAGE_EXECUTE_WRITECOPY);
}

} // namespace

Result NativeAdapter::verify_statistics_dry_run(std::string& report) {
    statistics_calculation_verified_ = false;
    report.clear();
    if (!profile_verified_) return Result::failure(Error::VersionMismatch, "Native model profile is not verified");
    if (!on_engine_thread()) return Result::failure(Error::AdapterFailure, "Native model dry run requires the game thread");
    const auto actor = player();
    std::uintptr_t param = 0, owner = 0, vtable = 0, getter_address = 0;
    if (!actor || !safe_value(actor + 0x490, param) || !param ||
        !safe_value(param, owner) || owner != actor || !safe_value(owner, vtable) ||
        !safe_value(vtable + 0x130, getter_address) || !executable(getter_address, base_))
        return Result::failure(Error::NotInitialized, "Native model owner or metadata getter is unavailable");

    std::array<std::uint8_t, ParamSize> before{};
    if (!safe_copy(param, before.data(), before.size()))
        return Result::failure(Error::AdapterFailure, "Cannot snapshot PlayerParam for model dry run");
    const auto before_stats = stats(before.data() + 8);
    const auto before_level = field<std::uint32_t>(before.data(), 0xD0);
    if (before_level < 1 || before_level > 838 ||
        std::any_of(before_stats.begin(), before_stats.end(), [](auto value) { return value < 1 || value > 99; }))
        return Result::failure(Error::InvalidState, "Loaded native attributes are outside supported limits");

    ClassBase parsed_class{};
    const auto class_result = class_base(parsed_class);
    if (!class_result) return class_result;
    const auto derived_before=native_stat_level(parsed_class,before_stats);
    std::uint32_t allocated_level=static_cast<std::uint32_t>(derived_before);
    for (std::size_t i = 0; i < StatCount; ++i) {
        if (mode_!=SwapMode::SharedLevels && before_stats[i] < parsed_class.stats[i])
            return Result::failure(Error::InvalidState, "Loaded native attributes are below the starting class");
    }
    if(mode_==SwapMode::SharedLevels) {
        StatisticsTargetPlan loaded_plan;
        const auto loaded_valid=prepare_statistics_target(parsed_class,before_stats,before_level,mode_,loaded_plan);
        if(!loaded_valid)return loaded_valid;
    } else if(allocated_level>before_level)
        return Result::failure(Error::InvalidState,"Loaded native attributes exceed their shared level");

    // 1FBAC0 copies the loaded PlayerParam sheet, including shared SL, and
    // initializes EC/F0 from that SL for pricing. In contrast, 38D570 derives
    // sheet C8 from the primary attributes (sum excluding the two unused
    // attributes, minus 53, with a minimum of 1). Starting-class SL plus the
    // allocated deltas is the equivalent trusted calculation. After buying
    // unspent points these values differ. Normalize only the four SL bytes
    // in this LOCAL expected sheet; every other derived byte remains exact.
    SheetBuffer expected_baseline;
    std::memcpy(expected_baseline.bytes.data(), before.data() + 8, SheetSize);
    set_field<std::uint32_t>(expected_baseline.bytes.data(), 0xC8, allocated_level);

    using Constructor = void* (*)(void*);
    using BaseGetter = void* (*)(void*);
    using MetadataGetter = void* (*)(void*, void*);
    using Calculate = void* (*)(void*, void*, const void*);
    using SetStats = bool (*)(void*, const void*);
    const auto construct = reinterpret_cast<Constructor>(base_ + 0x1FB530);
    const auto construct_respec = reinterpret_cast<Constructor>(base_ + 0x1FB610);
    const auto metadata_getter = reinterpret_cast<MetadataGetter>(base_ + 0x14BB40);
    const auto calculate = reinterpret_cast<Calculate>(base_ + 0x38C0D0);
    const auto set_stats = reinterpret_cast<SetStats>(base_ + 0x38D570);
    const auto getter = reinterpret_cast<BaseGetter>(getter_address);

    ModelBuffer normal;
    construct(normal.bytes.data());
    MetadataBuffer metadata;
    void* const source_metadata = getter(reinterpret_cast<void*>(owner));
    if (!source_metadata)
        return Result::failure(Error::AdapterFailure, "Native metadata source is null");
    void* const calculated_metadata = metadata_getter(source_metadata, metadata.bytes.data());
    if (!calculated_metadata)
        return Result::failure(Error::AdapterFailure, "Native metadata result is null");

    auto local_calculation = [&](ModelBuffer& model, SheetBuffer& output) {
        output.bytes.fill(0);
        void* const result = calculate(model.bytes.data(), output.bytes.data(), calculated_metadata);
        // The normal caller accepts the returned pointer as its copy source.
        // Copy via RPM instead of assuming the calculator returns our buffer.
        return result && safe_copy(reinterpret_cast<std::uintptr_t>(result), output.bytes.data(), SheetSize);
    };

    SheetBuffer baseline;
    const bool constructor_matches = !std::memcmp(normal.bytes.data(), before.data() + 8, SheetSize);
    const bool constructor_price_matches = field<std::uint32_t>(normal.bytes.data(), 0xEC) == before_level &&
        field<std::uint32_t>(normal.bytes.data(), 0xF0) == before_level;
    const bool baseline_calculated = local_calculation(normal, baseline);
    const bool baseline_matches = baseline_calculated &&
        !std::memcmp(baseline.bytes.data(), expected_baseline.bytes.data(), SheetSize);

    bool live_model_present = false, live_model_matches = false;
    // A cached LevelUp allocation is not proof that it owns the active native
    // screen. This optional comparison stays disabled until ownership is known.

    ModelBuffer redistributed = normal;
    Stats expected = before_stats;
    bool redistribution_eligible = before_stats[0] < 99 && before_stats[5] > 1;
    bool redistribution_matches = false;
    SheetBuffer changed;
    if (redistribution_eligible) {
        ++expected[0]; --expected[5];
        std::array<std::uint16_t, 11> target{};
        std::memcpy(target.data(), normal.bytes.data(), sizeof target);
        for (std::size_t i = 0; i < StatCount; ++i)
            target[NativeStatOffsets[i] / 2] = static_cast<std::uint16_t>(expected[i]);
        // Native +/- mutates primary stats and keeps CC..E1 as a point ledger.
        // The respec constructor uses this setter to rebuild the native sheet.
        const bool target_set = set_stats(redistributed.bytes.data(), target.data());
        set_field<std::int16_t>(redistributed.bytes.data(), 0xCC, 1);
        set_field<std::int16_t>(redistributed.bytes.data(), 0xCC + 10, -1);
        redistribution_matches = target_set && local_calculation(redistributed, changed) &&
            stats(changed.bytes.data()) == expected &&
            field<std::uint32_t>(changed.bytes.data(), 0xC8) == allocated_level;
    }

    // Purchasing a shared level leaves its point unallocated in every preset.
    // Probe both a native purchase model and a future constructor source with
    // elevated shared/pricing SL, without applying either output to the
    // character. Unallocated points must not alter its derived stat sheet.
    ModelBuffer unallocated_purchase = normal;
    set_field<std::uint32_t>(unallocated_purchase.bytes.data(), 0xE8, 1);
    set_field<std::uint32_t>(unallocated_purchase.bytes.data(), 0xF0, before_level + 1);
    SheetBuffer unallocated_output;
    const bool unallocated_calculated = local_calculation(unallocated_purchase, unallocated_output);
    const auto unallocated_level = field<std::uint32_t>(unallocated_output.bytes.data(), 0xC8);
    const bool unallocated_matches = unallocated_calculated &&
        !std::memcmp(unallocated_output.bytes.data(), expected_baseline.bytes.data(), SheetSize);
    ModelBuffer elevated_source = normal;
    set_field<std::uint32_t>(elevated_source.bytes.data(), 0xC8, before_level + 1);
    set_field<std::uint32_t>(elevated_source.bytes.data(), 0xEC, before_level + 1);
    set_field<std::uint32_t>(elevated_source.bytes.data(), 0xF0, before_level + 1);
    SheetBuffer elevated_output;
    const bool elevated_calculated = local_calculation(elevated_source, elevated_output);
    const auto elevated_level = field<std::uint32_t>(elevated_output.bytes.data(), 0xC8);
    const bool elevated_matches = elevated_calculated &&
        !std::memcmp(elevated_output.bytes.data(), expected_baseline.bytes.data(), SheetSize);

    ModelBuffer respec;
    construct_respec(respec.bytes.data());
    const auto native_class_stats = stats(respec.bytes.data());
    const auto native_class_level = field<std::uint32_t>(respec.bytes.data(), 0xC8);
    const bool class_matches = class_result && parsed_class.stats == native_class_stats &&
        parsed_class.level == native_class_level;
    auto ledger_base=native_class_stats;
    auto ledger_level=native_class_level;
    bool below_class=false;
    for(std::size_t i=0;i<StatCount;++i)below_class=below_class || before_stats[i]<native_class_stats[i];
    if(mode_==SwapMode::SharedLevels && below_class){ledger_base.fill(1);ledger_level=1;}
    bool respec_eligible = before_level >= ledger_level;
    std::int32_t points = 0;
    for (std::size_t i = 0; i < StatCount; ++i) {
        const auto delta = before_stats[i] - ledger_base[i];
        if (delta < 0) respec_eligible = false;
        points += delta;
        set_field<std::int16_t>(respec.bytes.data(), 0xCC + NativeStatOffsets[i], static_cast<std::int16_t>(delta));
    }
    set_field<std::int16_t>(respec.bytes.data(), 0xE2, static_cast<std::int16_t>(points));
    set_field<std::int16_t>(respec.bytes.data(), 0xE6, 0);
    std::array<std::uint16_t, 11> current_native_stats{};
    std::memcpy(current_native_stats.data(), before.data() + 8, sizeof current_native_stats);
    const bool respec_target_set = set_stats(respec.bytes.data(), current_native_stats.data());
    SheetBuffer respec_output;
    const bool respec_calculated = respec_eligible && respec_target_set && local_calculation(respec, respec_output);
    const bool respec_matches = respec_calculated &&
        !std::memcmp(respec_output.bytes.data(), expected_baseline.bytes.data(), SheetSize);

    // Verify the new secondary-page floor entirely in local native models.
    // The real PlayerParam and its save are never used as scratch storage.
    auto unit_probe=[&](std::uint16_t extra) {
        ModelBuffer unit;construct_respec(unit.bytes.data());
        std::array<std::uint16_t,11> values{};
        std::memcpy(values.data(),unit.bytes.data(),sizeof values);
        Stats expected_unit;expected_unit.fill(1);expected_unit[0]+=extra;
        for(std::size_t i=0;i<StatCount;++i)values[NativeStatOffsets[i]/2]=static_cast<std::uint16_t>(expected_unit[i]);
        if(!set_stats(unit.bytes.data(),values.data()))return false;
        std::memset(unit.bytes.data()+0xCC,0,22);
        set_field<std::int16_t>(unit.bytes.data(),0xCC,static_cast<std::int16_t>(extra));
        set_field<std::int16_t>(unit.bytes.data(),0xE2,static_cast<std::int16_t>(extra));
        set_field<std::int16_t>(unit.bytes.data(),0xE4,0);set_field<std::int16_t>(unit.bytes.data(),0xE6,0);
        set_field<std::uint32_t>(unit.bytes.data(),0xE8,before_level);
        set_field<std::uint32_t>(unit.bytes.data(),0xEC,0);set_field<std::uint32_t>(unit.bytes.data(),0xF0,before_level);
        set_field<std::uint32_t>(unit.bytes.data(),0xF4,field<std::uint32_t>(before.data(),0xEC));
        set_field<std::uint32_t>(unit.bytes.data(),0xF8,field<std::uint32_t>(before.data(),0xEC));
        set_field<std::uint32_t>(unit.bytes.data(),0xFC,0);set_field<std::uint8_t>(unit.bytes.data(),0x100,1);
        using Validator=bool(*)(const void*);
        if(!reinterpret_cast<Validator>(base_+0x1FBD70)(unit.bytes.data()))return false;
        SheetBuffer output;
        return local_calculation(unit,output) && stats(output.bytes.data())==expected_unit &&
            field<std::uint32_t>(output.bytes.data(),0xC8)==native_stat_level(parsed_class,expected_unit);
    };
    const bool unit_base_matches=unit_probe(0),unit_increment_matches=unit_probe(1);

    // Exercise the stat-credit Herald ledger on LOCAL models, including a
    // negative EC accounting base. Never use PlayerParam as probe storage.
    auto stat_credit_probe=[&]() {
        if(mode_!=SwapMode::SharedLevels)return true;
        State state;state.class_base=parsed_class.stats;
        const auto credit=secondary_initial_points(state);
        nativeui::HeraldPointLedger ledger;
        if(!nativeui::herald_point_ledger(parsed_class.level,credit,0,ledger))return false;
        ModelBuffer model;construct_respec(model.bytes.data());
        std::array<std::uint16_t,11> values{};
        std::memcpy(values.data(),model.bytes.data(),sizeof values);
        Stats target;target.fill(1);
        const auto prepare_stats=[&]() {
            for(std::size_t i=0;i<StatCount;++i)values[NativeStatOffsets[i]/2]=static_cast<std::uint16_t>(target[i]);
            return set_stats(model.bytes.data(),values.data());
        };
        const auto matches=[&]() {
            SheetBuffer output;
            return local_calculation(model,output) && stats(output.bytes.data())==target &&
                field<std::uint32_t>(output.bytes.data(),0xC8)==native_stat_level(parsed_class,target);
        };
        if(!prepare_stats())return false;
        std::memset(model.bytes.data()+0xCC,0,22);
        set_field<std::int16_t>(model.bytes.data(),0xE2,0);
        set_field<std::int16_t>(model.bytes.data(),0xE4,0);
        set_field<std::int16_t>(model.bytes.data(),0xE6,ledger.remaining);
        set_field<std::uint32_t>(model.bytes.data(),0xE8,ledger.budget);
        set_field<std::int32_t>(model.bytes.data(),0xEC,ledger.base_level);
        set_field<std::uint32_t>(model.bytes.data(),0xF0,parsed_class.level);
        set_field<std::uint32_t>(model.bytes.data(),0xF4,0);
        set_field<std::uint32_t>(model.bytes.data(),0xF8,0);
        set_field<std::uint32_t>(model.bytes.data(),0xFC,0);
        set_field<std::uint8_t>(model.bytes.data(),0x100,1);
        if(!matches())return false;
        if(credit) {
            using Change=bool(*)(void*,std::int32_t);
            if(!reinterpret_cast<Change>(base_+0x1FBA30)(model.bytes.data(),0))return false;
            ++target[0];
            if(!matches() || field<std::int16_t>(model.bytes.data(),0xE6)!=static_cast<std::int32_t>(credit)-1 ||
               field<std::int16_t>(model.bytes.data(),0xE2)!=1)return false;
            if(!reinterpret_cast<Change>(base_+0x1FB890)(model.bytes.data(),0))return false;
            --target[0];
            if(!matches() || field<std::int16_t>(model.bytes.data(),0xE6)!=static_cast<std::int32_t>(credit) ||
               field<std::int16_t>(model.bytes.data(),0xE2)!=0)return false;
        }
        auto remaining=credit;
        for(std::size_t i=0;i<StatCount;++i) {
            const auto added=std::min<std::uint32_t>(remaining,StatCap-1);
            target[i]+=added;remaining-=added;
            set_field<std::int16_t>(model.bytes.data(),0xCC+NativeStatOffsets[i],static_cast<std::int16_t>(added));
        }
        if(remaining || !prepare_stats())return false;
        StatisticsTargetPlan apply_plan;
        if(!prepare_statistics_target(parsed_class,target,parsed_class.level,mode_,apply_plan))return false;
        for(std::size_t i=0;i<StatCount;++i)
            set_field<std::int16_t>(model.bytes.data(),0xCC+NativeStatOffsets[i],static_cast<std::int16_t>(apply_plan.allocation[i]));
        set_field<std::int16_t>(model.bytes.data(),0xE2,static_cast<std::int16_t>(apply_plan.allocated));
        set_field<std::int16_t>(model.bytes.data(),0xE6,0);
        set_field<std::uint32_t>(model.bytes.data(),0xE8,apply_plan.validation.budget);
        set_field<std::int32_t>(model.bytes.data(),0xEC,apply_plan.validation.base_level);
        using Validator=bool(*)(const void*);
        return matches() && (!credit || reinterpret_cast<Validator>(base_+0x1FBD70)(model.bytes.data()));
    };
    const bool stat_credit_matches=stat_credit_probe();

    std::array<std::uint8_t, ParamSize> after{};
    const bool unchanged = safe_copy(param, after.data(), after.size()) && before == after;
    std::ostringstream summary;
    summary << "Native statistics dry run: ctor_sheet=" << constructor_matches
        << "; ctor_price=" << constructor_price_matches
        << "; shared_SL=" << before_level << "; allocated_SL=" << allocated_level
        << "; unspent=" << static_cast<std::int32_t>(before_level) - static_cast<std::int32_t>(allocated_level)
        << "; baseline_sheet=" << baseline_matches
        << "; calculated_SL=" << field<std::uint32_t>(baseline.bytes.data(), 0xC8)
        << "; live_model=" << live_model_present << "/" << live_model_matches
        << "; same_level_redistribution=" << redistribution_eligible << "/" << redistribution_matches
        << "; unallocated_level=" << unallocated_calculated << "/" << unallocated_matches
        << "/" << unallocated_level << "; elevated_source_level=" << elevated_calculated << "/" << elevated_matches << "/" << elevated_level
        << "; respec_sheet=" << respec_eligible << "/" << respec_matches
        << "; respec_SL=" << field<std::uint32_t>(respec_output.bytes.data(), 0xC8)
        << "; native_class=" << native_class_level << stats_text(native_class_stats)
        << "; parsed_class=" << parsed_class.level << stats_text(parsed_class.stats)
        << "; class_matches=" << class_matches << "; unit_base=" << unit_base_matches
        << "; unit_increment=" << unit_increment_matches << "; signed_stat_credit=" << stat_credit_matches
        << "; PlayerParam_unchanged=" << unchanged;
    if (baseline_calculated && !baseline_matches)
        summary << "; baseline_first_diff=0x" << std::hex
            << first_difference(baseline.bytes.data(), expected_baseline.bytes.data(), SheetSize) << std::dec;
    if (redistribution_eligible && !redistribution_matches)
        summary << "; changed_stats=" << stats_text(stats(changed.bytes.data()))
            << "; changed_SL=" << field<std::uint32_t>(changed.bytes.data(), 0xC8);
    if (respec_calculated && !respec_matches)
        summary << "; respec_first_diff=0x" << std::hex
            << first_difference(respec_output.bytes.data(), expected_baseline.bytes.data(), SheetSize) << std::dec;
    report = summary.str();
    if (!unchanged) return Result::failure(Error::RecoveryRequired, "PlayerParam changed during the native calculation dry run");
    if (!constructor_matches || !constructor_price_matches || !baseline_matches ||
        !unallocated_matches || !elevated_matches || (redistribution_eligible && !redistribution_matches) ||
        !class_matches || !respec_matches || !unit_base_matches || !unit_increment_matches || !stat_credit_matches)
        return Result::failure(Error::AdapterFailure, "Native model calculation or starting-class comparison failed");
    statistics_calculation_verified_ = true;
    return Result::success();
}

Result NativeAdapter::statistics_apply(const GameSnapshot& current,
                                      const GameSnapshot& target,
                                      bool receipt_refund) {
    if (!profile_verified_ || !statistics_calculation_verified_)
        return Result::failure(Error::AdapterFailure, "Native statistics calculation is not verified");
    if (!on_engine_thread())
        return Result::failure(Error::AdapterFailure, "Native statistics apply requires the game thread");
    if (current.character_id != target.character_id)
        return Result::failure(Error::WrongCharacter, "Native statistics target belongs to another character");
    if (target.soul_level < 1 || target.soul_level > 838 ||
        current.souls > 999999999 || target.souls > 999999999)
        return Result::failure(Error::InvalidState, "Native statistics target exceeds game limits");
    if (target.souls > current.souls && !receipt_refund)
        return Result::failure(Error::AdapterFailure, "Increasing souls requires a verified rollback receipt");

    GameSnapshot observed;
    ds2build::Context context;
    auto result = read(observed, context);
    if (!result) return result;
    // Equipment may already have been changed by the caller's transaction;
    // these are the values owned by this part of that transaction.
    if (observed.character_id != current.character_id || observed.stats != current.stats ||
        observed.soul_level != current.soul_level || observed.souls != current.souls)
        return Result::failure(Error::AdapterFailure, "Character statistics changed before native apply");

    const auto actor = player();
    std::uintptr_t param = 0, owner = 0, vtable = 0, getter_address = 0;
    if (!actor || !safe_value(actor + 0x490, param) || !param ||
        !safe_value(param, owner) || owner != actor || !safe_value(owner, vtable) ||
        !safe_value(vtable + 0x130, getter_address) || !executable(getter_address, base_))
        return Result::failure(Error::NotInitialized, "Native statistics owner or metadata is unavailable");

    ClassBase base;
    result = class_base(base);
    if (!result) return result;
    StatisticsTargetPlan plan;
    result=prepare_statistics_target(base,target.stats,target.soul_level,mode_,plan);
    if(!result)return result;

    using Constructor = void* (*)(void*);
    using SetStats = bool (*)(void*, const void*);
    using Validator = bool (*)(const void*);
    using BaseGetter = void* (*)(void*);
    using MetadataGetter = void* (*)(void*, void*);
    using Calculate = void* (*)(void*, void*, const void*);
    using Apply = void (*)(void*, const void*);
    const auto construct_respec = reinterpret_cast<Constructor>(base_ + 0x1FB610);
    const auto set_stats = reinterpret_cast<SetStats>(base_ + 0x38D570);
    const auto valid = reinterpret_cast<Validator>(base_ + 0x1FBD70);
    const auto getter = reinterpret_cast<BaseGetter>(getter_address);
    const auto metadata_getter = reinterpret_cast<MetadataGetter>(base_ + 0x14BB40);
    const auto calculate = reinterpret_cast<Calculate>(base_ + 0x38C0D0);
    const auto apply_native = reinterpret_cast<Apply>(base_ + Profile::NativeLevelUpApply);

    ModelBuffer model;
    construct_respec(model.bytes.data());
    if (stats(model.bytes.data()) != base.stats ||
        field<std::uint32_t>(model.bytes.data(), 0xC8) != base.level)
        return Result::failure(Error::AdapterFailure, "Native respec constructor disagrees with the starting class");
    std::array<std::uint16_t, 11> native_stats{};
    if (!safe_copy(param + 8, native_stats.data(), sizeof native_stats))
        return Result::failure(Error::AdapterFailure, "Cannot read the native attribute input");
    for (std::size_t i = 0; i < StatCount; ++i)
        native_stats[NativeStatOffsets[i] / 2] = static_cast<std::uint16_t>(target.stats[i]);
    if (!set_stats(model.bytes.data(), native_stats.data()))
        return Result::failure(Error::AdapterFailure, "Native attribute model rejected the target statistics");

    // The CC ledger is used by the native menu for point bookkeeping. Its
    // primary stat sheet has already been rebuilt by the verified setter.
    std::memset(model.bytes.data() + 0xCC, 0, 22);
    for (std::size_t i = 0; i < StatCount; ++i)
        set_field<std::int16_t>(model.bytes.data(), 0xCC + NativeStatOffsets[i],
            static_cast<std::int16_t>(plan.allocation[i]));
    set_field<std::int16_t>(model.bytes.data(), 0xE2, static_cast<std::int16_t>(plan.allocated));
    set_field<std::int16_t>(model.bytes.data(), 0xE4, 0);
    set_field<std::int16_t>(model.bytes.data(), 0xE6, 0);
    // The original apply refuses an empty operation (E8 == 0). Restoring an
    // unlevelled starting class is still a valid transaction. For that case
    // use a one-step validation interval ending at its unchanged level.
    set_field<std::uint32_t>(model.bytes.data(), 0xE8, plan.validation.budget);
    set_field<std::int32_t>(model.bytes.data(), 0xEC, plan.validation.base_level);
    set_field<std::uint32_t>(model.bytes.data(), 0xF0, target.soul_level);
    const auto charged_souls = target.souls <= current.souls ? target.souls : current.souls;
    set_field<std::uint32_t>(model.bytes.data(), 0xF4, static_cast<std::uint32_t>(current.souls));
    set_field<std::uint32_t>(model.bytes.data(), 0xF8, static_cast<std::uint32_t>(charged_souls));
    set_field<std::uint32_t>(model.bytes.data(), 0xFC, 0);
    set_field<std::uint8_t>(model.bytes.data(), 0x100, 1);
    if (!valid(model.bytes.data()))
        return Result::failure(Error::AdapterFailure, "Native level-up validator rejected the prepared model");

    MetadataBuffer metadata;
    const auto source_metadata = getter(reinterpret_cast<void*>(owner));
    const auto calculated_metadata = source_metadata ? metadata_getter(source_metadata, metadata.bytes.data()) : nullptr;
    if (!calculated_metadata)
        return Result::failure(Error::AdapterFailure, "Native statistics metadata is unavailable");
    SheetBuffer calculated;
    const auto calculated_source = calculate(model.bytes.data(), calculated.bytes.data(), calculated_metadata);
    if (!calculated_source || !safe_copy(reinterpret_cast<std::uintptr_t>(calculated_source), calculated.bytes.data(), SheetSize) ||
        stats(calculated.bytes.data()) != target.stats ||
        field<std::uint32_t>(calculated.bytes.data(), 0xC8) != native_stat_level(base,target.stats))
        return Result::failure(Error::AdapterFailure, "Native recalculation did not produce the requested attributes");

    // The native caller treats this operation as void. Its success is checked
    // from the character snapshot, rather than an undefined return register.
    apply_native(reinterpret_cast<void*>(param), model.bytes.data());
    // Native calculation derives SL from allocated attributes. Purchased but
    // unspent points live in the mod profile; preserve their shared SL in the
    // PlayerParam runtime field after all native refresh operations. DS2 can
    // rebuild this field from attributes when loading: the SharedLevels Engine
    // restores its separate pricing SL through a checked transaction then.
    set_field<std::uint32_t>(reinterpret_cast<std::uint8_t*>(param), 0xD0, target.soul_level);
    if (target.souls > current.souls)
        set_field<std::uint32_t>(reinterpret_cast<std::uint8_t*>(param), 0xEC, static_cast<std::uint32_t>(target.souls));
    std::array<std::uint8_t, ParamSize> final{};
    if (!safe_copy(param, final.data(), final.size()) || stats(final.data() + 8) != target.stats ||
        field<std::uint32_t>(final.data(), 0xD0) != target.soul_level ||
        field<std::uint32_t>(final.data(), 0xEC) != target.souls)
        return Result::failure(Error::AdapterFailure, "Native statistics apply failed its final snapshot verification");
    return Result::success();
}

Result NativeAdapter::reassert_shared_level(const GameSnapshot& current, std::uint32_t level) {
    if (mode_ != SwapMode::SharedLevels || !capabilities().statistics || !on_engine_thread())
        return Result::failure(Error::AdapterFailure, "Shared level correction requires the verified statistics gate and game thread");
    if (level < 1 || level > 838) return Result::failure(Error::InvalidState, "Shared level is outside native limits");
    GameSnapshot observed; ds2build::Context context;
    auto result = read(observed, context); if (!result) return result;
    if (observed != current) return Result::failure(Error::AdapterFailure, "Character changed before the level correction");
    ClassBase base; result = class_base(base); if (!result) return result;
    if (native_stat_level(base, current.stats) != static_cast<std::int64_t>(current.soul_level))
        return Result::failure(Error::ExternalProgression, "Native level is not the one derived from the attributes");
    const auto actor = player();
    std::uintptr_t param = 0, owner = 0;
    if (!actor || !safe_value(actor + 0x490, param) || !param || !safe_value(param, owner) || owner != actor)
        return Result::failure(Error::NotInitialized, "Native statistics owner is unavailable");
    set_field<std::uint32_t>(reinterpret_cast<std::uint8_t*>(param), 0xD0, level);
    auto expected = current; expected.soul_level = level;
    result = read(observed, context); if (!result) return result;
    return observed == expected ? Result::success()
        : Result::failure(Error::AdapterFailure, "Shared level correction did not produce the expected character");
}

} // namespace ds2build::native
