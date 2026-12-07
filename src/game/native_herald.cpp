#include "native_herald.hpp"
#include "native_adapter.hpp"
#include "herald_display.hpp"
#include "herald_point_ledger.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <array>
#include <cstring>
#include <algorithm>
#include <cmath>

namespace ds2build::native {
namespace {
constexpr std::size_t ModelOffset = 0x1CB0;
constexpr std::size_t ModelSize = 0x104;
constexpr std::array<std::size_t, StatCount> StatOffsets{0,2,4,6,8,10,16,12,14};
constexpr std::array<std::uint8_t,15> CloseGroupPrefix{
    0x40,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0x01,0x48,0x8b,0xd9,0xff,0x50,0x30};
constexpr std::array<std::uint8_t,10> ResetInputPrefix{
    0x48,0x89,0x5c,0x24,0x10,0x57,0x48,0x83,0xec,0x60};
constexpr std::array<std::uint8_t,7> FrameStartPrefix{0x48,0x8b,0x49,0x38,0x48,0x85,0xc9};
constexpr std::array<std::uint8_t,7> FrameEndPrefix{0x48,0x8b,0x49,0x38,0x48,0x85,0xc9};
constexpr std::array<std::uint8_t,7> FramePlayPrefix{0x48,0x89,0x5c,0x24,0x08,0x48,0x89};
constexpr std::array<std::uint8_t,4> FrameHiddenPrefix{0x88,0x51,0x44,0xc3};
// Exact successful-confirm UI tail CA0D1..CA0F5. Its earlier PlayerParam
// apply and Soul Vessel branches must never run a second time.
constexpr std::array<std::uint8_t,37> ConfirmCloseTailBytes{
    0x48,0x8b,0xcf,0xe8,0x27,0xba,0x03,0x00,0x48,0x8b,0x07,0x48,0x8b,0xcf,
    0xff,0x50,0x20,0x48,0x8b,0xcf,0xe8,0x06,0xfa,0x03,0x00,0x48,0x8b,0x07,
    0x48,0x8b,0xcf,0x89,0x77,0x28,0xff,0x50,0x40};
bool read(std::uintptr_t source, void* out, std::size_t size) {
    SIZE_T copied=0;
    return source && ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(source),out,size,&copied) && copied==size;
}
template<class T> T value(std::uintptr_t source) { T result{};read(source,&result,sizeof(result));return result; }
template<std::size_t N> bool matches(std::uintptr_t address,const std::array<std::uint8_t,N>& expected) {
    std::array<std::uint8_t,N> actual{};
    return read(address,actual.data(),actual.size()) && actual==expected;
}
template<class T> void set(std::uint8_t* data,std::size_t offset,T item) { std::memcpy(data+offset,&item,sizeof(item)); }
Result fail(const char* detail) { return Result::failure(Error::AdapterFailure,detail); }
}

