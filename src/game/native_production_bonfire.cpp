#include "native_production_bonfire.hpp"
#include "native_adapter.hpp"
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <utility>

namespace ds2build::native {
namespace {
// Rows D6DC0 adds before 2B670; the last one is the 2B3E0 journey row.
constexpr std::uint64_t NativeRows = 6;
template<class T> T value(std::uintptr_t address) {
    T result{}; SIZE_T got = 0;
    if(address)ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(address),
        &result,sizeof(result),&got);
    return got==sizeof(result)?result:T{};
}
struct Scope {
    const ProductionBonfire* owner = nullptr;
    std::uintptr_t source = 0;
    std::uintptr_t child = 0;
    BonfireEntryHandler handler = nullptr;
    void* user_data = nullptr;
    std::uint32_t thread = 0;
    std::int32_t bonfire_id = 0;
    bool augmented = false;
};
thread_local Scope current{};
Result failure(const char* message) {
    return Result::failure(Error::AdapterFailure,message);
}
}

bool ProductionBonfire::enter_source(std::uintptr_t source,std::int32_t id,
    BonfireEntryHandler handler,void* user_data,std::uint32_t engine_thread) {
    if(current.owner || !base_ || !append_ || !handler || !engine_thread ||
       engine_thread!=GetCurrentThreadId())return false;
    const auto gm=value<std::uintptr_t>(base_+Profile::GameManager);
    const auto frontend=value<std::uintptr_t>(gm+0x22e0);
    const auto outer=value<std::uintptr_t>(frontend+0xe0);
    if(!gm || !frontend || !outer || value<std::uintptr_t>(outer)!=base_+0x10babc8)
        return false;
    const auto child=value<std::uintptr_t>(outer+0x58);
    if(!child || value<std::uintptr_t>(child)!=base_+0x10bac28 || source!=child+0xb8)
        return false;
    // D5F00 supplies this embedded source only after the production operator
    // was created. Do not require cached group state or a resource widget ID.
    if(!value<std::uintptr_t>(gm+0xd0))return false;
    current={this,source,child,handler,user_data,engine_thread,id,false};
    return true;
}
void ProductionBonfire::leave_source() {
    if(current.owner==this)current={};
}
bool ProductionBonfire::scoped()const{return current.owner==this;}
std::uintptr_t ProductionBonfire::origin_operator()const {
    return scoped()?current.child:0;
}
Result ProductionBonfire::before_finish(void* builder) {
    if(!scoped() || current.thread!=GetCurrentThreadId() || current.augmented)
        return failure("The native command finalizer is outside the production bonfire builder");
    if(!builder || !value<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(builder)+8))
        return failure("Native command-list style is unavailable");
    const auto count=value<std::uint64_t>(reinterpret_cast<std::uintptr_t>(builder)+0x840);
    if(!count || count>32)return failure("Unexpected production bonfire command count");
    auto result=append_(builder,entry_caption_,current.handler,current.child,
                        current.user_data,current.thread);
    if(!result)return result;
    current.augmented=true;
    // D6DC0 runs 2B170, then without any branch adds 2B240 x4, 2C680, 2B240
    // (Bottomless Box) and last the "begin journey" row with 2B3E0 (visibility
    // by 2C680), then calls 2B670. Rows are a pointer vector at
    // align8(builder+38) with the count at builder+840, as 2C680 reads them.
    // Only for that exact layout, swap our new last row with the journey row:
    // the entry then follows the Bottomless Box. Hidden rows keep their flag;
    // any other layout leaves the entry last, as before.
    const auto address=reinterpret_cast<std::uintptr_t>(builder);
    const auto rows=(address+0x38+7)&~static_cast<std::uintptr_t>(7);
    const auto total=value<std::uint64_t>(address+0x840);
    if(count==NativeRows && total==NativeRows+1) {
        const auto mod_row=value<std::uintptr_t>(rows+NativeRows*8);
        const auto journey_row=value<std::uintptr_t>(rows+(NativeRows-1)*8);
        if(mod_row && journey_row) {
            auto* slots=reinterpret_cast<std::uintptr_t*>(rows);
            std::swap(slots[NativeRows-1],slots[NativeRows]);
        }
    }
    return result;
}
} // namespace ds2build::native
