#include "native_adapter.hpp"
#include "item_labels.hpp"
#include "native_save_state.hpp"
#include "native_menu_state.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <sstream>
#include <iomanip>
#include <cmath>

namespace ds2build::native {
namespace {
bool copy(std::uintptr_t address, void* out, std::size_t size) {
    if (!address || !out) return false;
    SIZE_T read = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(address),
                             out, size, &read) && read == size;
}
template<class T> T value(std::uintptr_t address) {
    T out{}; copy(address, &out, sizeof(out)); return out;
}
std::uintptr_t chain(std::uintptr_t address,
                     std::initializer_list<std::size_t> offsets) {
    for (auto off : offsets) {
        if (!address) return 0;
        address = value<std::uintptr_t>(address + off);
    }
    return address;
}
constexpr std::array<std::size_t, StatCount> StatOffsets{8,10,12,14,16,18,24,20,22};
Result failure(const char* message) {
    return Result::failure(Error::AdapterFailure, message);
}
std::uintptr_t param_row(std::uintptr_t table, std::uint32_t id, const char* name) {
    char actual[25]{};
    if (!copy(table + 0xc, actual, 24) || std::strcmp(actual, name)) return 0;
    const auto count = value<std::uint16_t>(table + 0xa);
    const bool wide = value<std::uint8_t>(table + 0x2d) >= 1;
    const std::size_t stride = wide ? 0x18 : 8;
    const auto descriptors_end = 0x40 + std::size_t(count) * stride;
    auto length = value<std::uint32_t>(table);
    if (!count || descriptors_end > 0x800000 || length < descriptors_end || length > 0x2000000) return 0;
    std::size_t first=0,last=count;
    // Native generic-row resolver 0x3E8F0 binary-searches this sorted table.
    while(first<last) {
        const auto middle=first+(last-first)/2;
        const auto off=0x40+middle*stride;
        const auto row_id=value<std::uint32_t>(table+off);
        if(row_id<id){first=middle+1;continue;}
        if(row_id>id){last=middle;continue;}
        const auto row=wide?value<std::uint64_t>(table+off+8):value<std::uint32_t>(table+off+4);
        if(row<descriptors_end || row>length || length-row<0x20)return 0;
        return table+row;
    }
    return 0;
}
Kind equipment_kind(std::uint8_t category) {
    switch(category) {
        case 0: case 1: return Kind::Weapon;
        case 2: return Kind::Head;
        case 3: return Kind::Body;
        case 4: return Kind::Arms;
        case 5: return Kind::Legs;
        case 6: return Kind::Ammo;
        // Native inventory category6 is ammunition; rings are category7.
        // Verified against the live Gower ring and Dark Arrow records.
        case 7: return Kind::Ring;
        case 8: return Kind::Consumable;
        default: return Kind::Other;
    }
}
Kind kind(std::uintptr_t entry) {
    std::uint8_t category=0xff;
    return copy(entry+0x1e,&category,sizeof category) ? equipment_kind(category) : Kind::Other;
}
bool fits(Kind kind, std::size_t slot) {
    if(slot < 6) return kind == Kind::Weapon;
    if(slot == 6) return kind == Kind::Head;
    if(slot == 7) return kind == Kind::Body;
    if(slot == 8) return kind == Kind::Arms;
    if(slot == 9) return kind == Kind::Legs;
    if(slot < GearSlotCount) return kind == Kind::Ring;
    if(slot < GearSlotCount + AmmoSlotCount) return kind == Kind::Ammo;
    return slot < EquipmentCount && kind == Kind::Consumable;
}
std::string item_name(std::uint32_t id) {
    auto begin=std::begin(ItemLabels),end=std::end(ItemLabels);
    auto it=std::lower_bound(begin,end,id,[](const ItemLabel& row,std::uint32_t key){return row.id<key;});
    if(it!=end && it->id==id) return it->name;
    // Reinforcement is encoded in the native item ID. Only use this fallback
    // when it maps to a real known base item; the saved identity retains full ID.
    auto base=id-id%100;
    it=std::lower_bound(begin,end,base,[](const ItemLabel& row,std::uint32_t key){return row.id<key;});
    if(it!=end && it->id==base) return std::string(it->name)+" +"+std::to_string(id%100);
    return "Item #"+std::to_string(id);
}
} // namespace