bool NativeHeraldDraft::valid_group(std::uintptr_t group) const {
    GameSnapshot current;
    ds2build::Context context;
    if(!group || !value<std::uint8_t>(group+0x1e) || group!=adapter_.level_up_group() ||
       !adapter_.read(current,context) || !context.at_herald) return false;
    const auto count=value<std::uint32_t>(group+0x40);
    return group && value<std::uintptr_t>(group)==base_+Profile::LevelUpVtable &&
        value<std::uintptr_t>(group+0x68)==group && count>0 && count<128 &&
        value<std::uintptr_t>(group+0x38) && value<std::uintptr_t>(group+0x48);
}
bool NativeHeraldDraft::active() const {
    return valid_group(group_) && value<std::uintptr_t>(group_+0x48)==scene_;
}
bool NativeHeraldDraft::owns(std::uintptr_t group) const { return group==group_ && active(); }
Result NativeHeraldDraft::check_confirmation_close() const {
    if(!adapter_.on_engine_thread() || !active())
        return fail("Native Herald confirmation close requires the owned screen on the game thread");
    if(!matches(base_+CloseGroup,CloseGroupPrefix) || !matches(base_+ResetInput,ResetInputPrefix) ||
       !matches(base_+ConfirmCloseTail,ConfirmCloseTailBytes) ||
       value<std::uintptr_t>(base_+Profile::LevelUpVtable+0x20)!=base_+RestoreControls ||
       value<std::uintptr_t>(base_+Profile::LevelUpVtable+0x40)!=base_+UpdateControls)
        return Result::failure(Error::VersionMismatch,"Native Herald confirmation close profile differs");
    return Result::success();
}
Result NativeHeraldDraft::finish_confirmation() {
    auto result=check_confirmation_close();if(!result)return result;
    const auto group=group_;
    // Restore the ordinary UI model from the committed actor and release
    // our claim while the native job still owns this active group.
    close();
    using Action=void(*)(void*);
    auto* object=reinterpret_cast<void*>(group);
    reinterpret_cast<Action>(base_+CloseGroup)(object);
    reinterpret_cast<Action>(base_+RestoreControls)(object);
    reinterpret_cast<Action>(base_+ResetInput)(object);
    const std::uint32_t state=0;
    std::memcpy(reinterpret_cast<void*>(group+0x28),&state,sizeof state);
    reinterpret_cast<Action>(base_+UpdateControls)(object);
    // The ordinary native job sees +1E=0 and performs its own pop/disposal;
    // do not destroy the group, release its FeJob or re-seed a closing screen.
    std::uint8_t active=1;
    if(!read(group+0x1e,&active,sizeof active) || active)
        return fail("Native Herald confirmation close did not deactivate its group");
    return Result::success();
}
void NativeHeraldDraft::close() {
    GameSnapshot current;ds2build::Context context;
    if(original_captured_ && adapter_.on_engine_thread() &&
       group_==adapter_.level_up_group() &&
       value<std::uintptr_t>(group_+0x48)==scene_ &&
       adapter_.read(current,context) && current.character_id==character_id_) {
        auto restored=original_model_;
        if(current.stats!=original_character_.stats || current.soul_level!=original_character_.soul_level ||
           current.souls!=original_character_.souls) {
            // A committed active-page allocation may have changed PlayerParam.
            // Restore a fresh ordinary UI model instead of a stale preimage.
            alignas(16) std::array<std::uint8_t,0x110> refreshed{};
            using Constructor=void*(*)(void*);
            reinterpret_cast<Constructor>(base_+0x1FB530)(refreshed.data());
            std::memcpy(restored.data(),refreshed.data(),restored.size());
        }
        std::memcpy(reinterpret_cast<void*>(group_+ModelOffset),restored.data(),restored.size());
        std::memcpy(reinterpret_cast<void*>(group_+0x1DB0),&original_mode_,sizeof(original_mode_));
    }
    if(group_)adapter_.clear_herald_draft(group_);
    group_=scene_=0;character_id_.clear();pool_=0;preset_=0;
    original_captured_=false;active_only_=false;purchases_=false;ledger_={};displayed_quote_={};price_displayed_=false;
    mouse_regions_ready_=false;
    original_model_={};original_mode_=0;original_character_={};
}

Result NativeHeraldDraft::seed(std::uintptr_t group,const State& state,std::size_t preset,
                               const GameSnapshot& current,bool active_only,bool require_actor_stats,bool allow_purchases) {
    if(!adapter_.on_engine_thread()) return fail("Native Herald draft requires the verified game thread");
    if (!valid_group(group)) return fail("Native Herald screen is not active");
    auto validation=validate(state);if(!validation)return validation;
    if(preset>=PresetCount)return Result::failure(Error::InvalidIndex,"Native Herald page is out of range");
    if(active_only && preset!=state.active_index)
        return Result::failure(Error::InactivePreset,"Switch to this build before allocating its points");
    if(active_only && require_actor_stats && current.stats!=effective_stats(state,preset))
        return Result::failure(Error::ExternalProgression,"Native attributes differ from the active build");
    if(state.character_id!=current.character_id || shared_level(state)!=current.soul_level)
        return Result::failure(Error::WrongCharacter,"Native Herald page does not match the loaded character and level");
    const auto pool=state.purchased_points+state.presets[preset].initial_points;
    nativeui::HeraldPointLedger points;
    if(!nativeui::herald_point_ledger(shared_level(state),pool,allocated_points(state.presets[preset]),points))
        return fail("Native Herald point ledger exceeds its supported range");

    // These verified native functions recalculate local buffers only. No
    // PlayerParam, inventory, souls or save memory is touched by this helper.
    alignas(16) std::array<std::uint8_t,0x110> prepared{};
    using Constructor=void*(*)(void*);
    using Setter=bool(*)(void*,const void*);
    reinterpret_cast<Constructor>(base_+0x1FB610)(prepared.data());
    for(std::size_t i=0;i<StatCount;++i)
        if(value<std::uint16_t>(reinterpret_cast<std::uintptr_t>(prepared.data())+StatOffsets[i])!=state.class_base[i])
            return fail("Native Herald class baseline disagrees with the profile");
    std::array<std::uint16_t,11> target{};
    std::memcpy(target.data(),prepared.data(),sizeof(target));
    const auto attributes=effective_stats(state,preset);
    for(std::size_t i=0;i<StatCount;++i)target[StatOffsets[i]/2]=static_cast<std::uint16_t>(attributes[i]);
    if(!reinterpret_cast<Setter>(base_+0x38D570)(prepared.data(),target.data()))
        return fail("Native Herald attribute setter rejected the draft");
    std::memset(prepared.data()+0xCC,0,22);
    for(std::size_t i=0;i<StatCount;++i)
        set<std::int16_t>(prepared.data(),0xCC+StatOffsets[i],static_cast<std::int16_t>(state.presets[preset].allocated[i]));
    set<std::int16_t>(prepared.data(),0xE2,static_cast<std::int16_t>(allocated_points(state.presets[preset])));
    set<std::int16_t>(prepared.data(),0xE4,0);
    set<std::int16_t>(prepared.data(),0xE6,points.remaining);
    set<std::uint32_t>(prepared.data(),0xE8,points.budget);
    set<std::int32_t>(prepared.data(),0xEC,points.base_level);
    set<std::uint32_t>(prepared.data(),0xF0,shared_level(state));
    set<std::uint32_t>(prepared.data(),0xF4,0);
    set<std::uint32_t>(prepared.data(),0xF8,0);
    set<std::uint32_t>(prepared.data(),0xFC,0);
    set<std::uint8_t>(prepared.data(),0x100,1);
    if(group_ && group_!=group)return fail("Another native Herald draft is still owned");
    std::array<std::uint8_t,ModelSize> original{};
    const auto mode=value<std::uint8_t>(group+0x1DB0);
    if(!original_captured_ && (!read(group+ModelOffset,original.data(),original.size()) || mode!=0))
        return fail("Cannot capture the original normal Herald UI model");
    // Capture the proven normal Herald origin before changing its UI model.
    // A Soul Vessel screen cannot acquire this claim.
    auto claim=adapter_.claim_herald_draft(group);if(!claim)return claim;
    if(!original_captured_) {original_model_=original;original_mode_=mode;original_character_=current;original_captured_=true;}
    // Existing respec UI uses E6 as remaining points and permits subtraction
    // only when that stat's CC ledger is positive. Baselines cannot be reduced.
    std::memcpy(reinterpret_cast<void*>(group+ModelOffset),prepared.data(),ModelSize);
    const std::uint8_t respec_mode=1;
    std::memcpy(reinterpret_cast<void*>(group+0x1DB0),&respec_mode,sizeof(respec_mode));
    group_=group;scene_=value<std::uintptr_t>(group+0x48);
    character_id_=state.character_id;preset_=preset;pool_=pool;active_only_=active_only;
    purchases_=allow_purchases;ledger_=state;
    return purchases_ ? refresh_purchase(current) : Result::success();
}