NativeAdapter::NativeAdapter(std::uintptr_t base,SwapMode mode):base_(base),mode_(mode) {}
Result NativeAdapter::verify_profile() {
    profile_verified_=false;
    auto nt=base_+value<std::uint32_t>(base_+0x3c);
    if(value<std::uint16_t>(base_)!=0x5a4d || value<std::uint32_t>(nt)!=0x4550 ||
       value<std::uint16_t>(nt+4)!=0x8664 || value<std::uint32_t>(nt+8)!=1663233821u ||
       value<std::uint32_t>(nt+24+56)!=30892032u)
        return Result::failure(Error::VersionMismatch,"Unsupported SotFS executable profile");
    constexpr std::uint8_t equip[]{0x48,0x89,0x5c,0x24,0x20,0x44,0x89,0x44,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x57};
    std::uint8_t actual[sizeof(equip)]{};
    if(!copy(base_+Profile::Equip,actual,sizeof(actual)) || std::memcmp(equip,actual,sizeof(actual)))
        return Result::failure(Error::VersionMismatch,"Native equipment function differs from the verified executable");
    constexpr std::uint8_t unequip[]{0x40,0x53,0x55,0x48,0x83,0xec,0x28,0x48,0x89,0x74,0x24,0x40};
    std::uint8_t actual_remove[sizeof unequip]{};
    if(!copy(base_+Profile::Unequip,actual_remove,sizeof actual_remove) || std::memcmp(unequip,actual_remove,sizeof unequip))
        return Result::failure(Error::VersionMismatch,"Native unequip function differs from the verified executable");
    constexpr std::uint8_t capacity[]{0x40,0x53,0x55,0x56,0x57,0x41,0x56,0x48,0x83,0xec,0x20};
    std::uint8_t actual_capacity[sizeof capacity]{};
    if(!copy(base_+Profile::RefreshSpellCapacity,actual_capacity,sizeof actual_capacity) ||
       std::memcmp(capacity,actual_capacity,sizeof capacity))
        return Result::failure(Error::VersionMismatch,"Native spell capacity function differs from the verified executable");
    // Verify the production ordinary-menu predicate whose fields we observe.
    constexpr std::uint8_t menu_guard[]{0x48,0x8b,0x51,0x18,0x33,0xc0,0x38,0x82,0xd6,0x6f,0x00,0x00,0x0f,0x95,0xc0,0xc3};
    std::uint8_t actual_menu[sizeof menu_guard]{};
    if(!copy(base_+Profile::IngameMenuState,actual_menu,sizeof actual_menu) || std::memcmp(menu_guard,actual_menu,sizeof menu_guard))
        return Result::failure(Error::VersionMismatch,"Native ordinary-menu guard differs from the verified executable");
    if(value<std::uintptr_t>(base_+Profile::BonfireVtable)!=base_+0xd17e0 ||
       value<std::uintptr_t>(base_+Profile::LevelUpVtable)!=base_+0xc81b0)
        return Result::failure(Error::VersionMismatch,"Native GUI vtable differs from the verified executable");
    // 154510 translates FE slots before the inventory virtual getter. In
    // particular FE10/11 are invalid; arrows/bolts occupy FE12..15.
    for(std::size_t i=0;i<EquipmentCount;++i)
        if(value<std::int32_t>(base_+0x10c0b90+Profile::FeSlotMap[i]*4)!=
           static_cast<std::int32_t>(Profile::SlotMap[i]))
            return Result::failure(Error::VersionMismatch,"Native equipment slot translation differs");
    profile_verified_=true; return Result::success();
}
Capabilities NativeAdapter::capabilities() const {
    Capabilities c;c.exact_profile=profile_verified_;c.inventory=profile_verified_ && equipment_inventory();
    c.equipment=c.inventory;c.menu_context=bonfire_menu_active() || level_up_menu_active();
    c.statistics=profile_verified_ && statistics_calculation_verified_ && statistics_transactions_enabled_;
    c.reason=c.statistics ? "Native statistics transactions enabled" : "Native statistics transactions remain disabled during UI verification";
    return c;
}
std::uintptr_t NativeAdapter::player() const { return chain(base_+Profile::GameManager,{0,0xd0}); }
std::uintptr_t NativeAdapter::equipment_inventory() const {
    return chain(base_+Profile::GameManager,{0,0xa8,0x10,0x10,0x10});
}
ItemIdentity NativeAdapter::identity(std::uintptr_t entry) const {
    if(!entry) return {};
    auto id=value<std::uint32_t>(entry+0x14);
    auto index=value<std::uint16_t>(entry+0x1c);
    if(!id || id>100000000 || index>=3840 || kind(entry)==Kind::Other) return {};
    ItemIdentity item;item.instance_id=std::uint64_t(index)+1;item.item_id=id;
    return item;
}
std::uintptr_t NativeAdapter::find_item(const ItemIdentity& item) const {
    if(item.empty() || item.instance_id==0 || item.instance_id>3840) return 0;
    auto inv=equipment_inventory();if(!inv) return 0;
    auto entry=inv+0x28+(item.instance_id-1)*0x28;
    return identity(entry)==item?entry:0;
}
ItemIdentity NativeAdapter::spell_identity(std::uintptr_t entry) const {
    if(!entry || value<std::uint8_t>(entry+0x1e)!=9 || value<std::uint8_t>(entry+0x10)!=0)return {};
    const auto index=value<std::uint16_t>(entry+0x1c);
    const auto id=value<std::uint32_t>(entry+0x14);
    const auto inv=equipment_inventory();
    if(!inv || index>=3840 || entry!=inv+0x28+index*0x28 || !id || id>100000000)return {};
    return {std::uint64_t(index)+1,id,0,0};
}
std::uintptr_t NativeAdapter::find_spell(const ItemIdentity& spell) const {
    if(spell.empty() || !spell.instance_id || spell.instance_id>3840 || spell.upgrade || spell.infusion)return 0;
    const auto inv=equipment_inventory();if(!inv)return 0;
    const auto entry=inv+0x28+(spell.instance_id-1)*0x28;
    return spell_identity(entry)==spell?entry:0;
}
bool NativeAdapter::has_spell(const ItemIdentity& spell) const {
    if(spell.empty())return true;
    const auto entry=find_spell(spell);
    const auto cost=value<std::uint8_t>(entry+0x21);
    return entry && cost>0 && cost<=SpellSlotCount;
}
Result NativeAdapter::read(GameSnapshot& snapshot, ds2build::Context& context) const {
    if(!profile_verified_) return Result::failure(Error::VersionMismatch,"Native adapter profile is not verified");
    auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    auto p=player();auto param=value<std::uintptr_t>(p+0x490);
    auto misc=chain(gm,{0xa8,0xc0});auto inv=equipment_inventory();
    if(!p || !param || !misc || !inv) return Result::failure(Error::NotInitialized,"Character is not loaded");
    GameSnapshot next;
    auto slot=value<std::uint32_t>(misc+0x18a8);auto cid=value<std::uint32_t>(misc+0x64);
    if(slot>15 || cid<1 || cid>10) return failure("Invalid native character identity");
    // The game exposes an inventory instance index and save-slot index. There
    // is no verified immutable character UUID yet. A rename produces a new key
    // and cannot silently load another character's allocation.
    std::array<std::uint8_t,64> name{};copy(chain(gm,{0xa8})+0x114,name.data(),name.size());
    std::uint64_t hash=14695981039346656037ull;
    for(auto x:name){hash^=x;hash*=1099511628211ull;}
    std::ostringstream key;key<<"slot-"<<slot<<"-class-"<<unsigned(cid)<<"-"<<std::hex<<hash;
    next.character_id=key.str();next.souls=value<std::uint32_t>(param+0xec);
    next.soul_level=value<std::uint32_t>(param+0xd0);
    if(next.soul_level>838 || next.souls>999999999) return failure("Native soul-level or souls are outside valid limits");
    for(std::size_t i=0;i<StatCount;++i){next.stats[i]=value<std::uint16_t>(param+StatOffsets[i]);if(next.stats[i]<1 || next.stats[i]>99)return failure("Invalid native base attribute");}
    for(std::size_t i=0;i<EquipmentCount;++i) next.equipment[i]=identity(value<std::uintptr_t>(inv+0x25830+Profile::SlotMap[i]*8));
    if(mode_==SwapMode::SharedLevels) {
        bool empty_seen=false;
        const auto bindings=value<std::uintptr_t>(inv+0x25998);
        if(!bindings)return failure("Native saved spell bindings are unavailable");
        for(std::size_t i=0;i<SpellSlotCount;++i) {
            const auto entry=value<std::uintptr_t>(inv+0x25910+i*8);
            const auto saved=value<std::uint16_t>(bindings+(28+i)*2);
            if(!entry) {
                empty_seen=true;
                if(saved!=0xffff)return failure("Native empty spell slot differs from its saved binding");
                continue;
            }
            next.spells[i]=spell_identity(entry);
            if(empty_seen || next.spells[i].empty() || !has_spell(next.spells[i]) ||
               saved!=next.spells[i].instance_id-1)
                return failure("Native spell identity or saved binding is unverified");
        }
    }
    ds2build::Context ctx;ctx.at_bonfire=bonfire_menu_active();
    const auto level_group=level_up_group();
    const auto level_mode=value<std::uint8_t>(level_group+0x1db0);
    ctx.at_herald=level_group && (level_mode==0 ||
        (level_mode==1 && level_group==claimed_herald_group_ &&
         level_up_operator()==claimed_herald_operator_ &&
         value<std::uintptr_t>(level_group+0x48)==claimed_herald_scene_ &&
         next.character_id==claimed_herald_character_));
    ctx.alive=value<std::int32_t>(p+0x168)>0;
    // Thread ownership is an apply-time condition, not a property of the
    // character snapshot read by the rendering/diagnostic worker.
    ctx.can_switch=ctx.alive && equipment_switch_context();
    snapshot=std::move(next);context=ctx;return Result::success();
}
Result NativeAdapter::class_base(ClassBase& out) const {
    auto gm=value<std::uintptr_t>(base_+Profile::GameManager);auto misc=chain(gm,{0xa8,0xc0});
    if(!profile_verified_ || !misc) return failure("Character class is unavailable");
    auto id=value<std::uint32_t>(misc+0x64);auto table=chain(gm,{0x18,0x730,0xd8});
    if(id!=1 && id!=2 && id!=4 && id!=6 && id!=7 && id!=8 && id!=9 && id!=10)
        return failure("Unsupported native starting-class ID");
    auto row=param_row(table,(std::uint32_t(id)+1)*10,"PLAYER_STATUS_PARAM");
    if(!row) return failure("Starting-class parameter row was not found");
    ClassBase next;next.level=value<std::uint16_t>(row+4);
    constexpr std::array<std::size_t,StatCount> off{0x6,0xc,0x10,0xe,0x12,0x14,0x1a,0x16,0x18};
    for(std::size_t i=0;i<StatCount;++i){next.stats[i]=value<std::uint16_t>(row+off[i]);if(next.stats[i]<1 || next.stats[i]>99)return failure("Invalid native starting-class attribute");}
    if(next.level<1 || next.level>838) return failure("Invalid native starting-class level");
    out=next;return Result::success();
}
Result NativeAdapter::level_cost(std::uint32_t level,std::uint64_t& cost) const {
    auto gm=value<std::uintptr_t>(base_+Profile::GameManager);auto table=chain(gm,{0x18,0x580,0xd8});
    auto row=param_row(table,level,"CHR_LEVEL_UP_SOULS_PARAM");
    if(!profile_verified_ || !row || value<std::uint32_t>(row)!=level)
        return Result::failure(Error::CostUnavailable,"Native level-up cost is unavailable");
    auto amount=value<std::uint32_t>(row+8);
    if(amount==0 || amount>999999999) return Result::failure(Error::CostUnavailable,"Invalid native level-up cost");
    cost=amount;return Result::success();
}
std::vector<InventoryItem> NativeAdapter::inventory() const {
    std::vector<InventoryItem> out;auto inv=equipment_inventory();
    if(!profile_verified_ || !inv) return out;
    std::vector<std::uint8_t> records(3840*0x28);
    if(!copy(inv+0x28,records.data(),records.size()))return out;
    for(std::size_t i=0;i<3840;++i){const auto* record=records.data()+i*0x28;
        std::uint32_t id=0;std::uint16_t index=0;
        std::memcpy(&id,record+0x14,sizeof(id));std::memcpy(&index,record+0x1c,sizeof(index));
        const auto category=equipment_kind(record[0x1e]);
        if(!id || id>100000000 || index!=i || category==Kind::Other)continue;
        ItemIdentity item;item.instance_id=std::uint64_t(index)+1;item.item_id=id;
        out.push_back({item,category,item_name(id)});
    }
    return out;
}
bool NativeAdapter::has_item(const ItemIdentity& item,std::size_t slot) const {
    if(item.empty()) return slot<EquipmentCount;
    auto entry=find_item(item);
    if(!profile_verified_ || !entry || !fits(kind(entry),slot) || value<std::uint8_t>(entry+0x10)==2)return false;
    // A depleted stack retains an inventory record; it cannot supply a build.
    const auto type=kind(entry);
    return (type!=Kind::Ammo && type!=Kind::Consumable) || value<std::uint16_t>(entry+0x20)>0;
}
void NativeAdapter::observe_bonfire(std::uintptr_t group){bonfire_group_=group;}
void NativeAdapter::observe_level_up(std::uintptr_t group){level_up_group_=group;}
void NativeAdapter::forget_group(std::uintptr_t group){if(bonfire_group_==group)bonfire_group_=0;if(level_up_group_==group)level_up_group_=0;clear_herald_draft(group);}
void NativeAdapter::observe_engine_thread(){engine_thread_id_=GetCurrentThreadId();}
bool NativeAdapter::on_engine_thread()const{return engine_thread_id_ && engine_thread_id_==GetCurrentThreadId();}
std::uintptr_t NativeAdapter::bonfire_operator() const {
    if(!profile_verified_)return 0;
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto menu=chain(gm,{0x70,0x50});
    if(!menu || value<std::uintptr_t>(menu)!=base_+0x10c39e8 ||
       value<std::uint32_t>(menu+0x54)!=10)return 0;
    const auto outer=chain(gm,{0x22e0,0xe0});
    if(!outer || value<std::uintptr_t>(outer)!=base_+0x10babc8)return 0;
    const auto child=value<std::uintptr_t>(outer+0x58);
    return child && value<std::uintptr_t>(child)==base_+0x10bac28?child:0;
}
bool NativeAdapter::bonfire_menu_active() const {
    if(!profile_verified_)return false;
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto menu=chain(gm,{0x70,0x50});
    if(!menu || value<std::uintptr_t>(menu)!=base_+0x10c39e8 ||
       value<std::uint32_t>(menu+0x54)!=10)return false;
    const auto outer=chain(gm,{0x22e0,0xe0});
    if(!outer || value<std::uintptr_t>(outer)!=base_+0x10babc8)return false;
    // Production 500750 -> D5D40. The state1 interval is the native
    // resource-loading/opening phase; state2 owns the active child operator.
    const auto state=value<std::uint32_t>(outer+0x60);
    if(state==1)return true;
    const auto child=value<std::uintptr_t>(outer+0x58);
    if(!child || value<std::uintptr_t>(child)!=base_+0x10bac28)return false;
    // D5EE0 is true for an active FeJob, or the child FexMenuWindow flag.
    if(value<std::uintptr_t>(child+0x38))return true;
    const auto window=value<std::uintptr_t>(child+0x3038);
    return window && value<std::uint8_t>(window+0x56)!=0;
}
std::uintptr_t NativeAdapter::level_up_operator() const {
    if(!profile_verified_)return 0;
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto menu=chain(gm,{0x70,0x50});
    if(!menu || value<std::uintptr_t>(menu)!=base_+0x10c39e8 ||
       value<std::uint32_t>(menu+0x54)!=13)return 0;
    // Production 500900 -> C4410 -> C4BF0. No cached group or resource
    // allocation count is used to infer that this native screen is active.
    const auto scene=chain(gm,{0x22e0,0x110});
    const auto child=value<std::uintptr_t>(scene+0x10);
    if(!scene || value<std::uintptr_t>(scene)!=base_+0x10b99b8 ||
       !child || value<std::uintptr_t>(child)!=base_+0x10b9908)return 0;
    return value<std::uintptr_t>(child+0x38)?child:0;
}
bool NativeAdapter::level_up_menu_active() const {
    return level_up_operator()!=0;
}
std::int32_t NativeAdapter::action_state() const {
    const auto actor=profile_verified_ ? player() : 0;
    std::uintptr_t behavior=0;std::int32_t state=-1;
    if(!actor || !copy(actor+0xb8,&behavior,sizeof behavior) || !behavior ||
       !copy(behavior+8,&state,sizeof state))return -1;
    return state;
}
bool NativeAdapter::equipment_switch_context() const {
    if(!profile_verified_)return false;
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto menu=chain(gm,{0x70,0x50});
    const auto frontend=value<std::uintptr_t>(gm+0x22e0);
    NativeMenuState state;
    if(!gm || !menu || !frontend || value<std::uintptr_t>(menu)!=base_+0x10c39e8 ||
       !copy(menu+0x54,&state.event_type,sizeof state.event_type))return false;
    if(state.event_type!=0)return false;
    std::uintptr_t op=0;
    if(!copy(frontend+0xf8,&op,sizeof op))return false;
    if(op) {
        if(value<std::uintptr_t>(op)!=base_+0x10b3df8)return false;
        std::uintptr_t pending=0,scene=0;
        std::array<std::uint8_t,3> transitions{};
        if(!copy(op+0xe8,&pending,sizeof pending) || !copy(op+0xd18,&scene,sizeof scene) ||
           !copy(op+0xd32,transitions.data(),transitions.size()))return false;
        state.transition=pending || transitions[0] || transitions[1] || transitions[2];
        if(scene) {
            const auto warehouse=value<std::uintptr_t>(scene+0x18);
            std::uint8_t open=0;
            if(value<std::uintptr_t>(scene)!=base_+0x10b3d80 || warehouse!=op+0xd38 ||
               value<std::uintptr_t>(warehouse)!=base_+0x10b5da0 || !copy(warehouse+0x6fd6,&open,sizeof open))return false;
            state.ingame_menu=open!=0;
        }
    }
    state.verified=true;return state.world();
}
std::uintptr_t NativeAdapter::current_group(std::uintptr_t scene,
    std::uint32_t stack_vtable,std::uint32_t group_vtable) const {
    if(!scene || value<std::uintptr_t>(scene+0x30)!=base_+stack_vtable)return 0;
    const auto stack=scene+0x30;
    // FexMenuWindow derives FeGroupStack at +0. Native 1B4E0 reads its
    // live count at +68 and the last owned inline group at +20+(count-1)*8.
    const auto count=value<std::uint64_t>(stack+0x68);
    if(!count || count>8)return 0;
    const auto top=value<std::uintptr_t>(stack+0x20+(count-1)*8);
    if(!top || value<std::uintptr_t>(top)!=base_+group_vtable ||
       value<std::uintptr_t>(top+0x68)!=top ||
       !value<std::uintptr_t>(top+0x38) || !value<std::uintptr_t>(top+0x48))return 0;
    // Avoid accepting a group replaced during a read from another thread.
    if(value<std::uint64_t>(stack+0x68)!=count ||
       value<std::uintptr_t>(stack+0x20+(count-1)*8)!=top)return 0;
    return top;
}
std::uintptr_t NativeAdapter::bonfire_group() const {
    if(!bonfire_menu_active())return 0;
    const auto scene=bonfire_operator();
    const auto group=current_group(scene,0x10bac78,Profile::BonfireVtable);
    return scene && bonfire_operator()==scene?group:0;
}
std::uintptr_t NativeAdapter::level_up_group() const {
    const auto scene=level_up_operator();
    const auto group=current_group(scene,0x10b9958,Profile::LevelUpVtable);
    return scene && level_up_operator()==scene?group:0;
}
Result NativeAdapter::claim_herald_draft(std::uintptr_t group) {
    if(!on_engine_thread())return failure("Native Herald draft requires the verified game thread");
    if(!group || group!=level_up_group())return failure("Native Herald group is not owned by the active NPC scene");
    GameSnapshot current;ds2build::Context context;
    auto result=read(current,context);if(!result)return result;
    if(group==claimed_herald_group_ && context.at_herald)return Result::success();
    if(!context.at_herald || value<std::uint8_t>(group+0x1db0)!=0)
        return failure("Only an original normal level-up screen may become a build draft");
    claimed_herald_group_=group;claimed_herald_operator_=level_up_operator();
    claimed_herald_scene_=value<std::uintptr_t>(group+0x48);
    claimed_herald_character_=current.character_id;
    return Result::success();
}
void NativeAdapter::clear_herald_draft(std::uintptr_t group) {
    if(group && group!=claimed_herald_group_)return;
    claimed_herald_group_=claimed_herald_operator_=claimed_herald_scene_=0;
    claimed_herald_character_.clear();
}
Result NativeAdapter::discover_menu_groups() {
    bonfire_group_=bonfire_group();level_up_group_=level_up_group();
    if(claimed_herald_group_ && claimed_herald_group_!=level_up_group_)clear_herald_draft(0);
    if(!bonfire_menu_active() && !level_up_menu_active())
        return failure("No production bonfire or NPC menu is active");
    return Result::success();
}
Result NativeAdapter::equipment_apply(const Equipment& equipment) {
    if(!profile_verified_ || !on_engine_thread())return failure("Equipment changes require the verified game thread");
    auto inv=equipment_inventory();if(!inv)return failure("Equipment inventory is unavailable");
    for(std::size_t i=mode_==SwapMode::FullBuild ? GearSlotCount : EquipmentCount;i<EquipmentCount;++i)
        if(identity(value<std::uintptr_t>(inv+0x25830+Profile::SlotMap[i]*8))!=equipment[i])
            return failure("Native ammo/quick-item transactions remain disabled during UI verification");
    for(std::size_t i=0;i<EquipmentCount;++i)if(!has_item(equipment[i],i))return Result::failure(Error::MissingItem,"Preset item is no longer in the equipped character's inventory");
    using Unequip=void(*)(void*,int);using Equip=void(*)(void*,int,std::uint32_t,std::uint16_t);
    auto remove=reinterpret_cast<Unequip>(base_+Profile::Unequip);auto set=reinterpret_cast<Equip>(base_+Profile::Equip);
    std::array<bool,EquipmentCount> changed{};
    for(std::size_t i=0;i<EquipmentCount;++i)
        changed[i]=identity(value<std::uintptr_t>(inv+0x25830+Profile::SlotMap[i]*8))!=equipment[i];
    for(std::size_t i=0;i<EquipmentCount;++i)if(changed[i]) {
        const auto entry=value<std::uintptr_t>(inv+0x25830+Profile::SlotMap[i]*8);
        // Native unequip removes virtual/generated records (entry type2).
        // This path only moves ordinary owned inventory instances.
        if(entry && (identity(entry).empty() || value<std::uint8_t>(entry+0x10)==2))
            return failure("Cannot swap an unverified or generated equipment record");
    }
    // Removing only changed slots also permits an inventory instance to move
    // between slots without reapplying unchanged armor/ring effects.
    for(std::size_t i=0;i<EquipmentCount;++i)
        if(changed[i])remove(reinterpret_cast<void*>(inv),int(Profile::SlotMap[i]));
    for(std::size_t i=0;i<EquipmentCount;++i){const auto& item=equipment[i];if(!changed[i] || item.empty())continue;
        set(reinterpret_cast<void*>(inv),int(Profile::SlotMap[i]),item.item_id,std::uint16_t(item.instance_id-1));
    }
    for(std::size_t i=0;i<EquipmentCount;++i)if(identity(value<std::uintptr_t>(inv+0x25830+Profile::SlotMap[i]*8))!=equipment[i])return failure("Native equipment function did not apply the requested inventory instance");
    return Result::success();
}
Result NativeAdapter::spells_apply(const SpellLoadout& spells) {
    if(mode_!=SwapMode::SharedLevels || !profile_verified_ || !on_engine_thread())
        return failure("Spell changes require shared builds on the verified game thread");
    const auto inv=equipment_inventory();if(!inv)return failure("Spell inventory is unavailable");
    // Capacity refresh may unequip overflow. Reject generated records before
    // any native call; unequip can delete those inventory entries.
    for(std::size_t i=0;i<SpellSlotCount;++i) {
        const auto ptr=value<std::uintptr_t>(inv+0x25910+i*8);
        if(ptr && spell_identity(ptr).empty())return failure("Cannot move a generated spell record");
    }
    std::uint32_t cost=0;bool empty_seen=false;
    for(std::size_t i=0;i<SpellSlotCount;++i) {
        const auto& spell=spells[i];
        if(spell.empty()){empty_seen=true;continue;}
        if(empty_seen || !has_spell(spell))return failure("Saved spell scroll is unavailable");
        for(std::size_t j=0;j<i;++j)if(spells[j].instance_id==spell.instance_id)
            return failure("One scroll cannot be attuned twice");
        cost+=value<std::uint8_t>(find_spell(spell)+0x21);
    }
    reinterpret_cast<void(*)(void*)>(base_+Profile::RefreshSpellCapacity)(reinterpret_cast<void*>(inv));
    if(cost>value<std::uint8_t>(inv+0x259ec))
        return failure("Saved spells need more attunement slots than this build provides");
    SpellLoadout current{};
    for(std::size_t i=0;i<SpellSlotCount;++i)current[i]=spell_identity(value<std::uintptr_t>(inv+0x25910+i*8));
    if(current==spells)return Result::success();
    using Unequip=void(*)(void*,int);using Equip=void(*)(void*,int,std::uint32_t,std::uint16_t);
    const auto remove=reinterpret_cast<Unequip>(base_+Profile::Unequip);
    const auto equip=reinterpret_cast<Equip>(base_+Profile::Equip);
    // Native removal compacts following spells. Reverse removal keeps all
    // indices valid; insertion uses the same grouping as native attunement.
    for(std::size_t i=SpellSlotCount;i>0;--i)
        if(value<std::uintptr_t>(inv+0x25910+(i-1)*8))remove(reinterpret_cast<void*>(inv),int(28+i-1));
    for(std::size_t i=0;i<SpellSlotCount;++i)if(!spells[i].empty())
        equip(reinterpret_cast<void*>(inv),int(28+i),spells[i].item_id,std::uint16_t(spells[i].instance_id-1));
    for(std::size_t i=0;i<SpellSlotCount;++i)
        if(spell_identity(value<std::uintptr_t>(inv+0x25910+i*8))!=spells[i])
            return failure("Native attunement did not produce the requested spell order");
    return Result::success();
}
Result NativeAdapter::inventory_contents(std::vector<std::uint64_t>& out) const {
    const auto inv=equipment_inventory();
    std::vector<std::uint8_t> records(3840*0x28);
    if(!inv || !copy(inv+0x28,records.data(),records.size()))return failure("Cannot verify inventory contents");
    out.clear();out.reserve(3840*3);
    for(std::size_t i=0;i<3840;++i) {
        const auto* record=records.data()+i*0x28;
        std::uint64_t ids=0;std::uint32_t stack=0;std::uint16_t index=0;
        std::memcpy(&ids,record+0x14,8);std::memcpy(&index,record+0x1c,2);
        if(record[0x1e]==6 || record[0x1e]==8)std::memcpy(&stack,record+0x20,4);
        if(record[0x1e]==9)stack=record[0x21]; // slot cost; casts belong to the live scroll
        out.push_back(ids);
        out.push_back(std::uint64_t(index) | std::uint64_t(record[0x1e])<<16 | std::uint64_t(record[0x10])<<24);
        out.push_back(stack);
    }
    return Result::success();
}
Result NativeAdapter::capture_resources(Resources& out) const {
    Resources resources;resources.actor=player();
    std::int32_t maximum_hp=0;
    if(!resources.actor || !copy(resources.actor+0x168,&resources.hp,sizeof(resources.hp)) ||
       !copy(resources.actor+0x170,&maximum_hp,sizeof(maximum_hp)) ||
       !copy(resources.actor+0x1ac,&resources.stamina,sizeof(resources.stamina)) || resources.hp<=0 || maximum_hp<=0 ||
       !std::isfinite(resources.stamina) || resources.stamina<0)
        return failure("Current health or stamina could not be captured");
    resources.health=health_memory_.current(resources.actor,resources.hp,maximum_hp);
    if(mode_==SwapMode::SharedLevels) {
        const auto inv=equipment_inventory();if(!inv)return failure("Spell uses inventory unavailable");
        std::vector<std::uint8_t> records(3840*0x28);
        if(!copy(inv+0x28,records.data(),records.size()))return failure("Cannot read owned spell use records");
        for(std::size_t i=0;i<3840;++i) {
            const auto* record=records.data()+i*0x28;
            std::uint32_t id=0;std::uint16_t index=0;
            std::memcpy(&id,record+0x14,4);std::memcpy(&index,record+0x1c,2);
            if(record[0x1e]!=9 || !id)continue;
            if(record[0x10]!=0 || index!=i || id>100000000)
                return failure("Cannot preserve uses of an unverified spell record");
            resources.spells.push_back({{std::uint64_t(i)+1,id,0,0},record[0x20]});
        }
    }
    out=resources;return Result::success();
}
Result NativeAdapter::restore_resources(const Resources& resources,bool owned_rollback) const {
    if(!profile_verified_ || !on_engine_thread() || !resources.actor || player()!=resources.actor)
        return failure("Resource preservation actor or game thread changed");
    auto maximum_hp=value<std::int32_t>(resources.actor+0x170);
    auto maximum_stamina=value<float>(resources.actor+0x1b4);
    if(resources.hp<=0 || value<std::int32_t>(resources.actor+0x168)<=0 ||
       maximum_hp<=0 || !std::isfinite(maximum_stamina) || maximum_stamina<0)
        return failure("Recalculated health or stamina maximum is invalid");
    // Native level-up refills these two fields (0x38C000). A forward switch
    // keeps the share of maximum health; an owned rollback returns the exact
    // amount owned before. Stamina keeps its amount, clamped to the new maximum.
    const auto hp=owned_rollback ? std::min(resources.hp,maximum_hp) : resources.health.of(maximum_hp);
    const auto stamina=std::min(resources.stamina,maximum_stamina);
    std::memcpy(reinterpret_cast<void*>(resources.actor+0x168),&hp,sizeof(hp));
    std::memcpy(reinterpret_cast<void*>(resources.actor+0x1ac),&stamina,sizeof(stamina));
    health_memory_.wrote(resources.actor,hp,maximum_hp,resources.health);
    for(const auto& spell:resources.spells) {
        const auto entry=find_spell(spell.scroll);
        if(!entry)return failure("Spell inventory identity changed during resource preservation");
        const auto current=value<std::uint8_t>(entry+0x20);
        // Recalculation may lower the native maximum. Never refill a spent
        // scroll, including one not selected in the new build.
        // A matching immediate rollback restores its owned before-image after
        // the original stats and gear have been restored. Forward swaps only
        // clamp; they cannot refill a scroll.
        if(owned_rollback || current>spell.remaining)
            std::memcpy(reinterpret_cast<void*>(entry+0x20),&spell.remaining,1);
    }
    return Result::success();
}
Result NativeAdapter::apply(const GameSnapshot& before,const GameSnapshot& after,std::uint64_t transaction_id) {
    // A failed attempt does not advance the profile revision. The next attempt
    // may reuse that ID; never let it inherit an older resource receipt.
    resource_transaction_=0;transaction_resources_={};
    mutation_transaction_=0;mutation_before_={};mutation_after_={};
    mutation_inventory_.clear();
    GameSnapshot current;ds2build::Context ctx;auto r=read(current,ctx);if(!r)return r;
    if(current!=before)return failure("Game snapshot changed before the transaction");
    if(before.character_id!=after.character_id)return Result::failure(Error::WrongCharacter,"Character identity changed");
    // Saving a gear page only changes our profile. It needs no native mutation
    // receipt and must not fail merely because the ordinary autosave is busy.
    const bool stats_changed=before.stats!=after.stats || before.soul_level!=after.soul_level || before.souls!=after.souls;
    if(mode_==SwapMode::EquipmentOnly && stats_changed)
        return failure("Equipment-only adapter cannot change stats, level or souls");
    const bool spells_changed=before.spells!=after.spells;
    if(!stats_changed && before.equipment==after.equipment && !spells_changed)return Result::success();
    // Recheck at the mutation boundary as well as in the key handler. Profile-
    // only bonfire edits above remain permitted; real gear cannot invalidate a
    // live ordinary Equipment grid/picker or a menu transition.
    if((before.equipment!=after.equipment || spells_changed) && !ctx.can_switch)
        return Result::failure(Error::UnsafeSwitch,"Close all native menus before switching equipment");
    for(std::size_t i=mode_==SwapMode::FullBuild ? GearSlotCount : EquipmentCount;i<EquipmentCount;++i)
        if(before.equipment[i]!=after.equipment[i])
            return failure("Native ammo/quick-item transactions remain disabled during UI verification");
    auto save=chain(base_+Profile::GameManager,{0,0xb8});
    const NativeSaveState save_state{value<std::uint32_t>(save+8),value<std::uint8_t>(save+0x1a6)!=0,value<std::uint8_t>(save+0x1a2)!=0};
    if(!save || !save_state.idle())
        return failure("Wait for the current native autosave before changing a build");
    if(stats_changed && !capabilities().statistics)
        return failure("Native statistics transactions are disabled; no attributes or souls were changed");
    if(!on_engine_thread())return failure("Native mutations require the verified game thread");
    if(!transaction_id)return failure("Native mutation requires a nonzero durable transaction ID");
    r=inventory_contents(mutation_inventory_);if(!r)return r;
    r=capture_resources(transaction_resources_);if(!r)return r;
    resource_transaction_=transaction_id;
    mutation_transaction_=transaction_id;mutation_before_=before;mutation_after_=after;
    if(stats_changed)r=statistics_apply(before,after,false);
    if(r && before.equipment!=after.equipment)r=equipment_apply(after.equipment);
    if(r && mode_==SwapMode::SharedLevels)r=spells_apply(after.spells);
    auto preserved=restore_resources(transaction_resources_);
    if(!r)return r;if(!preserved)return preserved;
    std::vector<std::uint64_t> contents;r=inventory_contents(contents);if(!r)return r;
    if(contents!=mutation_inventory_)return failure("Inventory identities or stack quantities changed during equipment swap");
    GameSnapshot applied;ds2build::Context applied_context;r=read(applied,applied_context);if(!r)return r;
    return applied==after ? Result::success() : failure("Native mutation differs from its durable after-image");
}
Result NativeAdapter::rollback(const GameSnapshot& before,const GameSnapshot& after,std::uint64_t transaction_id) {
    GameSnapshot current;ds2build::Context ctx;auto r=read(current,ctx);if(!r)return r;
    if(current.character_id!=before.character_id)return Result::failure(Error::WrongCharacter,"Rollback character changed");
    const bool owned=transaction_id && mutation_transaction_==transaction_id &&
        mutation_before_==before && mutation_after_==after;
    std::vector<std::uint64_t> contents;
    if(owned) {
        r=inventory_contents(contents);if(!r)return r;
        if(contents!=mutation_inventory_)return failure("Inventory contents changed outside the equipment receipt; journal retained");
    }
    if(current==before) {
        r=owned && resource_transaction_==transaction_id?restore_resources(transaction_resources_,true):Result::success();
        if(r && owned) {resource_transaction_=mutation_transaction_=0;transaction_resources_={};mutation_before_={};mutation_after_={};}
        return r;
    }
    if(!on_engine_thread() || !owned)
        return failure("Rollback has no matching native mutation receipt");
    const bool before_stats=current.stats==before.stats && current.souls==before.souls && current.soul_level==before.soul_level;
    const bool after_stats=current.stats==after.stats && current.souls==after.souls && current.soul_level==after.soul_level;
    if(!before_stats && !after_stats)
        return failure("Rollback statistics changed outside the transaction receipt");
    // An equipment failure may leave a partial set; verify every selected item
    // belongs to either transaction endpoint before reversing native equip.
    for(std::size_t i=0;i<EquipmentCount;++i)if(!current.equipment[i].empty() && current.equipment[i]!=before.equipment[i] && current.equipment[i]!=after.equipment[i])return failure("Rollback equipment changed outside the transaction");
    for(const auto& spell:current.spells)if(!spell.empty() &&
        std::find(before.spells.begin(),before.spells.end(),spell)==before.spells.end() &&
        std::find(after.spells.begin(),after.spells.end(),spell)==after.spells.end())
        return failure("Rollback spell binding changed outside the transaction");
    r=equipment_apply(before.equipment);
    if(r && !before_stats) {
        if(!capabilities().statistics)return failure("Native statistics rollback is disabled");
        GameSnapshot equipped;ds2build::Context equipped_context;r=read(equipped,equipped_context);
        if(r)r=statistics_apply(equipped,before,true);
    }
    if(r && mode_==SwapMode::SharedLevels)r=spells_apply(before.spells);
    if(r && resource_transaction_==transaction_id)r=restore_resources(transaction_resources_,true);
    if(r) {
        r=inventory_contents(contents);if(!r)return r;
        if(contents!=mutation_inventory_)return failure("Inventory contents changed during equipment rollback; journal retained");
        GameSnapshot restored;ds2build::Context restored_context;r=read(restored,restored_context);
        if(r && restored!=before)r=failure("Native rollback differs from its durable before-image");
    }
    if(r) {resource_transaction_=mutation_transaction_=0;transaction_resources_={};mutation_before_={};mutation_after_={};}
    return r;
}
Result NativeAdapter::enable_statistics_transactions() {
    if(mode_==SwapMode::EquipmentOnly)return failure("Stat transactions are unavailable in equipment-only mode");
    if(!profile_verified_ || !statistics_calculation_verified_ || !on_engine_thread())
        return failure("Native statistics transactions require verified calculation on the game thread");
    statistics_transactions_enabled_=true;return Result::success();
}
// Names every differing field, so a refusal in the log is evidence, not a guess.
std::string NativeAdapter::pending_save_difference(const GameSnapshot& actual) const {
    const auto& expected=save_expected_;std::string text;
    const auto add=[&](const std::string& name,std::uint64_t from,std::uint64_t to){
        text+=(text.empty() ? " [" : ", ")+name+" "+std::to_string(from)+"->"+std::to_string(to);};
    if(actual.character_id!=expected.character_id)text+=" [character";
    if(actual.souls!=expected.souls)add("souls",expected.souls,actual.souls);
    if(actual.soul_level!=expected.soul_level)add("level",expected.soul_level,actual.soul_level);
    for(std::size_t i=0;i<StatCount;++i)if(actual.stats[i]!=expected.stats[i])
        add("stat"+std::to_string(i),static_cast<std::uint64_t>(expected.stats[i]),static_cast<std::uint64_t>(actual.stats[i]));
    for(std::size_t i=0;i<EquipmentCount;++i)if(actual.equipment[i]!=expected.equipment[i])
        add("slot"+std::to_string(i)+" item",expected.equipment[i].item_id,actual.equipment[i].item_id);
    for(std::size_t i=0;i<SpellSlotCount;++i)if(actual.spells[i]!=expected.spells[i])
        add("spell"+std::to_string(i),expected.spells[i].item_id,actual.spells[i].item_id);
    return text.empty() ? " [no visible difference]" : text+"]";
}
bool NativeAdapter::matches_pending_save(const GameSnapshot& snapshot) const {
    if(mode_==SwapMode::EquipmentOnly)return snapshot.character_id==save_expected_.character_id &&
        snapshot.equipment==save_expected_.equipment;
    // Ordinary soul gains or losses do not belong to a switch (see Engine).
    auto comparable=snapshot;
    if(!save_owns_souls_) {
        comparable.souls=save_expected_.souls;
        // Only the exact level DS2 derives from these same attributes may
        // replace the shared pricing level; anything else stays a mismatch.
        ClassBase base;
        if(snapshot.soul_level!=save_expected_.soul_level && snapshot.stats==save_expected_.stats && class_base(base) &&
           native_stat_level(base,snapshot.stats)==static_cast<std::int64_t>(snapshot.soul_level))
            comparable.soul_level=save_expected_.soul_level;
    }
    return comparable==save_expected_;
}
bool NativeAdapter::equipment_swap_ready() const {
    if(!profile_verified_ || !on_engine_thread())return false;
    const auto save=chain(base_+Profile::GameManager,{0,0xb8});
    return save && NativeSaveState{value<std::uint32_t>(save+8),value<std::uint8_t>(save+0x1a6)!=0,
        value<std::uint8_t>(save+0x1a2)!=0}.idle();
}
Result NativeAdapter::begin_native_save(std::uint64_t transaction_id,const GameSnapshot& expected) {
    if(!profile_verified_ || !on_engine_thread())return failure("Native save requests require the verified game thread");
    if(!transaction_id)return failure("Native save transaction ID is invalid");
    if(save_transaction_ && save_transaction_!=transaction_id)
        return failure("Another native save transaction is pending");
    GameSnapshot current;ds2build::Context context;auto r=read(current,context);if(!r)return r;
    if(current!=expected)return failure("Native save request no longer matches its durable after-image");
    auto system=chain(base_+Profile::GameManager,{0,0xb8});
    auto session=value<std::uintptr_t>(system+0x38);
    if(!system || !session)return failure("Native save system is unavailable");
    if(!value<std::uint8_t>(system+0x1a4) || !value<std::uint8_t>(system+0x1a5))
        return failure("Native autosaving is currently disabled");
    save_transaction_=transaction_id;save_expected_=expected;save_system_=system;
    // Strict unless this process applied the same transaction without a price.
    save_owns_souls_=!(mode_==SwapMode::SharedLevels && mutation_transaction_==transaction_id &&
        mutation_after_==expected && mutation_before_.souls==mutation_after_.souls);
    save_baseline_manager_=value<std::uintptr_t>(session);
    save_baseline_id_=value<std::uint32_t>(session+8);
    save_baseline_error_=value<std::uint32_t>(system+0x6c);
    save_session_manager_=0;save_session_id_=0;save_result_=0;
    save_requested_=false;save_started_=false;save_failed_=false;
    // If an unrelated save is still active, poll waits for it to finish before
    // issuing a fresh request. Its completion cannot acknowledge our journal.
    return Result::success();
}
Result NativeAdapter::poll_native_save(std::uint64_t& transaction_id,GameSnapshot& saved,bool& completed) {
    completed=false;transaction_id=0;
    if(!save_transaction_)return Result::success();
    if(save_failed_)return failure("Native save acknowledgement is unresolved; its durable journal is retained");
    if(!profile_verified_ || !on_engine_thread())return failure("Native save polling requires the verified game thread");
    auto system=chain(base_+Profile::GameManager,{0,0xb8});
    if(system!=save_system_){save_failed_=true;return failure("Native save system changed while a transaction was pending");}
    auto session=value<std::uintptr_t>(system+0x38);
    if(!session){save_failed_=true;return failure("Native save session disappeared");}
    auto active=value<std::uint8_t>(system+0x1a6)!=0;
    auto manager=value<std::uintptr_t>(session);
    auto id=value<std::uint32_t>(session+8);
    auto result=value<std::uintptr_t>(session+0x10);
    if(!save_requested_){
        if(!NativeSaveState{value<std::uint32_t>(system+8),active,value<std::uint8_t>(system+0x1a2)!=0}.idle())return Result::success();
        GameSnapshot current;ds2build::Context context;auto r=read(current,context);if(!r)return r;
        if(!matches_pending_save(current)){save_failed_=true;return Result::failure(Error::AdapterFailure,"Character state changed before the correlated save could start"+pending_save_difference(current));}
        save_baseline_manager_=manager;save_baseline_id_=id;
        save_baseline_error_=value<std::uint32_t>(system+0x6c);
        // A queued ordinary request has not serialized anything. On this same
        // SaveTick thread, reason2 promotes it before the next native start;
        // only the subsequent new manager/session ID may acknowledge our save.
        using Request=void(*)(void*,int);
        reinterpret_cast<Request>(base_+Profile::SaveRequest)(reinterpret_cast<void*>(system),2);
        save_requested_=true;return Result::success();
    }
    if(!save_started_){
        if(!active || value<std::uint32_t>(system+8)!=1)return Result::success();
        if(!manager || !result || (manager==save_baseline_manager_ && id==save_baseline_id_))return Result::success();
        // This frame serialized the character and assigned a new native
        // operation ID. The input snapshot must still be exactly our after-image.
        GameSnapshot current;ds2build::Context context;auto r=read(current,context);if(!r)return r;
        if(!matches_pending_save(current)){save_failed_=true;return Result::failure(Error::AdapterFailure,"Serialized character did not match the transaction after-image"+pending_save_difference(current));}
        // Gear-only receipts allow ordinary soul gains/level changes; capture
        // the full observed image of this serialization without writing it.
        save_expected_=current;
        save_session_manager_=manager;save_session_id_=id;save_result_=result;
        save_started_=true;return Result::success();
    }
    if(manager!=save_session_manager_ || id!=save_session_id_ || result!=save_result_){
        save_failed_=true;return failure("The correlated native save session was replaced before acknowledgement");
    }
    if(active)return Result::success();
    std::uint32_t code=~0u;
    if(value<std::uintptr_t>(result)!=base_+0x11b6670 || !copy(result+0x10,&code,sizeof(code)) ||
       value<std::uint32_t>(system+8)!=0 || code!=0 ||
       value<std::uint32_t>(system+0x6c)!=save_baseline_error_){
        save_failed_=true;return failure("The correlated native save did not complete successfully");
    }
    GameSnapshot current;ds2build::Context context;auto r=read(current,context);if(!r)return r;
    if(!matches_pending_save(current)){save_failed_=true;return Result::failure(Error::AdapterFailure,"Character changed before native save confirmation; journal is retained"+pending_save_difference(current));}
    transaction_id=save_transaction_;saved=save_expected_;completed=true;
    save_transaction_=0;save_system_=0;save_started_=false;save_requested_=false;
    resource_transaction_=mutation_transaction_=0;transaction_resources_={};mutation_before_={};mutation_after_={};
    return Result::success();
}
} // namespace ds2build::native