Result NativeHeraldDraft::read_allocation(Stats& result) const {
    if(!adapter_.on_engine_thread() || !active())return fail("Native Herald draft owner or game thread changed");
    std::array<std::uint8_t,ModelSize> data{};
    if(!read(group_+ModelOffset,data.data(),data.size()))return fail("Cannot read native Herald model");
    std::int32_t spent=0;
    for(std::size_t i=0;i<StatCount;++i) {
        std::uint16_t attr=0;std::int16_t ledger=0;
        std::memcpy(&attr,data.data()+StatOffsets[i],2);
        std::memcpy(&ledger,data.data()+0xcc+StatOffsets[i],2);
        result[i]=static_cast<std::int32_t>(attr)-preset_base_stats(ledger_,preset_)[i];
        if(result[i]<0 || attr>StatCap || ledger!=result[i])return fail("Native Herald attributes and allocation disagree");
        spent+=result[i];
    }
    std::int16_t model_spent=0;std::memcpy(&model_spent,data.data()+0xe2,2);
    return spent==model_spent ? Result::success() : fail("Native Herald spent ledger disagrees with its attributes");
}

Result NativeHeraldDraft::purchase_quote(const GameSnapshot& current,AllocationQuote& quote) const {
    quote={};
    if(!purchases_ || current.character_id!=character_id_ || shared_level(ledger_)!=current.soul_level ||
       ledger_.active_index!=preset_)return fail("Native Herald purchase draft no longer belongs to the active ledger");
    Stats allocation{};auto result=read_allocation(allocation);if(!result)return result;
    return quote_shared_allocation(adapter_,ledger_,preset_,allocation,quote);
}

Result NativeHeraldDraft::refresh_purchase(const GameSnapshot& current) {
    AllocationQuote quote;auto result=purchase_quote(current,quote);if(!result)return result;
    if(quote.cost>current.souls)return Result::failure(Error::InsufficientSouls,"Herald draft exceeds the current soul balance");
    const auto final_level=shared_level(ledger_)+quote.new_levels;
    std::uint64_t next_price=0;
    if(final_level<838) {result=adapter_.level_cost(final_level,next_price);if(!result)return result;}
    if(next_price>0x7fffffff || current.souls>999999999)return fail("Native Herald price or soul balance exceeds UI limits");
    std::int32_t spent=0;for(auto value:quote.allocation)spent+=value;
    const auto budget=pool_+quote.new_levels;
    nativeui::HeraldPointLedger points;
    if(!nativeui::herald_point_ledger(final_level,budget,spent,points))
        return fail("Native Herald purchase point ledger exceeds its supported range");
    auto* model=reinterpret_cast<std::uint8_t*>(group_+ModelOffset);
    // This is the owned UI buffer, never PlayerParam. Keep its pricing and
    // validation SL on the shared scale. The header caption independently
    // previews the allocation delta, including free points and subtraction.
    set<std::uint32_t>(model,0xc8,final_level);
    set<std::int16_t>(model,0xe6,points.remaining);
    set<std::uint32_t>(model,0xe8,points.budget);
    set<std::int32_t>(model,0xec,points.base_level);
    set<std::uint32_t>(model,0xf0,final_level);
    set<std::uint32_t>(model,0xf4,static_cast<std::uint32_t>(current.souls));
    set<std::uint32_t>(model,0xf8,static_cast<std::uint32_t>(current.souls-quote.cost));
    set<std::uint32_t>(model,0xfc,static_cast<std::uint32_t>(next_price));
    displayed_quote_=quote;price_displayed_=true;
    return Result::success();
}

Result NativeHeraldDraft::render_balances(const GameSnapshot& current) {
    AllocationQuote quote;auto result=confirmed_quote(current,quote);if(!result)return result;
    if(quote.cost>current.souls)return Result::failure(Error::InsufficientSouls,"Herald draft exceeds the current soul balance");
    if(!captions_bound_) {
        result=captions_.bind(base_,GetCurrentThreadId());if(!result)return result;
        captions_bound_=true;
    }
    const auto resource=value<std::uintptr_t>(group_+0xc8);
    if(!resource || value<std::uintptr_t>(resource)!=base_+0x10b9c08 ||
       value<std::uintptr_t>(resource+0x10)!=resource)
        return fail("Native Herald caption resource no longer belongs to this screen");
    const auto scene=value<std::uintptr_t>(resource+0x28);
    std::int32_t spent=0;for(auto value:quote.allocation)spent+=value;
    const auto remaining=static_cast<std::int32_t>(pool_+quote.new_levels)-spent;
    if(remaining<0)return fail("Native Herald remaining point balance is invalid");
    // Use the native serif capital-I glyph as an ornamental divider. Both
    // Russian FE font atlases align its bottom with the figures; the plain
    // pipe descends another 4/5 atlas pixels and looks detached from the row.
    const auto balance=std::to_wstring(remaining)+L" I "+std::to_wstring(current.souls-quote.cost);
    std::uint64_t next_price=0;
    const auto final_level=shared_level(ledger_)+quote.new_levels;
    if(final_level<838) {result=adapter_.level_cost(final_level,next_price);if(!result)return result;}
    const auto price=std::to_wstring(next_price);
    // CD3D1 normally replaces the souls field with E6 and blanks the price.
    // Both values must remain visible before the first stat input and after
    // every native redraw. Resolve the exact live FE resource, never a cached
    // address, and update its three existing colour variants.
    const auto set_caption=[&](std::initializer_list<std::uint32_t> path,const std::wstring& caption) -> Result {
        std::uintptr_t container=0;
        auto status=captions_.find(scene,path,container);if(!status)return status;
        const auto text=value<std::uintptr_t>(container+0x38);
        if(value<std::uintptr_t>(container)!=base_+0x11ddfa8 || !text ||
           value<std::uintptr_t>(text)!=base_+0x11de698 || value<std::uintptr_t>(text+0x28))
            return fail("Native Herald caption is not its single owned text child");
        // Avoid invalidating the FE text layout each frame when the original
        // controller did not redraw this field.
        std::array<wchar_t,64> displayed{};
        const auto pointer=value<std::uintptr_t>(text+0x50);
        if(caption.size()<displayed.size() && read(pointer,displayed.data(),(caption.size()+1)*sizeof(wchar_t)) &&
           std::equal(caption.begin(),caption.end(),displayed.begin()) && !displayed[caption.size()])return Result::success();
        return captions_.set_text(text,caption);
    };
    for(std::uint32_t row=0;row<2;++row)for(std::uint32_t variant=0;variant<3;++variant) {
        result=set_caption({0x5f5c3e0,0x5f5c420+row,0x5f5c420+variant},row ? price : balance);
        if(!result)return result;
    }
    const auto current_value=nativeui::allocation_level(preset_base_level(ledger_,preset_),ledger_.presets[preset_].allocated);
    const auto preview_value=nativeui::allocation_level(preset_base_level(ledger_,preset_),quote.allocation);
    const auto current_level=std::to_wstring(current_value);
    const auto preview_level=std::to_wstring(preview_value);
    // These are the existing native header fields, verified in the loaded FE
    // resource. Do not change C8/F0 for a cosmetic preview: free allocation and
    // redistribution must neither purchase a level nor change native pricing.
    for(std::uint32_t side=0;side<2;++side)for(std::uint32_t variant=0;variant<3;++variant) {
        result=set_caption({0x5f5c3e0,0x5f5c3e0,side ? 0x5f5c4eau : 0x5f5c4e5u,0x5f5c420+variant},
            side ? preview_level : current_level);
        if(!result)return result;
    }
    return render_level_colour(scene,current_value,preview_value);
}

Result NativeHeraldDraft::render_level_colour(std::uintptr_t scene,std::int64_t current,std::int64_t preview) {
    if(!adapter_.on_engine_thread() || !active())
        return fail("Native Herald level colour requires the owned screen on the game thread");
    constexpr std::uintptr_t ContainerVtable=0x11ddfa8;
    if(!matches(base_+FrameAnimationStart,FrameStartPrefix) ||
       !matches(base_+FrameAnimationEnd,FrameEndPrefix) ||
       !matches(base_+FramePlayAnimation,FramePlayPrefix) ||
       value<std::uintptr_t>(base_+ContainerVtable+0x58)!=base_+FrameAnimationStart ||
       value<std::uintptr_t>(base_+ContainerVtable+0x60)!=base_+FrameAnimationEnd ||
       value<std::uintptr_t>(base_+ContainerVtable+0xc0)!=base_+FramePlayAnimation)
        return Result::failure(Error::VersionMismatch,"Native Herald level animation profile differs");
    std::uintptr_t container=0;
    auto result=captions_.find(scene,{0x5f5c3e0,0x5f5c3e0,0x5f5c4ea},container);
    if(!result)return result;
    const auto frame=value<std::uintptr_t>(container+0x38);
    if(value<std::uintptr_t>(container)!=base_+ContainerVtable || !frame ||
       value<std::uintptr_t>(frame)!=base_+0x11de318 || value<std::uintptr_t>(frame+0x28))
        return fail("Native Herald level header is not its single owned animation frame");
    const auto table=value<std::uintptr_t>(value<std::uintptr_t>(frame+0x48)+0x18);
    const auto count=value<std::uint16_t>(table+8);
    const auto entries=value<std::uintptr_t>(table);
    if(!table || !entries || !count || count>128)
        return fail("Native Herald level colour animation table is unavailable");
    bool neutral=false,lower=false,higher=false;
    for(std::size_t index=0;index<count;++index) {
        const auto id=value<std::uint32_t>(entries+index*16);
        neutral=neutral || id==0x67;lower=lower || id==0x98;higher=higher || id==0x99;
    }
    if(!neutral || !lower || !higher)return fail("Native Herald level colour animations are incomplete");
    const auto animation=nativeui::level_colour_animation(current,preview);
    using Bound=float(*)(void*,std::uint32_t);
    auto* object=reinterpret_cast<void*>(container);
    const auto start=reinterpret_cast<Bound>(base_+FrameAnimationStart)(object,animation);
    const auto end=reinterpret_cast<Bound>(base_+FrameAnimationEnd)(object,animation);
    // FeFrameAnimation virtual+48 (B6A400) reads its current timeline at +40.
    // Original CCFF0 can overwrite the colour during any stat redraw, even
    // when the caption itself is unchanged. Correct it after that redraw.
    const auto time=value<float>(frame+0x40);
    if(!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(time) ||
       start<0 || end<start || end>100000)return fail("Native Herald level colour bounds are invalid");
    if(time<start || time>end) {
        using Play=void(*)(void*,std::uint32_t,std::uint8_t,float);
        reinterpret_cast<Play>(base_+FramePlayAnimation)(object,animation,0,end-start);
    }
    return Result::success();
}

Result NativeHeraldDraft::prepare_mouse_regions() {
    if(!adapter_.on_engine_thread() || !active())
        return fail("Native Herald mouse regions require the owned screen on the game thread");
    if(mouse_regions_ready_)return Result::success();
    if(!captions_bound_) {
        auto result=captions_.bind(base_,GetCurrentThreadId());if(!result)return result;
        captions_bound_=true;
    }
    constexpr std::uintptr_t ContainerVtable=0x11ddfa8;
    if(!matches(base_+FrameAnimationStart,FrameStartPrefix) ||
       !matches(base_+FrameAnimationEnd,FrameEndPrefix) ||
       !matches(base_+FramePlayAnimation,FramePlayPrefix) ||
       !matches(base_+FrameSetHidden,FrameHiddenPrefix) ||
       value<std::uintptr_t>(base_+ContainerVtable+0x58)!=base_+FrameAnimationStart ||
       value<std::uintptr_t>(base_+ContainerVtable+0x60)!=base_+FrameAnimationEnd ||
       value<std::uintptr_t>(base_+ContainerVtable+0xc0)!=base_+FramePlayAnimation ||
       value<std::uintptr_t>(base_+ContainerVtable+0xc8)!=base_+FrameSetHidden)
        return Result::failure(Error::VersionMismatch,"Native Herald frame animation profile differs");
    const auto resource=value<std::uintptr_t>(group_+0xc8);
    if(!resource || value<std::uintptr_t>(resource)!=base_+0x10b9c08 ||
       value<std::uintptr_t>(resource+0x10)!=resource)
        return fail("Native Herald mouse resource no longer belongs to this screen");
    const auto scene=value<std::uintptr_t>(resource+0x28);
    // A never-selected marker starts at frame100 with hidden descendants
    // and unprepared transforms. Merely un-hiding it during CA670 cannot
    // build that geometry. Initialize its native deselection animation
    // (10AF10 uses 0x6B), at the END of the fade, before its first render.
    // The renderer can then prepare all row rectangles without a flash of
    // selection bars. CA670/CD470 keep their complete ordinary mouse path.
    std::array<std::uintptr_t,StatCount> regions{};
    std::array<std::uint8_t,StatCount> hidden{};
    std::array<float,StatCount> offsets{};
    const auto selected=value<std::uint32_t>(group_+0x28);
    using AnimationBound=float(*)(void*,std::uint32_t);
    constexpr std::uint32_t IdleAnimation=0x6b;
    for(std::size_t row=0;row<StatCount;++row) {
        auto result=captions_.find(scene,{0x5f5c3e0,0x5f5c1c1+static_cast<std::uint32_t>(row)},regions[row]);
        if(!result)return result;
        if(value<std::uintptr_t>(regions[row])!=base_+ContainerVtable ||
           !read(regions[row]+0x44,&hidden[row],1) || hidden[row]>1)
            return fail("Native Herald mouse marker is unavailable");
        const auto frame=value<std::uintptr_t>(regions[row]+0x38);
        if(!frame || value<std::uintptr_t>(frame)!=base_+0x11de318 ||
           value<std::uintptr_t>(frame+0x28))
            return fail("Native Herald mouse marker is not its single animation frame");
        const auto data=value<std::uintptr_t>(frame+0x48);
        const auto table=value<std::uintptr_t>(data+0x18);
        const auto count=value<std::uint16_t>(table+8);
        const auto entries=value<std::uintptr_t>(table);
        if(!table || !entries || !count || count>128)
            return fail("Native Herald mouse animation table is unavailable");
        bool found=false;
        for(std::size_t index=0;index<count;++index)
            found=found || value<std::uint32_t>(entries+index*16)==IdleAnimation;
        if(!found)return fail("Native Herald mouse marker has no native idle animation");
        auto* object=reinterpret_cast<void*>(regions[row]);
        const auto start=reinterpret_cast<AnimationBound>(base_+FrameAnimationStart)(object,IdleAnimation);
        const auto end=reinterpret_cast<AnimationBound>(base_+FrameAnimationEnd)(object,IdleAnimation);
        if(!std::isfinite(start) || !std::isfinite(end) || start<0 || end<start || end>100000)
            return fail("Native Herald mouse idle animation has invalid bounds");
        offsets[row]=end-start;
    }
    // Validate every marker before changing any; keep the selected row's
    // existing animation and all already-initialized rows intact.
    using Play=void(*)(void*,std::uint32_t,std::uint8_t,float);
    using SetHidden=void(*)(void*,std::uint8_t);
    for(std::size_t row=0;row<StatCount;++row) {
        if(hidden[row] && row!=selected) {
            auto* object=reinterpret_cast<void*>(regions[row]);
            reinterpret_cast<Play>(base_+FramePlayAnimation)(object,IdleAnimation,0,offsets[row]);
            reinterpret_cast<SetHidden>(base_+FrameSetHidden)(object,0);
        }
    }
    mouse_regions_ready_=true;
    return Result::success();
}

Result NativeHeraldDraft::confirmed_quote(const GameSnapshot& current,AllocationQuote& quote) const {
    auto result=purchase_quote(current,quote);if(!result)return result;
    if(!price_displayed_ || quote.character_id!=displayed_quote_.character_id ||
       quote.revision!=displayed_quote_.revision || quote.preset!=displayed_quote_.preset ||
       quote.allocation!=displayed_quote_.allocation || quote.new_levels!=displayed_quote_.new_levels ||
       quote.cost!=displayed_quote_.cost)
        return Result::failure(Error::StaleQuote,"Native Herald allocation or displayed price changed");
    return Result::success();
}

Result NativeHeraldDraft::quote_increase(std::int32_t native_stat,const GameSnapshot& current,AllocationQuote& next) const {
    AllocationQuote previous;auto result=purchase_quote(current,previous);if(!result)return result;
    std::size_t stat=StatCount;
    for(std::size_t i=0;i<StatCount;++i)if(static_cast<std::int32_t>(StatOffsets[i]/2)==native_stat)stat=i;
    if(stat==StatCount)return fail("Native Herald selected an unsupported attribute");
    ++previous.allocation[stat];
    result=quote_shared_allocation(adapter_,ledger_,preset_,previous.allocation,next);if(!result)return result;
    if(next.cost>current.souls)return Result::failure(Error::InsufficientSouls,"Not enough souls for the next shared level");
    return Result::success();
}

Result NativeHeraldDraft::prepare_increase(std::int32_t native_stat,const GameSnapshot& current) {
    AllocationQuote next;auto result=quote_increase(native_stat,current,next);if(!result)return result;
    // Original C9E80 in group mode1 changes only the UI stat via1FBA30 and
    // skips vanilla purchase1FB970. One temporary UI point permits that
    // controller to consume a paid point; refresh recomputes the full quote.
    const auto model=group_+ModelOffset;
    if(value<std::int16_t>(model+0xe6)<=0) {
        const std::int16_t point=1;std::memcpy(reinterpret_cast<void*>(model+0xe6),&point,2);
    }
    return Result::success();
}

Result NativeHeraldDraft::allocation(const State& state,const GameSnapshot& current,Stats& result) const {
    if(purchases_) {
        if(state.character_id!=ledger_.character_id || state.revision!=ledger_.revision || state.active_index!=preset_)
            return fail("Native Herald allocation quote is stale");
        AllocationQuote quote;auto status=purchase_quote(current,quote);if(status)result=quote.allocation;return status;
    }
    if(!active())return fail("Native Herald draft screen has closed");
    if(character_id_!=current.character_id || state.character_id!=character_id_ ||
       state.purchased_points+state.presets[preset_].initial_points!=pool_ || shared_level(state)!=current.soul_level ||
       (active_only_ && state.active_index!=preset_))
        return Result::failure(Error::WrongCharacter,"Native Herald draft belongs to an outdated character state");
    std::array<std::uint8_t,ModelSize> data{};
    if(!read(group_+ModelOffset,data.data(),data.size()))return fail("Cannot read native Herald draft");
    std::int32_t spent=0;
    for(std::size_t i=0;i<StatCount;++i) {
        const auto attr=value<std::uint16_t>(reinterpret_cast<std::uintptr_t>(data.data())+StatOffsets[i]);
        result[i]=static_cast<std::int32_t>(attr)-preset_base_stats(state,preset_)[i];
        const auto ledger=value<std::int16_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xCC+StatOffsets[i]);
        if(result[i]<0 || attr>StatCap || ledger!=result[i])return fail("Native Herald attribute and point ledger disagree");
        spent+=result[i];
    }
    const auto remaining=value<std::int16_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xE6);
    nativeui::HeraldPointLedger points;
    if(!nativeui::herald_point_ledger(shared_level(state),pool_,spent,points))
        return fail("Native Herald draft point ledger exceeds its supported range");
    if(spent>static_cast<std::int32_t>(pool_) || remaining!=static_cast<std::int32_t>(pool_)-spent ||
       value<std::int16_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xE2)!=spent ||
       value<std::uint8_t>(reinterpret_cast<std::uintptr_t>(data.data())+0x100)!=1 ||
       value<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xE8)!=pool_ ||
       value<std::int32_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xEC)!=points.base_level ||
       value<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xF0)!=shared_level(state) ||
       value<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xF4)!=0 ||
       value<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xF8)!=0 ||
       value<std::uint32_t>(reinterpret_cast<std::uintptr_t>(data.data())+0xFC)!=0)
        return fail("Native Herald draft point pool or cost is inconsistent");
    return Result::success();
}

} // namespace ds2build::native
