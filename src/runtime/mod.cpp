#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <vector>
#include <memory>
#include <mutex>
#include <string>
#include "MinHook.h"
#include "../game/native_adapter.hpp"
#include "../game/native_herald.hpp"
#include "../game/native_dialog.hpp"
#include "../game/native_production_bonfire.hpp"
#include "../game/native_equipment.hpp"
#include "../game/native_equipment_scene.hpp"
#include "../game/native_herald_scene.hpp"
#include "../game/native_diagnostics.hpp"
#include "../game/native_name_entry.hpp"
#include "../game/native_components.hpp"
#include "../game/herald_display.hpp"
#include "../game/player_action.hpp"
#include "build_hotkeys.hpp"
#include "runtime_policy.hpp"
#include "localization.hpp"
#include "character_bootstrap.hpp"
#include "profile_storage.hpp"
#include "level_restore_policy.hpp"
#include "game_version.hpp"

namespace {
using namespace ds2build;
HMODULE own_module;
std::filesystem::path own_folder;
// Profiles and logs: BuildSwap.ini DataFolder, else %LOCALAPPDATA%\BuildSwap-DS2.
// Until start() has chosen it, early log lines go next to the DLL.
std::filesystem::path data_folder;
std::unique_ptr<native::NativeAdapter> adapter;
std::unique_ptr<native::NativeHeraldDraft> herald;
std::unique_ptr<native::NativeHeraldScene> herald_scene;
std::unique_ptr<native::NativeCommandDialog> dialogs;
std::unique_ptr<native::ProductionBonfire> bonfire;
std::unique_ptr<native::NativeEquipmentScene> equipment_scene;
std::unique_ptr<nativeui::EquipmentDraft> equipment_draft;
std::unique_ptr<native::NativeNameEntry> name_entry;
std::unique_ptr<Engine> engine;
std::unique_ptr<Engine> progression_engine;
std::recursive_mutex engine_mutex;
std::mutex log_mutex;
bool diagnostics=true;
bool equipment_swaps=false;
bool shared_levels=false;
bool shared_levels_live=false;
std::atomic<bool> runtime_ready{false};
bool draft_only() { return diagnostics && !equipment_swaps && !shared_levels; }
// Only SharedLevelsLive moves stats. With the SharedLevels flag alone the
// gear-only engine and adapter stay in charge (see runtime_policy.hpp).
SwapMode runtime_mode() { return runtime::actor_swap_mode(equipment_swaps,shared_levels,shared_levels_live); }
int hotkey='B';
bool require_ctrl=true,require_alt=true,require_shift=false;
bool preset_numbers=true,preset_numpad=true;
struct PendingBuild {
    std::size_t page=PresetCount;
    std::string character;
    ULONGLONG expires=0;
};
PendingBuild pending_build;
struct NativeEquipmentEdit {
    std::string character;
    std::size_t page=PresetCount;
};
NativeEquipmentEdit native_equipment_edit;
using SaveStep=void(*)(std::uintptr_t,float);
SaveStep original_save_step=nullptr;
native::ProductionBonfire::BuildFunction original_bonfire_build=nullptr;
native::ProductionBonfire::FinishFunction original_command_finish=nullptr;
nativeui::EquipmentDraft::EquipItem original_equip_item=nullptr;
nativeui::EquipmentDraft::ClearItem original_clear_item=nullptr;
nativeui::EquipmentDraft::RemoveItem original_remove_selected=nullptr;
nativeui::EquipmentDraft::CanRemoveItem original_can_remove_selected=nullptr;
nativeui::EquipmentDraft::EquippedItem original_equipped_item=nullptr;
nativeui::EquipmentDraft::GroupStep original_equipment_step=nullptr;
nativeui::EquipmentDraft::GroupStep original_shared_step=nullptr;
nativeui::EquipmentDraft::RefreshDescription original_description=nullptr;
nativeui::EquipmentDraft::ConfirmPicker original_picker_confirm=nullptr;
struct PendingPickerClose {
    std::uintptr_t picker=0,job=0;
    std::uint64_t generation=0;
};
PendingPickerClose pending_picker_close;
bool equipment_hooks=false,editor_seen=false;
bool equipment_input_suspended=false;
using PickerJobFactory=native::NativeJobReference*(*)(native::NativeJobReference*,void*,std::int32_t,void*);
PickerJobFactory original_picker_job_factory=nullptr;
using NativeResourceParse=bool(*)(void*,const void*,std::int32_t);
NativeResourceParse original_bundle_parse=nullptr,original_layout_parse=nullptr;
std::uintptr_t reported_picker_job=0,recovered_picker_job=0;
std::string picker_recovery_error;
using NpcLevelRequest=native::NativeJobReference*(*)(void*,native::NativeJobReference*,std::uint8_t);
NpcLevelRequest original_level_request=nullptr;
nativeui::EquipmentDraft::GroupStep original_herald_step=nullptr;
using HeraldConfirm=void(*)(void*);
HeraldConfirm original_herald_confirm=nullptr;
using HeraldIncrease=void(*)(void*,std::int32_t);
HeraldIncrease original_herald_increase=nullptr;
using HeraldCanConfirm=bool(*)(void*);
HeraldCanConfirm original_herald_can_confirm=nullptr;
using HeraldCanIncrease=bool(*)(void*,std::int32_t);
HeraldCanIncrease original_herald_can_increase=nullptr;
native::NativeJobReference held_herald_job;
std::size_t herald_page=0;
struct NativeView {
    State state{};
    GameSnapshot character{};
    ds2build::Context context{};
    bool initialized=false,price_known=false,progression_initialized=false;
    std::uint64_t price=0;
};
NativeView view;
State diagnostic_state;
bool diagnostic_initialized=false;
struct PageContext { std::size_t index=0; };
std::array<PageContext,PresetCount> pages{{{0},{1},{2},{3},{4}}};
std::uintptr_t bone_origin=0, bone_style=0;
native::NativeDialogConfig bone_config{};
std::string bone_character;

void log(const std::string& message) {
    std::lock_guard<std::mutex> lock(log_mutex);
    FILE* file=_wfopen(((data_folder.empty() ? own_folder : data_folder)/L"BuildSwap.log").c_str(),L"ab");
    if(!file)return;
    SYSTEMTIME time{};GetLocalTime(&time);
    std::fprintf(file,"%04d-%02d-%02d %02d:%02d:%02d %s\n",time.wYear,time.wMonth,
        time.wDay,time.wHour,time.wMinute,time.wSecond,message.c_str());
    std::fclose(file);
}
void report(const Result& result,const char* success) {
    log(result ? success : "Operation refused ("+std::to_string(static_cast<int>(result.error))+"): "+result.detail);
}
// Language of the mod's own captions, from the same source the game uses
// (504410): SteamApps()->GetCurrentGameLanguage(), ISteamApps vtable +0x20.
// "russian" keeps Russian; any other language uses English. While Steam is not
// ready the original Russian captions are used and detection is retried.
const runtime::UiText& ui_text() {
    static const runtime::UiText* chosen=nullptr;
    if(chosen)return *chosen;
    const auto module=GetModuleHandleW(L"steam_api64.dll");
    using SteamAppsFunction=void*(*)();
    const auto steam_apps=module ? reinterpret_cast<SteamAppsFunction>(GetProcAddress(module,"SteamApps")) : nullptr;
    void* apps=steam_apps ? steam_apps() : nullptr;
    std::uintptr_t vtable=0,method=0;SIZE_T copied=0;
    if(!apps || !ReadProcessMemory(GetCurrentProcess(),apps,&vtable,sizeof vtable,&copied) || !vtable ||
       !ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(vtable+0x20),&method,sizeof method,&copied) || !method)
        return runtime::RussianText;
    using LanguageFunction=const char*(*)(void*);
    const char* language=reinterpret_cast<LanguageFunction>(method)(apps);
    std::array<char,32> name{};
    if(!language || !ReadProcessMemory(GetCurrentProcess(),language,name.data(),name.size()-1,&copied))return runtime::RussianText;
    chosen=std::strcmp(name.data(),"russian")==0 ? &runtime::RussianText : &runtime::EnglishText;
    log(std::string("Mod caption language from Steam: ")+name.data()+(chosen==&runtime::RussianText ? " (Russian)." : " (English)."));
    return *chosen;
}
void mark_native_equipment_edit() {
    if(shared_levels_live && adapter && adapter->on_engine_thread() && engine && engine->initialized())
        native_equipment_edit={engine->state().character_id,engine->state().active_index};
}
bool capture_native_equipment_edit() {
    if(native_equipment_edit.page>=PresetCount)return true;
    if(!engine || !engine->initialized() || native_equipment_edit.character!=engine->state().character_id ||
       native_equipment_edit.page!=engine->state().active_index) {
        native_equipment_edit={};return true;
    }
    if(engine->pending_native_save() || engine->recovery_required() || !adapter ||
       !adapter->equipment_swap_ready())return false;
    auto result=engine->capture_active_equipment();
    // The edit itself may have made the game rebuild SL (Warlock Mask and alike).
    // The player made this edit here, so it needs no question; raised attributes
    // are never taken this way.
    OfflineChanges edit;
    if(!result && result.error==Error::ExternalProgression && engine->quote_offline_changes(edit) &&
       !edit.stat_points && !edit.new_levels && edit.gear_changed) {
        result=engine->adopt_offline_changes(edit);
        if(result || engine->pending_native_save()) {
            native_equipment_edit={};
            log("Ordinary native equipment captured together with the rebuilt level; shared level restored.");
            return static_cast<bool>(result);
        }
    }
    static std::string previous_error;
    if(result) {
        native_equipment_edit={};previous_error.clear();
        log("Ordinary native equipment captured for the active build; actor unchanged.");
    } else if(result.detail!=previous_error) {
        previous_error=result.detail;report(result,"Active native equipment saved.");
    }
    return static_cast<bool>(result);
}
std::uintptr_t pointer(std::uintptr_t source) {
    std::uintptr_t result=0;SIZE_T copied=0;
    if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(source),
        &result,sizeof(result),&copied) || copied!=sizeof(result))return 0;
    return result;
}
bool equipment_bundle(void* object) {
    const auto address=reinterpret_cast<std::uintptr_t>(object);
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if(!diagnostics || !address || pointer(address)!=base+0x11d67b8)return false;
    constexpr wchar_t expected[]=L"menu:/02.febnd.dcx";
    wchar_t path[std::size(expected)]{};SIZE_T copied=0;
    return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<void*>(pointer(address+0x80)),
        path,sizeof path,&copied) && copied==sizeof path && std::memcmp(path,expected,sizeof path)==0;
}
std::uint64_t layout_count(std::uintptr_t object) {
    const auto begin=pointer(object+0xf0),end=pointer(object+0xf8);
    return begin && end>=begin && end-begin<=0x10000 && (end-begin)%8==0 ? (end-begin)/8 : 0;
}
bool bundle_parse(void* object,const void* source,std::int32_t size) {
    const bool observed=equipment_bundle(object);
    const auto address=reinterpret_cast<std::uintptr_t>(object);
    const auto before=observed ? layout_count(address) : 0;
    const auto result=original_bundle_parse(object,source,size);
    if(observed) {
        char message[384]{};
        const auto allocator=pointer(address+0xb0);
        const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        std::snprintf(message,sizeof message,
            "Native equipment archive parse: object=%p source=%p bytes=%d accepted=%d layouts=%llu->%llu allocator=%p allocator_vtable_rva=%llX",
            object,source,size,result,static_cast<unsigned long long>(before),
            static_cast<unsigned long long>(layout_count(address)),reinterpret_cast<void*>(allocator),
            static_cast<unsigned long long>(pointer(allocator)-base));
        log(message);
    }
    return result;
}
bool layout_parse(void* object,const void* source,std::int32_t size) {
    const bool observed=equipment_bundle(object);
    const auto address=reinterpret_cast<std::uintptr_t>(object);
    const auto before=observed ? layout_count(address) : 0;
    const auto result=original_layout_parse(object,source,size);
    if(observed) {
        char message[256]{};
        std::snprintf(message,sizeof message,
            "Native equipment layout parse: object=%p source=%p bytes=%d accepted=%d layouts=%llu->%llu",
            object,source,size,result,static_cast<unsigned long long>(before),
            static_cast<unsigned long long>(layout_count(address)));
        log(message);
    }
    return result;
}

bool native_session_current() {
    if(!adapter || !dialogs || !adapter->on_engine_thread() || !view.initialized || !bone_origin || !bone_style)return false;
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto frontend=pointer(pointer(base+native::Profile::GameManager)+0x22E0);
    const auto current=pointer(pointer(frontend+0xE0)+0x58);
    GameSnapshot character;ds2build::Context context;
    return current==bone_origin && adapter->read(character,context) && context.at_bonfire &&
        character.character_id==bone_character;
}
std::wstring wide_text(const std::string& text) {
    if(text.empty() || text.size()>4096)return {};
    const auto length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0);
    if(length<=0)return {};
    std::wstring result(static_cast<std::size_t>(length),L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),result.data(),length);
    return result;
}
std::string utf8_text(const std::wstring& text) {
    if(text.empty() || text.size()>4096)return {};
    const auto length=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0,nullptr,nullptr);
    if(length<=0)return {};
    std::string result(static_cast<std::size_t>(length),'\0');
    WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),result.data(),length,nullptr,nullptr);
    return result;
}
// "Набор N" stays the caption of an unnamed page; a user name keeps the
// number visible because the 1..5 keys select pages by number.
std::wstring page_caption(std::size_t index) {
    auto caption=std::wstring(ui_text().build)+L" "+std::to_wstring(index+1);
    const State* state=engine && engine->initialized() ? &engine->state() : view.initialized ? &view.state : nullptr;
    if(!state || index>=PresetCount)return caption;
    const auto& name=state->presets[index].name;
    if(default_preset_name(name,index) || !validate_preset_name(name))return caption;
    const auto text=wide_text(name);
    return text.empty() ? caption : caption+L": "+text;
}
native::NativeJobReference* show_pages(void*,native::NativeJobReference*);
// B07C40(ch,out) is the character-name filter of SimpleEditBox insertion
// B720A2 (its only caller): characters outside table 15D6750 become '*'. While
// the build-name box is open, Cyrillic passes unchanged, so names may be Russian.
using NameCharacter=bool(*)(std::uint16_t,std::uint16_t*);
NameCharacter original_name_character=nullptr;
bool name_character(std::uint16_t character,std::uint16_t* out) {
    if(out && name_entry && name_entry->unicode_input() &&
       native::NativeNameEntry::name_character(static_cast<wchar_t>(character))) {
        *out=character;return true;
    }
    return original_name_character(character,out);
}
// F46560 is DLFontDataCCM2 (vtable 127B678) slot 5, the only reader of glyph
// metrics: it binary-searches the 0x18-byte glyph in the loaded .ccm (F467D0)
// and writes width (+0), pre-space (+6) and advance (+8), both with kerning
// added, plus the glyph pointer (+0x10). The non-Russian FeFonts carry Cyrillic
// from the full-width CJK set (in the English font 'а' has pre 7, width 14,
// advance 19), so Cyrillic build names look letter-spaced there. For such glyphs
// use the Russian FeFont layout (pre 0, advance = width) and keep the kerning.
// Pure arithmetic on the outputs; runs on whichever thread lays out text.
using GlyphMetrics=bool(*)(void*,std::uint32_t,std::uint32_t,std::uint8_t*);
GlyphMetrics original_glyph_metrics=nullptr;
bool glyph_metrics(void* font,std::uint32_t code,std::uint32_t next,std::uint8_t* out) {
    const bool found=original_glyph_metrics(font,code,next,out);
    if(!found || !out || code<0x400 || code>0x4FF)return found;
    const auto* glyph=*reinterpret_cast<const std::uint8_t* const*>(out+0x10);
    if(!glyph)return found;
    std::int16_t pre=0,width=0,advance=0;
    std::memcpy(&pre,glyph+0xA,2);std::memcpy(&width,glyph+0xC,2);std::memcpy(&advance,glyph+0xE,2);
    if(width<=0 || (pre<=1 && advance<=width+1))return found;
    std::int16_t out_pre=0,out_advance=0;
    std::memcpy(&out_pre,out+6,2);std::memcpy(&out_advance,out+8,2);
    out_pre=static_cast<std::int16_t>(out_pre-pre);
    out_advance=static_cast<std::int16_t>(out_advance-advance+width);
    std::memcpy(out+6,&out_pre,2);std::memcpy(out+8,&out_advance,2);
    return found;
}
// DirectInput polls of KeyboardDevice/MouseDevice (vtable slot 23): F06DD0
// reads 256 key bytes into device+F0; F074A0 reads DIMOUSESTATE2 into +F0 and
// converts its axes to +108..+113. While a build name is typed (and until all
// keys are released afterwards) the game sees no keys or mouse; SimpleEditBox
// keeps receiving Windows character messages. May run off the engine thread.
using DevicePoll=bool(*)(void*);
DevicePoll original_keyboard_poll=nullptr,original_mouse_poll=nullptr;
bool keyboard_poll(void* device) {
    const bool polled=original_keyboard_poll(device);
    if(device && name_entry && name_entry->input_blocked())
        std::memset(static_cast<std::uint8_t*>(device)+0xF0,0,0x100);
    return polled;
}
bool mouse_poll(void* device) {
    const bool polled=original_mouse_poll(device);
    if(device && name_entry && name_entry->input_blocked()) {
        auto* state=static_cast<std::uint8_t*>(device);
        std::memset(state+0xF0,0,0x14);std::memset(state+0x108,0,0xC);
    }
    return polled;
}
std::wstring trimmed_name(std::wstring text) {
    while(!text.empty() && text.back()==L' ')text.pop_back();
    std::size_t first=0;while(first<text.size() && text[first]==L' ')++first;
    return text.substr(first);
}
// FexCommandSelectDialog step (vtable slot 11) 1D990(dialog,dt,state,input):
// the game itself substitutes a zeroed 0x1C-byte input while a dialog has an
// active child (+60) or +158 is set. The build-name dialog gets the same neutral
// input while its box is open and until keys are released; it keeps drawing.
using DialogStep=void(*)(void*,float,std::uint8_t,void*);
DialogStep original_dialog_step=nullptr;
void dialog_step(void* dialog,float dt,std::uint8_t state,void* input) {
    bool suspend=false;
    {
        std::lock_guard<std::recursive_mutex> lock(engine_mutex);
        suspend=name_entry && name_entry->suspends(dialog);
    }
    alignas(16) std::array<std::uint8_t,0x40> neutral{};
    original_dialog_step(dialog,dt,state,suspend ? neutral.data() : input);
}
// Save the finished box text (profile only). True only when the name changed.
bool save_entered_name() {
    const auto number=std::to_string(name_entry->page()+1);
    const auto text=trimmed_name(name_entry->text());
    bool saved=false;
    if(text.empty())log("Build "+number+" name unchanged: nothing was entered.");
    else if(!native::NativeNameEntry::name_alphabet(text))
        log("Build "+number+" name unchanged: only Latin/Cyrillic letters, digits and spaces are supported.");
    else if(!engine || !engine->initialized() || engine->state().character_id!=name_entry->character())
        log("Build "+number+" name not saved: the character changed during entry.");
    else {
        const auto name=utf8_text(text);
        const auto result=engine->rename_preset(name_entry->page(),name);
        report(result,("Build "+number+" renamed to \""+name+"\" (profile only).").c_str());
        saved=static_cast<bool>(result);
    }
    name_entry->clear();
    return saved;
}
// The name row can only be chosen once its box is closed (input suspended
// before). An empty reference closes this dialog and shows the one beneath;
// returning a new list here stacked windows until DLFixedVector overflowed.
native::NativeJobReference* name_done(void*,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!name_entry)return out;
    if(name_entry->stage()!=native::NativeNameEntry::Stage::Done &&
       name_entry->stage()!=native::NativeNameEntry::Stage::Idle)
        report(name_entry->cancel(),"Unfinished build name box closed.");
    name_entry->clear();
    return out;
}
// Native bonfire dialog "Имя набора N": its only row is where the game's own
// edit box appears (NativeNameEntry::Rect). Enter saves; the runtime closes
// this window (and, after a saved name, the page and the stale list).
native::NativeJobReference* rename_page(void* context,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!native_session_current() || !name_entry || !dialogs)return out;
    const auto* page=static_cast<PageContext*>(context);
    if(!page || page->index>=PresetCount)return out;
    if(!engine || !engine->initialized() || engine->state().character_id!=bone_character) {
        log("Build rename refused: the character profile is not loaded.");return out;
    }
    auto* context_page=const_cast<PageContext*>(page);
    const native::NativeDialogChoice choices[]{{L" ",name_done,context_page}};
    auto config=bone_config;config.selected=0;
    auto result=name_entry->bind(GetCurrentThreadId());
    if(result)result=dialogs->bind(GetCurrentThreadId());
    if(result)result=dialogs->create(bone_style,config,std::wstring(ui_text().name_title)+L" "+std::to_wstring(page->index+1),choices,std::size(choices),*out);
    if(result)result=name_entry->track(native::NativeNameEntry::Window::Name,*out);
    if(result)result=name_entry->begin(page->index,bone_character);
    if(!result && out->pointer)dialogs->release(*out);
    report(result,("Native build name window opened for page "+std::to_string(page->index+1)+".").c_str());
    return out;
}
void finish_name_entry() {
    if(!name_entry)return;
    if(name_entry->update_input_block())log("Game keyboard and mouse input restored after build name entry.");
    {
        static std::string closing_error;
        const auto closed=name_entry->step_closing();
        if(!closed && closed.detail!=closing_error) {closing_error=closed.detail;report(closed,"");}
    }
    name_entry->release_finished();
    {
        static std::size_t abandoned=0;
        if(name_entry->abandoned()!=abandoned) {
            abandoned=name_entry->abandoned();
            log("A build window outlived its bonfire menu; its native job was left undestroyed instead of detaching from a freed owner.");
        }
    }
    using Stage=native::NativeNameEntry::Stage;
    const auto stage=name_entry->stage();
    if(stage!=Stage::WaitRelease && stage!=Stage::Editing)return;
    const auto number=std::to_string(name_entry->page()+1);
    if(!native_session_current()) {report(name_entry->cancel(),("Build "+number+" name box closed: the bonfire menu ended.").c_str());return;}
    bool finished=false;
    auto result=name_entry->tick(finished);
    if(!result)report(result,"");
    else if(stage==Stage::WaitRelease && name_entry->stage()==Stage::Editing)log("Native build name box opened for page "+number+".");
    if(finished) {
        log("Build "+number+" name box finished with "+std::to_string(name_entry->text().size())+" characters.");
        const bool saved=save_entered_name();
        name_entry->close_windows(saved);
        log(saved ? "Closing the name window, build page and stale list; reopen the build list to see the new name."
                  : "Closing the build name window.");
    }
}
native::NativeJobReference* open_equipment(void* context,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!native_session_current() || !equipment_hooks || !equipment_scene || !equipment_draft)return out;
    auto* page=static_cast<PageContext*>(context);
    if(!page || page->index>=PresetCount || equipment_draft->active())return out;
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    auto result=equipment_draft->bind(base,GetCurrentThreadId(),*adapter,equipment_scene.get());
    if(result)result=equipment_scene->bind(GetCurrentThreadId());
    // A sold or dropped item must not lock its page: it can be neither worn nor
    // edited then. Open with that slot empty; closing saves the page as shown.
    const auto& saved=view.state.presets[page->index].equipment;
    Equipment available{};std::size_t missing=0;
    if(result)result=available_equipment(*adapter,view.character.character_id,saved,available,missing);
    if(result)result=equipment_draft->begin(view.character.character_id,page->index,available);
    if(result)result=equipment_scene->open(bone_origin,*out);
    if(!result) {
        report(result,"Native equipment editor opened.");
        dialogs->release(*out);equipment_draft->close();equipment_scene->close();return out;
    }
    editor_seen=false;log("Native equipment editor requested for page "+std::to_string(page->index+1));
    if(missing) {
        std::string slots;
        for(std::size_t slot=0;slot<EquipmentCount;++slot)
            if(saved[slot]!=available[slot])
                slots+=" slot="+std::to_string(slot)+"/index="+std::to_string(saved[slot].instance_id-1)+"/id="+std::to_string(saved[slot].item_id);
        log("Build "+std::to_string(page->index+1)+": "+std::to_string(missing)+
            " unavailable item(s) shown as empty slots and dropped when the page is saved:"+slots);
    }
    return out;
}
// The build list is beneath this page: an empty reference closes the page and
// shows it again. Opening a new list here stacked windows on every round trip.
native::NativeJobReference* back_to_pages(void*,native::NativeJobReference* out) {
    out->pointer=0;return out;
}
// Clear is offered only for an inactive page: the active one is on the actor.
bool clear_offered(std::size_t index) {
    return engine && engine->initialized() && engine->state().character_id==bone_character &&
        index<PresetCount && index!=engine->state().active_index;
}
// Confirmation rows. Both return an empty reference, which closes this window
// and shows the build page beneath (no stacked windows).
native::NativeJobReference* clear_cancelled(void*,native::NativeJobReference* out) {
    out->pointer=0;return out;
}
native::NativeJobReference* clear_confirmed(void* context,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto* page=static_cast<PageContext*>(context);
    if(!page || page->index>=PresetCount)return out;
    const auto number=std::to_string(page->index+1);
    if(!native_session_current() || !clear_offered(page->index)) {
        log("Build "+number+" not cleared: it is active or the character profile is not loaded.");return out;
    }
    report(engine->clear_preset(page->index),
           ("Build "+number+" cleared (profile only): gear and spells removed; stats and name kept.").c_str());
    return out;
}
// Native bonfire dialog "Очистить набор N?" over the build page; "Нет" is selected first.
native::NativeJobReference* clear_page(void* context,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!native_session_current() || !dialogs)return out;
    auto* page=static_cast<PageContext*>(context);
    if(!page || !clear_offered(page->index))return out;
    const native::NativeDialogChoice choices[]{
        {ui_text().clear_yes,clear_confirmed,page},
        {ui_text().clear_no,clear_cancelled,nullptr}};
    auto config=bone_config;config.selected=1;
    const auto title=std::wstring(ui_text().clear_title)+L" "+std::to_wstring(page->index+1)+L"?";
    report(dialogs->create(bone_style,config,title,choices,std::size(choices),*out),
           ("Build "+std::to_string(page->index+1)+" clear confirmation opened.").c_str());
    return out;
}
native::NativeJobReference* page_selected(void* context,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!native_session_current())return out;
    auto* page=static_cast<PageContext*>(context);
    if(!page || page->index>=PresetCount)return out;
    log("Native build page selected: "+std::to_string(page->index+1));
    const auto label=page_caption(page->index);
    std::vector<native::NativeDialogChoice> choices{
        {ui_text().equipment,open_equipment,page},
        {ui_text().rename,rename_page,page}};
    if(clear_offered(page->index))choices.push_back({ui_text().clear,clear_page,page});
    choices.push_back({ui_text().back,back_to_pages,nullptr});
    auto result=dialogs->create(bone_style,bone_config,label,choices.data(),choices.size(),*out);
    if(result && name_entry) {
        const auto tracked=name_entry->track(native::NativeNameEntry::Window::Page,*out);
        if(!tracked)report(tracked,"");
    }
    report(result,"Native build page opened.");
    return out;
}
// The character was levelled or re-equipped while the mod was not running. The
// build list first asks, with "No" selected. "Yes" only queues the exact image;
// refresh() applies it outside every native menu.
OfflineChanges offline_offer,offline_confirmed;
std::uint64_t offline_declined_revision=0;
GameSnapshot offline_declined;
native::NativeJobReference* offline_accepted(void*,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!native_session_current() || offline_offer.preset>=PresetCount)return out;
    offline_confirmed=offline_offer;offline_offer={};
    log("Play without the mod confirmed by the player; it is taken over after the bonfire menu closes.");
    return out;
}
native::NativeJobReference* offline_rejected(void*,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    offline_declined_revision=offline_offer.revision;offline_declined=offline_offer.observed;offline_offer={};
    log("Play without the mod was declined; builds stay blocked until it is taken over.");
    return out;
}
bool offer_offline_changes(native::NativeJobReference* out) {
    OfflineChanges changes;
    if(!shared_levels_live || !engine || !engine->initialized() || !dialogs ||
       offline_confirmed.preset<PresetCount || !engine->quote_offline_changes(changes))return false;
    if(changes.revision==offline_declined_revision && changes.observed==offline_declined)return false;
    const auto& text=ui_text();
    const auto detail=changes.stat_points ?
        std::wstring(text.offline_stats)+std::to_wstring(changes.stat_points)+L", "+text.offline_level+std::to_wstring(changes.new_levels) :
        std::wstring(text.offline_gear);
    const native::NativeDialogChoice choices[]{
        {std::wstring(text.clear_yes)+L" ("+detail+L")",offline_accepted,nullptr},
        {text.clear_no,offline_rejected,nullptr}};
    auto config=bone_config;config.selected=1;
    const auto result=dialogs->create(bone_style,config,text.offline_title,choices,std::size(choices),*out);
    report(result,("Play without the mod found for build "+std::to_string(changes.preset+1)+": stats +"+
        std::to_string(changes.stat_points)+", shared level +"+std::to_string(changes.new_levels)+
        (changes.gear_changed ? ", gear changed" : "")+"; asking the player.").c_str());
    if(result)offline_offer=changes;
    return static_cast<bool>(result);
}
native::NativeJobReference* show_pages(void*,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!native_session_current())return out;
    if(offer_offline_changes(out))return out;
    if(equipment_scene && (!equipment_draft || !equipment_draft->active())) {
        auto prepared=equipment_scene->bind(GetCurrentThreadId());
        if(prepared)prepared=equipment_scene->prepare(bone_origin);
        report(prepared,"Native equipment resources requested for the bonfire pages.");
    }
    std::array<native::NativeDialogChoice,PresetCount> choices;
    for(std::size_t i=0;i<PresetCount;++i)
        choices[i]={page_caption(i),page_selected,&pages[i]};
    auto result=dialogs->create(bone_style,bone_config,ui_text().list_title,choices.data(),choices.size(),*out);
    if(result && name_entry && name_entry->bind(GetCurrentThreadId())) {
        const auto tracked=name_entry->track(native::NativeNameEntry::Window::List,*out);
        if(!tracked)report(tracked,"");
    }
    report(result,"Five native build pages opened.");
    return out;
}
native::NativeJobReference* bonfire_selected(std::uintptr_t origin,native::NativeJobReference* out,void*) {
    out->pointer=0;
    if(origin!=bone_origin)return out;
    return show_pages(nullptr,out);
}
native::NativeJobReference* bonfire_build(void* source,native::NativeJobReference* out,std::int32_t id) {
    bool entered=false;
    {
        std::lock_guard<std::recursive_mutex> lock(engine_mutex);
        if(adapter && bonfire && dialogs && adapter->on_engine_thread() && dialogs->bind(GetCurrentThreadId())) {
            bonfire->set_entry_caption(ui_text().bonfire_entry);
            entered=bonfire->enter_source(reinterpret_cast<std::uintptr_t>(source),id,bonfire_selected,nullptr,GetCurrentThreadId());
        }
    }
    struct Leave { bool entered;~Leave(){if(entered && bonfire)bonfire->leave_source();} } leave{entered};
    return original_bonfire_build(source,out,id);
}
native::NativeJobReference* command_finish(void* builder,native::NativeJobReference* out) {
    {
        std::lock_guard<std::recursive_mutex> lock(engine_mutex);
        if(bonfire && bonfire->scoped() && adapter && adapter->on_engine_thread()) {
            bone_origin=bonfire->origin_operator();
            bone_style=pointer(reinterpret_cast<std::uintptr_t>(builder)+8);
            SIZE_T copied=0;
            if(ReadProcessMemory(GetCurrentProcess(),static_cast<const std::uint8_t*>(builder)+0x8A0,
                &bone_config,sizeof(bone_config),&copied) && copied==sizeof(bone_config)) {
                bone_config.selected=0;bone_character=view.character.character_id;
                report(bonfire->before_finish(builder),"Production bonfire entry added.");
            } else log("Production bonfire config unavailable; extra entry disabled.");
        }
    }
    return original_command_finish(builder,out);
}

bool attach_equipment_top(std::uintptr_t group) {
    if(!adapter || !adapter->on_engine_thread() || !equipment_draft || !equipment_draft->active() ||
       !equipment_scene || !equipment_scene->owns_top(group))return false;
    if(!equipment_draft->owns_top(group)) {
        auto result=equipment_draft->attach_top(group,equipment_scene->parent_stack(),equipment_scene->execution_job());
        if(!result) {report(result,"Native equipment owner attached.");return false;}
        editor_seen=true;log("Native equipment grid attached to its bonfire execution job.");
    }
    return true;
}
struct ProjectionScope {
    bool entered=false;
    ~ProjectionScope(){if(entered && equipment_draft)equipment_draft->leave_projection();}
};
bool private_equipment_top(std::uintptr_t group) {
    // The native dispatcher can deliver its previous-active frame after the
    // draft closed. The provider reservation survives until safe retirement.
    return group && equipment_scene &&
        group==equipment_scene->expected_top();
}
bool equipment_frame_ready(std::uintptr_t group) {
    const bool ready=equipment_scene && equipment_scene->top_graphics_ready(group);
    if(ready!=!equipment_input_suspended) {
        equipment_input_suspended=!ready;
        log(ready ? "Native equipment input resumed after graphics recreation." :
                    "Native equipment input paused during picker graphics cleanup; native job tick continues.");
    }
    return ready;
}
native::NativeJobReference* picker_job_factory(native::NativeJobReference* out,void* stack,
                                              std::int32_t slot,void* warehouse) {
    auto* result=original_picker_job_factory(out,stack,slot,warehouse);
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(result==out && out && out->pointer && adapter && adapter->on_engine_thread() &&
       equipment_scene && equipment_draft && equipment_draft->active() &&
       equipment_scene->owns_top(equipment_scene->expected_top()) &&
       reinterpret_cast<std::uintptr_t>(stack)==equipment_scene->expected_top()+0x58) {
        const auto tracked=equipment_scene->track_picker_job(out->pointer,
            reinterpret_cast<std::uintptr_t>(stack),reinterpret_cast<std::uintptr_t>(warehouse),slot);
        report(tracked,"Owned native item-picker job retained for transition diagnostics.");
        if(tracked) {
            reported_picker_job=recovered_picker_job=0;
            picker_recovery_error.clear();
            // Factory construction has not Run its cleanup child yet. Record
            // the provider's existing bundle so terminal telemetry can tell
            // an incomplete initial parse from a later transition change.
            const auto handle=pointer(equipment_scene->operator_owner()+0x38);
            const auto begin=pointer(handle+0xf0),end=pointer(handle+0xf8);
            std::uint32_t resource_state=0;SIZE_T copied=0;
            const bool readable=handle && ReadProcessMemory(GetCurrentProcess(),
                reinterpret_cast<void*>(handle+0x34),&resource_state,sizeof resource_state,&copied) &&
                copied==sizeof resource_state;
            char message[256]{};
            std::snprintf(message,sizeof message,
                "Native picker before cleanup: provider_handle=%p readable=%d state=%u count=%llu entry2=%p",
                reinterpret_cast<void*>(handle),readable,resource_state,
                static_cast<unsigned long long>(begin && end>=begin && (end-begin)%8==0 ? (end-begin)/8 : 0),
                reinterpret_cast<void*>(begin && end>=begin+24 ? pointer(begin+16) : 0));
            log(message);
        }
    }
    return result;
}
void equipment_step(void* group,float dt,std::uint8_t state,void* input) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);ProjectionScope scope;
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    const bool owned=private_equipment_top(address);
    // Native virtual+10 advances the nested job separately. Do not run Top's
    // mouse/input/slot refresh while 998A0 has freed its borrowed widgets.
    if(owned && (!equipment_draft || !equipment_draft->active() || !equipment_frame_ready(address)))return;
    const bool was_attached=equipment_draft && equipment_draft->owns_top(address);
    if(attach_equipment_top(address))
        scope.entered=static_cast<bool>(equipment_draft->enter_projection(address));
    if(owned && !scope.entered)return;
    original_equipment_step(group,dt,state,input);
    if(scope.entered && !was_attached && equipment_scene->top_graphics_ready(address)) {
        // Native 96DC0 already refreshed the slots in its usual order. Only
        // repaint the first description after that pass; never pre-refresh.
        original_description(group);
        log("Native equipment slots and description updated under the attached draft projection.");
    }
}
void shared_step(void* group,float dt,std::uint8_t state,void* input) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);ProjectionScope scope;
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    // TopStep's mouse action precedes this call; recheck at this boundary too.
    if(private_equipment_top(address) && (!equipment_draft || !equipment_draft->active() ||
        !equipment_frame_ready(address)))return;
    if(equipment_draft && equipment_draft->active() && equipment_scene && equipment_scene->owns_picker(address)) {
        static std::string picker_scope_error;
        const bool was_attached=equipment_draft->owns_picker(address);
        auto result=equipment_draft->attach_picker(address);
        if(result)result=equipment_draft->enter_picker_projection(address);
        scope.entered=static_cast<bool>(result);
        if(!scope.entered) {
            if(result.detail!=picker_scope_error) {
                picker_scope_error=result.detail;
                report(result,"Native item picker projection entered.");
            }
            return;
        }
        picker_scope_error.clear();
        if(!was_attached)log("Native composite item picker attached to the equipment draft.");
    }
    original_shared_step(group,dt,state,input);
}
void equipment_description(void* group) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);ProjectionScope scope;
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    if(private_equipment_top(address) && (!equipment_draft || !equipment_draft->active() ||
        !equipment_scene->top_graphics_ready(address)))return;
    if(attach_equipment_top(reinterpret_cast<std::uintptr_t>(group)))
        scope.entered=static_cast<bool>(equipment_draft->enter_projection(reinterpret_cast<std::uintptr_t>(group)));
    if(private_equipment_top(address) && !scope.entered)return;
    original_description(group);
}
nativeui::FeItemData* equipped_item(void* object,nativeui::FeItemData* output,std::int32_t slot) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(equipment_draft) {
        const auto intercepted=equipment_draft->project(slot,output);
        if(intercepted.handled)return output;
    }
    return original_equipped_item(object,output,slot);
}
bool equip_item(void* object,std::int32_t slot,const nativeui::FeItemData* selected) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(equipment_draft) {
        const auto intercepted=equipment_draft->intercept_equip(slot,selected);
        if(intercepted.handled) {
            report(intercepted.result,"Owned item selected in the equipment draft; actor unchanged.");
            return intercepted.accepted;
        }
    }
    const auto accepted=original_equip_item(object,slot,selected);
    if(accepted)mark_native_equipment_edit();
    return accepted;
}
void picker_confirm(void* group) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!equipment_draft || !equipment_draft->active()) {
        original_picker_confirm(group);return;
    }
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    // A draft must never queue 8E200's actor equipment jobs. At a bonfire
    // those jobs can become no-ops before they reach our downstream callback.
    if(pending_picker_close.picker)return;
    native::NativeEquipmentScene::PickerJobSnapshot transition{};
    // Native 46C50 treats only 2/3 as terminal. A live middle sequence remains
    // state0 while its cursor2 dynamic group is open (observed in game).
    if(!adapter || !adapter->on_engine_thread() || !equipment_scene ||
       !equipment_scene->owns_picker(address) ||
       !equipment_scene->picker_job_snapshot(transition) || transition.state>=2 ||
       transition.picker_group!=address || transition.current_child!=2) {
        char refused[240]{};
        std::snprintf(refused,sizeof refused,
            "Draft picker confirmation refused: picker=%p job=%p job_group=%p state=%u cursor=%u",
            group,reinterpret_cast<void*>(transition.job),reinterpret_cast<void*>(transition.picker_group),
            transition.state,transition.current_child);
        log(refused);return;
    }
    std::int32_t slot=-1;nativeui::FeItemData selected{};
    auto result=equipment_draft->read_picker_selection(address,slot,selected);
    char message[224]{};
    std::snprintf(message,sizeof message,
        "Draft picker confirm: slot=%d source=%u index=%u type=%u row_valid=%d",
        slot,static_cast<unsigned>(selected.source),static_cast<unsigned>(selected.inventory_index),
        static_cast<unsigned>(selected.type),static_cast<bool>(result));
    log(message);
    if(!result) {report(result,"Draft picker row resolved.");return;}
    const auto intercepted=equipment_draft->intercept_equip(slot,&selected);
    report(intercepted.result,"Owned item selected directly in the equipment draft; actor unchanged.");
    if(intercepted.handled && intercepted.accepted)
        pending_picker_close={address,transition.job,equipment_draft->generation()};
}
void finish_picker_confirmation() {
    if(!pending_picker_close.picker)return;
    const auto pending=pending_picker_close;pending_picker_close={};
    native::NativeEquipmentScene::PickerJobSnapshot transition{};
    if(!equipment_draft || !equipment_draft->active() ||
       equipment_draft->generation()!=pending.generation ||
       !equipment_scene || !equipment_scene->owns_picker(pending.picker) ||
       !equipment_scene->picker_job_snapshot(transition) || transition.job!=pending.job ||
       transition.state>=2 || transition.current_child!=2 || transition.picker_group!=pending.picker) {
        log("Deferred picker close discarded: its draft or native job changed.");return;
    }
    report(equipment_draft->close_confirmed_picker(pending.picker),
        "Confirmed draft picker closed through its native lifecycle; grid restoration pending.");
}
bool clear_item(void* object,std::int32_t slot) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(equipment_draft) {
        const auto intercepted=equipment_draft->clear(slot);
        if(intercepted.handled) {
            report(intercepted.result,"Equipment draft slot cleared; actor unchanged.");
            return intercepted.accepted;
        }
    }
    const auto accepted=original_clear_item(object,slot);
    if(accepted)mark_native_equipment_edit();
    return accepted;
}
bool can_remove_selected(void* group) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    if(private_equipment_top(address)) {
        if(!equipment_draft || !equipment_draft->owns_top(address))return false;
        const auto intercepted=equipment_draft->can_clear_selected(address);
        return intercepted.handled && intercepted.accepted;
    }
    return original_can_remove_selected(group);
}
void remove_selected(void* group) {
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    if(private_equipment_top(address)) {
        // Never enter 93BC0/96D80's actor permission/removal route for a draft.
        // The native context menu already dispatches this exact Top virtual.
        if(!equipment_draft || !equipment_draft->owns_top(address) || pending_picker_close.picker) {
            log("Draft Remove refused: its native equipment session is not ready.");return;
        }
        const auto intercepted=equipment_draft->clear_selected(address);
        if(intercepted.handled)
            report(intercepted.result,"Selected equipment draft slot cleared directly; actor unchanged.");
        return;
    }
    original_remove_selected(group);
    mark_native_equipment_edit();
}
void finish_picker_transition() {
    if(!equipment_scene || !equipment_scene->has_tracked_picker_job())return;
    native::NativeEquipmentScene::PickerJobSnapshot transition{};
    if(!equipment_scene->picker_job_snapshot(transition) || transition.state<2)return;
    if(reported_picker_job!=transition.job) {
        reported_picker_job=transition.job;
        char message[768]{};
        std::snprintf(message,sizeof message,
            "Native picker terminal job=%p state=%u refs=%d cursor=%u/%llu slot=%d "
            "children=%u,%u,%u resource_kind=%u index=%u style=%u "
            "handle=%p handle_readable=%d state=%u archive_readable=%d count=%llu entry=%p "
            "secondary=%p readable=%d state=%u",
            reinterpret_cast<void*>(transition.job),transition.state,transition.refs,
            transition.current_child,static_cast<unsigned long long>(transition.child_count),transition.slot,
            transition.child_states[0],transition.child_states[1],transition.child_states[2],
            transition.resource_kind,transition.resource_index,transition.loading_style,
            reinterpret_cast<void*>(transition.handle),transition.handle_readable,transition.handle_state,
            transition.archive_readable,static_cast<unsigned long long>(transition.archive_count),
            reinterpret_cast<void*>(transition.archive_entry),reinterpret_cast<void*>(transition.secondary_handle),
            transition.secondary_readable,transition.secondary_state);
        log(message);
    }
    if(transition.state==3 && equipment_scene->picker_recovery_ready() &&
       recovered_picker_job!=transition.job && equipment_draft && equipment_draft->active()) {
        ProjectionScope scope;
        const auto top=equipment_scene->expected_top();
        auto result=equipment_draft->enter_recovery_projection(top);
        if(result) {
            recovered_picker_job=transition.job;picker_recovery_error.clear();
            scope.entered=true;
            // Exactly the native 943C0 callback omitted when a sequence's
            // earlier child fails. Ownership, failure and idle refs are all
            // proven before recreating the original graphics on this thread.
            using Activate=void(*)(void*);
            const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
            reinterpret_cast<Activate>(base+0x1060b0)(reinterpret_cast<void*>(top));
            if(equipment_scene->top_graphics_ready(top))
                log("Native equipment grid restored after a confirmed failed item-picker job; draft preserved.");
            else log("Native equipment recovery did not produce valid graphics; input remains paused.");
        } else {
            if(result.detail!=picker_recovery_error) {
                picker_recovery_error=result.detail;
                report(result,"Native equipment recovery projection entered.");
            }
            // Validation did not mutate native UI. Keep the evidence for a
            // later valid frame; retirement releases it if the session ends.
            return;
        }
    }
    const auto released=equipment_scene->release_picker_job();
    if(!released)report(released,"Owned native item-picker diagnostic reference released.");
}
void finish_equipment_editor() {
    if(!equipment_draft || !equipment_draft->active() || !equipment_scene)return;
    const bool current=native_session_current();
    if(current && ((!editor_seen && !equipment_scene->completed()) ||
       equipment_scene->owns_top(equipment_scene->expected_top()) || equipment_scene->pending()))return;
    if(current && editor_seen) {
        const auto page=equipment_draft->preset();
        if(draft_only() && diagnostic_initialized) {
            diagnostic_state.presets[page].equipment=equipment_draft->equipment();
            diagnostic_state.presets[page].configured=true;++diagnostic_state.revision;
            log("Equipment page kept in diagnostic memory: "+std::to_string(page+1));
        } else if(engine && engine->initialized()) {
            const auto result=engine->save_preset(page,engine->state().presets[page].name,equipment_draft->equipment());
            report(result,"Equipment page saved; actor unchanged.");
            if(result) {
                equipment_draft->acknowledge_saved();
                // The newer explicit draft wins over an older ordinary edit.
                if(page==engine->state().active_index)native_equipment_edit={};
            }
        }
    } else log("Equipment editor closed after its bonfire session ended.");
    equipment_draft->close();equipment_scene->close();editor_seen=false;equipment_input_suspended=false;
}

native::NativeJobReference* herald_page_selected(void* context,native::NativeJobReference* out) {
    out->pointer=0;std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto* page=static_cast<PageContext*>(context);
    if(!page || page->index>=PresetCount || !held_herald_job.pointer || !herald_scene || !herald_scene->pending())return out;
    herald_page=page->index;*out=held_herald_job;held_herald_job.pointer=0;
    log("Native Herald page selected: "+std::to_string(herald_page+1));return out;
}
native::NativeJobReference* level_request(void* warehouse,native::NativeJobReference* out,std::uint8_t content) {
    auto* result=original_level_request(warehouse,out,content);
    if(shared_levels || equipment_swaps)return result; // Shared mode seeds the original current group directly, without a selector.
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(content!=25 || result!=out || !out || !out->pointer || !adapter || !adapter->on_engine_thread() ||
       !view.initialized || !dialogs || !herald_scene)return result;
    if(held_herald_job.pointer) {herald_scene->close();dialogs->release(held_herald_job);}
    if(herald && herald->group())herald->close();
    auto captured=herald_scene->bind(GetCurrentThreadId());
    if(captured)captured=herald_scene->capture_job(reinterpret_cast<std::uintptr_t>(warehouse),*out);
    if(!captured) {report(captured,"Original normal Herald request captured.");return result;}
    std::array<native::NativeDialogChoice,PresetCount> choices;
    for(std::size_t i=0;i<PresetCount;++i)choices[i]={page_caption(i),herald_page_selected,&pages[i]};
    native::NativeJobReference selector;native::NativeDialogConfig config{};
    auto created=dialogs->bind(GetCurrentThreadId());
    if(created)created=dialogs->create(herald_scene->style(),config,ui_text().herald_selector,choices.data(),choices.size(),selector);
    if(created) {held_herald_job=*out;*out=selector;log("Five native Herald choices opened.");}
    else {report(created,"Native Herald selector opened.");dialogs->release(selector);herald_scene->close();}
    return result;
}
void herald_step(void* group,float dt,std::uint8_t state,void* input) {
    if(shared_levels) {
        std::lock_guard<std::recursive_mutex> lock(engine_mutex);
        const auto address=reinterpret_cast<std::uintptr_t>(group);
        if(adapter && adapter->on_engine_thread() && herald && view.progression_initialized &&
           address==adapter->level_up_group()) {
            if(herald->group() && !herald->owns(address))herald->close();
            if(!herald->group()) {
                GameSnapshot current;ds2build::Context context;
                auto result=adapter->read(current,context);
                if(result)result=herald->seed(address,view.state,view.state.active_index,current,true,shared_levels_live,true);
                static std::string last_error;
                if(result || result.detail!=last_error) {
                    last_error=result ? std::string{} : result.detail;
                    report(result,"Native Herald seeded for the active build; free existing points and quoted shared purchases.");
                }
            }
        }
        if(herald && herald->owns(address) && !herald->mouse_regions_ready()) {
            const auto result=herald->prepare_mouse_regions();
            static std::string last_mouse_error;
            if(result || result.detail!=last_mouse_error) {
                last_mouse_error=result ? std::string{} : result.detail;
                report(result,"Native Herald mouse regions initialized at the end of their native idle animation.");
            }
        }
        std::array<std::uint32_t,7> clicked_input{};
        void* forwarded_input=input;
        if(input && herald && herald->owns(address)) {
            std::memcpy(clicked_input.data(),input,sizeof clicked_input);
            // A stationary click must hit-test its row too, especially after
            // keyboard navigation. CD470 normally does that only on mouse
            // movement, before it dispatches the selected row's arrows.
            if(clicked_input[1]&0x2000) {
                clicked_input[2]|=0x10000;
                forwarded_input=clicked_input.data();
            }
        }
        original_herald_step(group,dt,state,forwarded_input);
        if(adapter && adapter->on_engine_thread() && herald && herald->owns(address)) {
            GameSnapshot current;ds2build::Context context;
            if(adapter->read(current,context)) {
                auto result=herald->refresh_purchase(current);
                if(result)result=herald->render_balances(current);
                static std::string last_refresh_error;
                if(!result && result.detail!=last_refresh_error) {last_refresh_error=result.detail;report(result,"Herald quote refreshed.");}
                else if(result)last_refresh_error.clear();
            }
        }
        return;
    }
    if(equipment_swaps) {original_herald_step(group,dt,state,input);return;}
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    if(adapter && adapter->on_engine_thread() && herald && herald_scene && view.initialized && herald_scene->owns_group(address)) {
        if(herald->group() && !herald->owns(address))herald->close();
        if(!herald->group()) {
            GameSnapshot current;ds2build::Context context;
            auto result=adapter->read(current,context);
            if(result)result=herald->seed(address,view.state,herald_page,current);
            report(result,"Native Herald draft seeded; character unchanged.");
        }
    }
    original_herald_step(group,dt,state,input);
}
// "Статус игрока" (FeGroupInGameMenuStatusStatus, vtable 10B5728, step slot 11
// A0E10) prints the actor SL, which stays the shared pricing level (e.g. 120).
// Its stats are already the active build's. After each native step the level
// text (FLO 1EAC6D/1EAC45/5F5C4EA under group+8's scene) shows the active
// build's level instead, exactly as the Herald header computes it. Display only.
using StatusStep=void(*)(void*,float,std::uint8_t,void*);
StatusStep original_status_step=nullptr;
nativeui::Components status_captions;
bool status_captions_bound=false;
Result show_build_level(std::uintptr_t group) {
    if(!shared_levels || !engine || !engine->initialized() || !adapter || !adapter->on_engine_thread())
        return Result::success();
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if(pointer(group)!=base+0x10B5728)return Result::failure(Error::AdapterFailure,"Status step group is not FeGroupInGameMenuStatusStatus");
    GameSnapshot current;ds2build::Context context;
    if(!adapter->read(current,context) || current.character_id!=engine->state().character_id)return Result::success();
    const auto& state=engine->state();
    const auto page=state.active_index;
    if(page>=PresetCount)return Result::success();
    const auto level=nativeui::allocation_level(preset_base_level(state,page),state.presets[page].allocated);
    if(level<1 || level>999)return Result::failure(Error::InvalidState,"Active build level is outside the status display range");
    if(!status_captions_bound) {
        auto bound=status_captions.bind(base,GetCurrentThreadId());if(!bound)return bound;
        status_captions_bound=true;
    }
    std::uintptr_t container=0;
    auto result=status_captions.find(pointer(group+8),{0x1EAC6D,0x1EAC45,0x5F5C4EA},container);
    if(!result)return result;
    const auto text=pointer(container+0x38);
    if(pointer(container)!=base+0x11DDFA8 || !text || pointer(text)!=base+0x11DE698 || pointer(text+0x28))
        return Result::failure(Error::AdapterFailure,"Status level caption is not its single native text child");
    const auto caption=std::to_wstring(level);
    std::array<wchar_t,16> displayed{};SIZE_T copied=0;
    const auto source=pointer(text+0x50);
    // Only rewrite when the native refresh changed it: no per-frame relayout.
    if(source && ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(source),displayed.data(),
                                   (caption.size()+1)*sizeof(wchar_t),&copied) &&
       std::equal(caption.begin(),caption.end(),displayed.begin()) && !displayed[caption.size()])return Result::success();
    return status_captions.set_text(text,caption);
}
void status_step(void* group,float dt,std::uint8_t state,void* input) {
    original_status_step(group,dt,state,input);
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    static std::string last_error;
    const auto result=show_build_level(reinterpret_cast<std::uintptr_t>(group));
    if(!result && result.detail!=last_error) {last_error=result.detail;report(result,"");}
    else if(result)last_error.clear();
}
// Title "Список данных": FeSceneTitleDataList::Update F30C0(scene,dt), vtable
// 10BC810 slot 4, runs every frame while the save list is shown. scene+8 is its
// FeLayoutSceneLinked tree. Each save card (FLO element 1038D84) has the name in
// 1038D90 and the level in 1038D92. After the native update the level text
// lists every build's level in page order, read-only from the character's
// shared profile (matched by the same name FNV64 as the runtime character key).
using SceneUpdate=void(*)(void*,float);
SceneUpdate original_title_list_update=nullptr;
nativeui::Components title_captions;
bool title_captions_bound=false;
struct TitleCardLevels { std::wstring caption; ULONGLONG read_at=0; };
std::map<std::uint64_t,TitleCardLevels> title_card_levels;
template<class T> bool read_value(std::uintptr_t address,T& value) {
    SIZE_T copied=0;
    return address && ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),&value,sizeof value,&copied) && copied==sizeof value;
}
struct TitleCard { std::uintptr_t name=0,label=0,level=0; };
// Bounded read-only walk with the FE lookup rules (B6A130 element with id,
// B6B820 plain group, B6BEC0 alias table); text widgets have vtable 11DE698.
void collect_title_cards(std::uintptr_t base,std::uintptr_t node,int card,int field,int depth,
                         std::vector<TitleCard>& cards,std::size_t& visited) {
    if(!node || depth>40 || ++visited>8192)return;
    std::uintptr_t vtable=0,method=0;
    if(!read_value(node,vtable) || vtable<base || vtable>=base+0x2000000)return;
    if(vtable==base+0x11DE698) {
        if(card>=0 && static_cast<std::size_t>(card)<cards.size()) {
            if(field==1 && !cards[card].name)cards[card].name=node;
            if(field==2 && !cards[card].level)cards[card].level=node;
            if(field==3 && !cards[card].label)cards[card].label=node;
        }
        return;
    }
    if(!read_value(vtable+0x190,method))return;
    method-=base;
    const auto children=[&](int next_card,int next_field) {
        std::uintptr_t child=0;std::size_t siblings=0;
        if(!read_value(node+0x38,child))return;
        while(child && ++siblings<1024) {
            collect_title_cards(base,child,next_card,next_field,depth+1,cards,visited);
            if(!read_value(child+0x28,child))break;
        }
    };
    if(method==0xB6A130) {
        std::uintptr_t info=0;std::uint32_t id=0;
        if(!read_value(node+0x48,info) || !read_value(info+0x1C,id))return;
        if(id==0x1038D84) {cards.push_back({});children(static_cast<int>(cards.size())-1,0);return;}
        children(card,id==0x1038D90 ? 1 : id==0x1038D92 ? 2 : id==0x1038D91 ? 3 : field);
    } else if(method==0xB6B820) {
        children(card,field);
    } else if(method==0xB6BEC0) {
        std::uint16_t count=0;std::uintptr_t table=0;
        if(!read_value(node+0x66,count) || !read_value(node+0x70,table) || !table)return;
        for(std::uint16_t i=0;i<count && i<512;++i) {
            std::uintptr_t entry=0;
            if(read_value(table+i*16u,entry))collect_title_cards(base,entry,card,field,depth+1,cards,visited);
        }
    } else {
        std::uintptr_t child=0,child_vtable=0;
        if(read_value(node+0x38,child) && read_value(child,child_vtable) && child_vtable==base+0x11DE698)
            collect_title_cards(base,child,card,field,depth+1,cards,visited);
    }
}
std::wstring read_caption(std::uintptr_t text) {
    std::uintptr_t source=0;std::array<wchar_t,64> buffer{};SIZE_T copied=0;
    if(!read_value(text+0x50,source) || !source ||
       !ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(source),buffer.data(),sizeof buffer-sizeof(wchar_t),&copied))return {};
    return std::wstring(buffer.data());
}
// Same key as NativeAdapter::read: FNV-1a64 over the 64-byte UTF-16 name buffer.
std::uint64_t name_key(const std::wstring& name) {
    std::array<std::uint8_t,64> bytes{};
    for(std::size_t i=0;i<name.size() && i<32;++i) {
        bytes[i*2]=static_cast<std::uint8_t>(name[i]&0xFF);bytes[i*2+1]=static_cast<std::uint8_t>(name[i]>>8);
    }
    std::uint64_t hash=14695981039346656037ull;
    for(auto byte:bytes){hash^=byte;hash*=1099511628211ull;}
    return hash;
}
std::wstring profile_levels_caption(std::uint64_t key) {
    const auto now=GetTickCount64();
    auto& cached=title_card_levels[key];
    if(cached.read_at && now-cached.read_at<3000)return cached.caption;
    cached.read_at=now;cached.caption.clear();
    char suffix[32]{};std::snprintf(suffix,sizeof suffix,"-%llx.builds",static_cast<unsigned long long>(key));
    const auto suffix_size=std::strlen(suffix);
    std::filesystem::path match;std::size_t matches=0;std::error_code ec;
    for(const auto& entry:std::filesystem::directory_iterator(data_folder/L"shared-level-profiles",ec)) {
        const auto file=entry.path().filename().string();
        if(file.rfind("slot-",0)==0 && file.size()>suffix_size &&
           file.compare(file.size()-suffix_size,suffix_size,suffix)==0) {match=entry.path();++matches;}
    }
    if(matches!=1)return {};
    State state;
    if(!read_state_file(match,state,SwapMode::SharedLevels))return {};
    std::wstring caption;
    for(std::size_t page=0;page<PresetCount;++page) {
        const auto level=nativeui::allocation_level(preset_base_level(state,page),state.presets[page].allocated);
        if(level<1 || level>999)return {};
        // The right-aligned level field is narrow (~180 px at 1280x720): spaced
        // separators wrapped onto a second line and over the label.
        if(page)caption+=L"/";
        caption+=std::to_wstring(level);
    }
    cached.caption=caption;
    return caption;
}
Result show_title_build_levels(std::uintptr_t scene) {
    if(!shared_levels_live)return Result::success();
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    std::uintptr_t vtable=0,layout=0;
    if(!read_value(scene,vtable) || vtable!=base+0x10BC810)return Result::failure(Error::AdapterFailure,"Title list update is not FeSceneTitleDataList");
    if(!read_value(scene+8,layout) || !layout)return Result::success();
    std::uintptr_t layout_vtable=0,control=0,root=0;
    if(!read_value(layout,layout_vtable) || layout_vtable!=base+0x11D6420 || !read_value(layout+0x28,control) ||
       !read_value(control+0x30,root) || !root)return Result::success();
    std::vector<TitleCard> cards;std::size_t visited=0;
    collect_title_cards(base,root,-1,0,0,cards,visited);
    for(const auto& card:cards) {
        if(!card.name || !card.level)continue;
        const auto name=read_caption(card.name);
        if(name.empty() || name.size()>32)continue;
        const auto caption=profile_levels_caption(name_key(name));
        if(caption.empty())continue;
        if(!title_captions_bound) {
            auto bound=title_captions.bind(base,GetCurrentThreadId());if(!bound)return bound;
            title_captions_bound=true;
        }
        // Short label, as in the status screen, so the level list cannot overlap it.
        const std::wstring label=ui_text().level_short;
        if(card.label && read_caption(card.label)!=label) {
            auto result=title_captions.set_text(card.label,label);if(!result)return result;
        }
        if(read_caption(card.level)!=caption) {
            auto result=title_captions.set_text(card.level,caption);if(!result)return result;
        }
    }
    return Result::success();
}
void title_list_update(void* scene,float dt) {
    original_title_list_update(scene,dt);
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    static std::string last_error;
    const auto result=show_title_build_levels(reinterpret_cast<std::uintptr_t>(scene));
    if(!result && result.detail!=last_error) {last_error=result.detail;report(result,"");}
    else if(result)last_error.clear();
}
void herald_increase(void* group,std::int32_t stat) {
    if(!shared_levels) {original_herald_increase(group,stat);return;}
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    if(!herald || !herald->owns(address)) {original_herald_increase(group,stat);return;}
    if(!adapter || !adapter->on_engine_thread())return;
    GameSnapshot current;ds2build::Context context;auto result=adapter->read(current,context);
    if(result)result=herald->prepare_increase(stat,current);
    if(!result) {report(result,"Herald tentative stat increase permitted.");return;}
    original_herald_increase(group,stat);
    report(herald->refresh_purchase(current),"Herald tentative shared cost updated; actor unchanged.");
}
bool herald_can_confirm(void* model) {
    if(!shared_levels || !herald || reinterpret_cast<std::uintptr_t>(model)!=herald->group()+0x1cb0)
        return original_herald_can_confirm(model);
    if(!adapter || !adapter->on_engine_thread() || !herald->owns(herald->group()))return false;
    GameSnapshot current;ds2build::Context context;AllocationQuote quote;
    return adapter->read(current,context) && herald->purchase_quote(current,quote) &&
        quote.cost<=current.souls && herald->changed(quote);
}
bool herald_can_increase(void* model,std::int32_t stat) {
    if(!shared_levels || !herald || reinterpret_cast<std::uintptr_t>(model)!=herald->group()+0x1cb0)
        return original_herald_can_increase(model,stat);
    if(!adapter || !adapter->on_engine_thread() || !herald->owns(herald->group()))return false;
    GameSnapshot current;ds2build::Context context;AllocationQuote quote;
    return adapter->read(current,context) && herald->quote_increase(stat,current,quote);
}
void herald_confirm(void* group) {
    if(equipment_swaps && !shared_levels) {original_herald_confirm(group);return;}
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    const auto address=reinterpret_cast<std::uintptr_t>(group);
    if(shared_levels && (!adapter || !adapter->on_engine_thread())) {
        log("Shared Herald confirmation refused outside the verified game thread.");return;
    }
    if(shared_levels) {
        if(!shared_levels_live || !engine || !herald || !herald->owns(address)) {
            log("Shared Herald confirmation refused: UI-only mode or no owned active draft.");return;
        }
        GameSnapshot current;ds2build::Context context;AllocationQuote quote;
        auto result=adapter->read(current,context);
        if(result)result=herald->confirmed_quote(current,quote);
        if(result)result=herald->check_confirmation_close();
        if(result)result=engine->allocate_and_buy(quote);
        if(result) {
            view.state=engine->state();
            report(result,"Herald allocation and shared purchase applied once; native save receipt pending.");
            report(herald->finish_confirmation(),"Native Herald menu closed after successful confirmation.");
            return;
        }
        report(result,"Herald allocation and shared purchase applied once; native save receipt pending.");return;
    }
    // Even a failed ownership check must suppress the original mutation of
    // this draft: its UI model uses respec controls but owns no Soul Vessel.
    if(herald && herald->group()==address) {
        GameSnapshot current;ds2build::Context context;Stats allocation{};
        auto result=adapter->read(current,context);
        const auto& state=shared_levels && engine ? engine->state() : view.state;
        if(result)result=herald->allocation(state,current,allocation);
        if(result) {
            const auto page=herald->preset();
            if(diagnostics && !shared_levels && diagnostic_initialized) {
                State next=diagnostic_state;next.presets[page].allocated=allocation;
                result=validate(next);
                if(result) {++next.revision;diagnostic_state=std::move(next);view.state=diagnostic_state;}
            } else if(engine) {result=engine->replace_allocation(page,allocation);if(result)view.state=engine->state();}
            else result=Result::failure(Error::NotInitialized,"Build engine is unavailable");
            if(result) {
                GameSnapshot refreshed;ds2build::Context refreshed_context;
                auto read_result=adapter->read(refreshed,refreshed_context);
                  if(read_result)result=herald->seed(address,view.state,page,refreshed,shared_levels);
                else result=read_result;
            }
        }
        report(result,"Native Herald draft allocation kept; original purchase and Soul Vessel consumption suppressed.");return;
    }
    if(shared_levels) {
        // Only an owned active-build draft may commit in this mode. Failed
        // seed, stale ownership or an ordinary respec must not mutate the
        // native actor behind the shared ledger. Cancellation stays native.
        log("Ordinary Herald confirmation suppressed; allocate the active build's shared points only.");return;
    }
    if(herald_scene && herald_scene->owns_group(address)) {
        log("Native Herald confirmation refused: the selected draft was not seeded.");return;
    }
    if(!diagnostics && engine && engine->initialized() &&
       unspent_points(engine->state(),engine->state().active_index)>0) {
        log("Ordinary Herald confirmation refused while shared purchased points remain unallocated.");return;
    }
    original_herald_confirm(group);
}
void finish_herald_editor() {
    if(!adapter || !adapter->on_engine_thread())return;
    if(herald && herald->group() && !herald->active())herald->close();
    if(held_herald_job.pointer && herald_scene && !herald_scene->pending()) {
        herald_scene->close();dialogs->release(held_herald_job);
        log("Cancelled native Herald selection released its unused level-up job.");
    }
}

// Only the verified SaveLoadSystem callback invokes native widgets and game
// operations. The module has no renderer, overlay or separate interface window.
void refresh() {
    static ULONGLONG previous=0;
    const auto now=GetTickCount64();if(now-previous<100)return;previous=now;
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!adapter || !adapter->on_engine_thread())return;
    adapter->discover_menu_groups();
    if(equipment_scene && equipment_scene->operator_owner()) {
        static std::string resource_error;
        if(!equipment_scene->retiring() && (!equipment_draft || !equipment_draft->active()) &&
           !native_session_current())equipment_scene->close();
        const bool retiring=equipment_scene->retiring();
        auto loaded=equipment_scene->step_resources();
        if(!loaded && loaded.detail!=resource_error) {resource_error=loaded.detail;report(loaded,"Native equipment resources loaded.");}
        else if(loaded)resource_error.clear();
        if(retiring && !equipment_scene->operator_owner())log("Native equipment job and private resources retired through their original allocators.");
    }
    finish_picker_confirmation();
    finish_picker_transition();
    finish_equipment_editor();
    finish_herald_editor();
    static runtime::CharacterBootstrap bootstrap;
    static runtime::BootstrapRetry engine_retry, progression_retry, calculation_retry;
    NativeView next;
    if(!adapter->read(next.character,next.context)) {bootstrap.reset();view=std::move(next);return;}
    ClassBase baseline;auto base_result=adapter->class_base(baseline);
    const bool bootstrap_available=adapter->equipment_swap_ready() &&
        (base_result || runtime_mode()==SwapMode::EquipmentOnly);
    const bool bootstrap_ready=bootstrap_available &&
        bootstrap.observe(now,next.character,next.context,
            base_result && runtime_mode()!=SwapMode::EquipmentOnly && !shared_levels_live ? &baseline : nullptr);
    if(!bootstrap_available)bootstrap.reset();
    if(draft_only() && base_result && bootstrap_ready) {
        if(!diagnostic_initialized || diagnostic_state.character_id!=next.character.character_id ||
           diagnostic_state.class_base!=baseline.stats || diagnostic_state.class_level!=baseline.level ||
           shared_level(diagnostic_state)!=next.character.soul_level) {
        diagnostic_state={};
        diagnostic_state.character_id=next.character.character_id;
        diagnostic_state.class_base=baseline.stats;diagnostic_state.class_level=baseline.level;
        if(next.character.soul_level>=baseline.level)
            diagnostic_state.purchased_points=next.character.soul_level-baseline.level;
        for(std::size_t page=0;page<PresetCount;++page) {
            diagnostic_state.presets[page].name="Набор "+std::to_string(page+1);
            for(std::size_t stat=0;stat<StatCount;++stat)
                diagnostic_state.presets[page].allocated[stat]=next.character.stats[stat]-baseline.stats[stat];
        }
        diagnostic_state.presets[0].equipment=next.character.equipment;
        diagnostic_state.presets[0].configured=true;
        diagnostic_initialized=static_cast<bool>(validate(diagnostic_state));
        }
        next.state=diagnostic_state;
        next.initialized=static_cast<bool>(validate(next.state));
    } else if((shared_levels && base_result) || (!shared_levels && (equipment_swaps || (!diagnostics && base_result)))) {
        if(bootstrap_ready && (!engine || !engine->initialized() || engine->state().character_id!=next.character.character_id) &&
           engine_retry.due(now,next.character.character_id)) {
            auto path=data_folder/(shared_levels_live ? L"shared-level-profiles" : runtime_mode()==SwapMode::EquipmentOnly ? L"equipment-profiles" : L"profiles")/(next.character.character_id+".builds");
            log("Opening character profile for "+next.character.character_id);
            engine=std::make_unique<Engine>(*adapter,path,runtime_mode());
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(),ec);
            if(ec)log("Cannot create equipment profile directory: "+ec.message());
            else if(std::filesystem::exists(path,ec))report(engine->load(),"Character builds loaded.");
            else if(!ec) {
                const auto source=data_folder/L"equipment-profiles"/(next.character.character_id+".builds");
                const bool source_exists=shared_levels_live && std::filesystem::exists(source,ec);
                if(ec)log("Cannot inspect gear import source: "+ec.message());
                else report(engine->initialize(baseline,source_exists ? source : std::filesystem::path{}),"Shared builds initialized without changing the actor.");
            }
            else log("Cannot inspect equipment profile: "+ec.message());
            if(engine->recovery_required())report(engine->recover(),"Interrupted transaction recovered.");
        }
        if(engine && engine->initialized() && engine->state().character_id==next.character.character_id) {
            next.state=engine->state();next.initialized=true;
        }
    }
    if(shared_levels_live && next.initialized)next.progression_initialized=true;
    if(shared_levels && !shared_levels_live && next.initialized && base_result) {
        if(bootstrap_ready && (!progression_engine || !progression_engine->initialized() ||
           progression_engine->state().character_id!=next.character.character_id) &&
           progression_retry.due(now,next.character.character_id)) {
            const auto path=data_folder/L"shared-level-profiles"/(next.character.character_id+".builds");
            const auto source=data_folder/L"equipment-profiles"/(next.character.character_id+".builds");
            progression_engine=std::make_unique<Engine>(*adapter,path,SwapMode::SharedLevels);
            std::error_code ec;std::filesystem::create_directories(path.parent_path(),ec);
            if(ec)log("Cannot create shared UI profile directory: "+ec.message());
            else if(std::filesystem::exists(path,ec))report(progression_engine->load(),"Shared UI point ledger loaded; real gear engine retained.");
            else if(!ec)report(progression_engine->initialize(baseline,source),"Shared UI point ledger initialized; real gear engine retained.");
            else log("Cannot inspect shared UI point ledger: "+ec.message());
            if(progression_engine->recovery_required())report(progression_engine->recover(),"Shared UI journal recovered.");
        }
        if(progression_engine && progression_engine->initialized() && !progression_engine->recovery_required() &&
           progression_engine->state().character_id==next.character.character_id) {
            // UI projection only: choosing gear must neither apply its draft
            // stats nor record a completed full-stat activation in that ledger.
            next.state=progression_engine->state();next.state.active_index=engine->state().active_index;
            for(std::size_t page=0;page<PresetCount;++page) {
                next.state.presets[page].equipment=engine->state().presets[page].equipment;
                next.state.presets[page].name=engine->state().presets[page].name;
                next.state.presets[page].configured=engine->state().presets[page].configured;
            }
            next.progression_initialized=true;
        }
    }
    static bool calculation_finished=false,calculation_verified=false;
    if(!calculation_finished && bootstrap_ready && next.initialized && base_result &&
       calculation_retry.due(now,next.character.character_id)) {
        std::string detail;auto result=adapter->verify_statistics_dry_run(detail);
        calculation_verified=static_cast<bool>(result);
        // Empty reports fail before constructing native models and may be
        // retried after loading. A completed mismatch or changed actor stays
        // blocked; no transaction or ambiguous recovery is retried here.
        calculation_finished=calculation_verified || !detail.empty() ||
            result.error==Error::RecoveryRequired || result.error==Error::VersionMismatch;
        log("Native calculation dry run: "+detail);if(!result)report(result,"Native calculation verified.");
    }
    if(shared_levels_live && next.progression_initialized && calculation_verified && !adapter->capabilities().statistics) {
        static bool gate_attempted=false;
        if(!gate_attempted) {
            gate_attempted=true;
            report(adapter->enable_statistics_transactions(),
                "Explicit SharedLevelsLive=1 stat transaction gate enabled on the verified game thread.");
        }
    }
    if(shared_levels_live && offline_confirmed.preset<PresetCount && next.progression_initialized && engine &&
       !engine->pending_native_save() && !engine->recovery_required() &&
       next.context.alive && next.context.can_switch &&
       adapter->capabilities().statistics && adapter->equipment_swap_ready()) {
        const auto confirmed=offline_confirmed;offline_confirmed={};  // one attempt per confirmation
        const auto result=engine->adopt_offline_changes(confirmed);
        report(result,"Play without the mod taken over into the active build; attributes, souls and gear were not written.");
        next.state=engine->state();
        if(!adapter->read(next.character,next.context)) {view={};return;}
    }
    static runtime::LevelRestorePolicy level_restore;
    if(shared_levels_live && next.progression_initialized &&
       (next.character.soul_level==shared_level(next.state) || !next.context.alive))level_restore.settled();
    if(shared_levels_live && next.progression_initialized && engine &&
        !engine->pending_native_save() && !engine->recovery_required() &&
        next.character.soul_level!=shared_level(next.state) &&
        next.context.alive && next.context.can_switch &&
        adapter->capabilities().statistics && adapter->equipment_swap_ready()) {
        const auto loaded_level=next.character.soul_level;const auto tick=GetTickCount64();
        static bool pause_reported=false;
        // An unexplained image or native apply failure must not trigger a
        // mutation attempt every frame: the policy spaces and limits attempts.
        if(level_restore.due(tick,next.character.character_id,next.state.revision)) {
            pause_reported=false;
            const auto result=engine->restore_shared_level_after_load();
            static std::string restore_error;
            if(result || engine->pending_native_save()) {
                level_restore.restored(tick,engine->state().revision);restore_error.clear();
                log("Restored shared pricing SL after native rebuild: "+std::to_string(loaded_level)+
                    " -> "+std::to_string(shared_level(engine->state()))+"; point ledger unchanged.");
                if(!result)report(result,"Shared pricing level restored.");
                next.state=engine->state();
                if(!adapter->read(next.character,next.context)) {view={};return;}
            } else {
                level_restore.failed(tick);
                if(result.detail!=restore_error) {restore_error=result.detail;report(result,"Shared pricing level restored.");}
            }
        } else if(level_restore.paused() && !pause_reported) {
            pause_reported=true;
            log("The game rebuilt the level three times in a row without any build change; restoring waits 30 seconds. Native level "+std::to_string(loaded_level)+".");
        }
    }
    static std::string baseline_upgrade_attempt;
    if(shared_levels_live && next.initialized && engine && !secondary_baselines_current(next.state) &&
       base_result && baseline.stats==next.state.class_base && baseline.level==next.state.class_level &&
       next.context.alive && next.context.can_switch && adapter->capabilities().statistics &&
       adapter->equipment_swap_ready() && !engine->pending_native_save() && !engine->recovery_required()) {
        const auto attempt=next.character.character_id+":"+std::to_string(next.state.revision);
        if(attempt!=baseline_upgrade_attempt) {
            baseline_upgrade_attempt=attempt;
            report(engine->upgrade_secondary_baselines(),"Secondary builds upgraded: all-one base, initial credit equals class stat sum minus nine; allocated stats retained.");
            next.state=engine->state();
            if(!adapter->read(next.character,next.context)){view={};return;}
        }
    }
    if(shared_levels_live && next.initialized && next.context.alive && next.context.can_switch &&
       native_equipment_edit.page<PresetCount && capture_native_equipment_edit()) {
        next.state=engine->state();
        if(!adapter->read(next.character,next.context)) {view={};return;}
    }
    if(shared_levels_live && next.initialized && engine && next.context.alive && next.context.can_switch &&
       adapter->equipment_swap_ready() && !engine->pending_native_save() && !engine->recovery_required() &&
       (!next.state.spells_initialized || next.state.presets[next.state.active_index].spells!=next.character.spells)) {
        static std::string spell_capture_error;
        const auto result=engine->capture_active_spells();
        if(result) {
            spell_capture_error.clear();next.state=engine->state();
            log("Native attuned spells captured for active build "+std::to_string(next.state.active_index+1)+"; remaining uses stay in inventory.");
        } else if(result.detail!=spell_capture_error) {
            spell_capture_error=result.detail;report(result,"Active build spells saved.");
        }
    }
    next.price_known=static_cast<bool>(adapter->level_cost(next.character.soul_level,next.price));
    if(next.initialized && (!view.initialized || next.context.at_bonfire!=view.context.at_bonfire ||
        next.context.at_herald!=view.context.at_herald))
        log("Production UI context: bonfire="+std::to_string(next.context.at_bonfire)+
            "; herald="+std::to_string(next.context.at_herald)+
            "; shared level="+std::to_string(shared_level(next.state))+
            "; pool="+std::to_string(next.state.purchased_points));
    view=std::move(next);
}
// The active build is worn exactly, only SL is the one DS2 derives from its
// attributes: refresh() puts the shared level back within a moment.
bool level_rebuild_pending(const GameSnapshot& current) {
    if(!shared_levels_live || !engine || !engine->initialized())return false;
    const auto& state=engine->state();
    return current.soul_level!=shared_level(state) && current.stats==effective_stats(state,state.active_index) &&
        native_stat_level({state.class_base,state.class_level},current.stats)==static_cast<std::int64_t>(current.soul_level);
}
// Every SaveTick, before keys are read: undo the reset within the frame, with no
// second journal and native save, so switching stays as fast as without it.
void reassert_shared_level() {
    static runtime::LevelReassertGate gate;
    if(!shared_levels_live || !adapter || !adapter->on_engine_thread() || !engine || !engine->initialized() ||
       !view.progression_initialized)return;
    GameSnapshot current;ds2build::Context context;
    if(!adapter->read(current,context) || current.character_id!=engine->state().character_id) {gate.unloaded();return;}
    if(!context.alive) {gate.unloaded();return;}
    if(engine->pending_native_save() || engine->recovery_required())return;
    const auto& state=engine->state();const auto level=shared_level(state);
    if(current.soul_level==level) {
        if(current.stats==effective_stats(state,state.active_index))gate.level_is_right(current.character_id);
        return;
    }
    if(!context.can_switch || !level_rebuild_pending(current) || !gate.allowed(current.character_id,state.revision))return;
    const auto result=adapter->reassert_shared_level(current,level);
    static std::string error;
    if(result) {
        error.clear();
        if(gate.corrected())log("The game rebuilt level "+std::to_string(current.soul_level)+" from the attributes; shared level "+
            std::to_string(level)+" put back at once.");
    } else if(result.detail!=error) {error=result.detail;report(result,"");}
}
// A build key pressed during an attack is kept and applied when the attack and
// its recovery end (player_action.hpp). An unreadable or unknown state never
// delays a switch; each new unknown value is logged once.
bool attack_in_progress(std::int32_t& state) {
    state=adapter ? adapter->action_state() : -1;
    const auto action=native::classify_action(state);
    static std::int32_t reported=-1;
    if(action==native::PlayerAction::Unknown && state!=-1 && state!=reported) {
        reported=state;log("Unknown player action state "+std::to_string(state)+"; build keys do not wait for it.");
    }
    return action==native::PlayerAction::Attacking;
}
void request_build(std::size_t page,const GameSnapshot& current) {
    if(page>=PresetCount || !adapter || !adapter->on_engine_thread())return;
    if(!adapter->equipment_switch_context()) {
        pending_build={};log("Equipment swap refused: a native menu or transition is active.");return;
    }
    if(draft_only() ? !diagnostic_initialized : !engine || !engine->initialized())return;
    const auto& state=draft_only() ? diagnostic_state : engine->state();
    const std::string label="Build "+std::to_string(page+1)+": ";
    pending_build={}; // A new exact request supersedes the previous one.
    if(!state.presets[page].configured && !shared_levels_live) {
        log(label+"hotkey refused; save this equipment page at the bonfire first.");return;
    }
    if(!shared_levels && !equipment_swaps && unspent_points(state,page)!=0) {
        log(label+"hotkey refused; allocate all shared points in this build first.");return;
    }
    for(std::size_t slot=0;slot<EquipmentCount;++slot)
        if(!adapter->has_item(state.presets[page].equipment[slot],slot)) {
            log(label+"hotkey refused; an owned inventory item is missing or incompatible.");return;
        }
    if(draft_only()) {
        // Verify routing/readiness only. Do not label this page active or call
        // the native adapter while DiagnosticsOnly promises unchanged actors.
        log(label+"direct selection checked; DiagnosticsOnly=1, actor unchanged.");return;
    }
    if(engine->recovery_required()) {
        log(label+"hotkey refused; transaction recovery is pending.");return;
    }
    if(engine->pending_native_save() || !adapter->equipment_swap_ready()) {
        pending_build={page,current.character_id,GetTickCount64()+5000};
        log(label+"queued until the active native save completes.");return;
    }
    if(level_rebuild_pending(current)) {
        pending_build={page,current.character_id,GetTickCount64()+5000};
        log(label+"queued until the shared level is restored.");return;
    }
    if(std::int32_t action=0;attack_in_progress(action)) {
        pending_build={page,current.character_id,GetTickCount64()+5000};
        log(label+"queued until the attack ends (action state "+std::to_string(action)+").");return;
    }
    // Flush a witnessed ordinary-menu edit before leaving its active page,
    // including a request dequeued after autosave. Draft-only edits never set
    // this marker and retain their existing apply-on-activation behavior.
    if(!capture_native_equipment_edit())return;
    if(state.active_index==page && current.equipment==state.presets[page].equipment &&
       (runtime_mode()==SwapMode::EquipmentOnly || current.stats==effective_stats(state,page))) {log(label+"already active.");return;}
    report(engine->activate(page),(label+(shared_levels_live ? "shared allocation, equipment and spells activated; native save requested." : "equipment activated; native stats, level and souls preserved.")).c_str());
}
void poll_keys() {
    static runtime::BuildKeyLatch latch;
    static runtime::WorldSwitchGate world_gate;
    auto down=[](int key){return (GetAsyncKeyState(key)&0x8000)!=0;};
    std::array<bool,PresetCount> pages_down{};
    for(std::size_t i=0;i<PresetCount;++i)
        pages_down[i]=(preset_numbers && down('1'+static_cast<int>(i))) ||
                      (preset_numpad && down(VK_NUMPAD1+static_cast<int>(i)));
    const bool ctrl=down(VK_CONTROL),alt=down(VK_MENU),shift=down(VK_SHIFT);
    const bool win=down(VK_LWIN)||down(VK_RWIN);
    const bool cycle_down=down(hotkey);
    DWORD foreground_pid=0;GetWindowThreadProcessId(GetForegroundWindow(),&foreground_pid);
    GameSnapshot current;ds2build::Context context;
    const bool initialized=draft_only() ? diagnostic_initialized : engine && engine->initialized();
    const bool native_clear=foreground_pid==GetCurrentProcessId() && initialized && view.initialized &&
        adapter && adapter->on_engine_thread() && adapter->read(current,context) &&
        current.character_id==view.state.character_id && context.alive && context.can_switch &&
        !context.at_bonfire && !context.at_herald &&
        (!equipment_draft || !equipment_draft->active()) &&
        (!equipment_scene || !equipment_scene->operator_owner()) &&
        (!herald || !herald->group()) && (!herald_scene || !herald_scene->pending()) &&
        !held_herald_job.pointer && (!name_entry || !name_entry->input_blocked());
    const bool available=world_gate.poll(native_clear,GetTickCount64());
    const bool modifiers=(!require_ctrl || ctrl) && (!require_alt || alt) && (!require_shift || shift) && !win;
    const auto request=latch.poll(pages_down,cycle_down,
        available && !ctrl && !alt && !shift && !win,available && modifiers);
    static bool was_key_held=false;
    bool key_held=cycle_down;for(bool key:pages_down)key_held=key_held||key;
    const bool blocked_press=key_held && !was_key_held;was_key_held=key_held;
    if(!available) {
        if(pending_build.page<PresetCount)log("Queued equipment swap cancelled: native menu, transition or focus changed.");
        pending_build={};
        if(foreground_pid==GetCurrentProcessId() && initialized && blocked_press)
            log("Equipment hotkey ignored while native menus or transitions are active.");
    }
    if(request.kind==runtime::BuildKeyKind::Direct) {request_build(request.preset,current);return;}
    else if(request.kind==runtime::BuildKeyKind::Cycle && !draft_only()) {
        for(std::size_t step=1;step<=PresetCount;++step) {
            const auto page=(engine->state().active_index+step)%PresetCount;
            if(ready(engine->state(),page,runtime_mode()))
                {request_build(page,current);return;}
        }
        log("Build cycle refused; no ready equipment page exists.");
    } else if(request.kind==runtime::BuildKeyKind::Cycle)
        log("Build cycle is disabled during native UI diagnostics; number keys check exact pages.");
    if(available && pending_build.page<PresetCount) {
        if(pending_build.character!=current.character_id || GetTickCount64()>pending_build.expires) {
            log("Queued equipment swap expired; no actor changes made.");pending_build={};
        } else if(std::int32_t action=0;engine && !engine->pending_native_save() && !engine->recovery_required() &&
                  adapter->equipment_swap_ready() && !level_rebuild_pending(current) && !attack_in_progress(action)) {
            const auto page=pending_build.page;pending_build={};request_build(page,current);
        }
    }
}
void save_step(std::uintptr_t system,float dt) {
    original_save_step(system,dt);
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if(system!=pointer(pointer(base+native::Profile::GameManager)+0xB8))return;
    std::lock_guard<std::recursive_mutex> lock(engine_mutex);
    if(!adapter)return;adapter->observe_engine_thread();
    if(!runtime_ready.load(std::memory_order_acquire))return;
    if(engine && engine->pending_native_save()) {
        static std::string last_error;
        std::uint64_t transaction=0;GameSnapshot saved;bool completed=false;
        auto result=adapter->poll_native_save(transaction,saved,completed);
        if(!result && result.detail!=last_error) {last_error=result.detail;report(result,"Native save completed.");}
        else if(completed) {
            last_error.clear();report(engine->confirm_native_save(transaction,saved),"Native save confirmed.");
            // Log what the game changed by itself (it rebuilds SL from the
            // attributes), so that a later refusal can be explained.
            if(saved.soul_level!=shared_level(engine->state()))
                log("The game saved level "+std::to_string(saved.soul_level)+" derived from the attributes; shared pricing level "+
                    std::to_string(shared_level(engine->state()))+" is restored next.");
        }
    }
    finish_name_entry();reassert_shared_level();refresh();poll_keys();
}
bool install_engine_hook(std::uintptr_t base) {
    constexpr std::uint8_t expected[]{0x40,0x53,0x48,0x83,0xec,0x30,0x80,0xb9,0xa6,0x01,0x00,0x00,0x00};
    std::uint8_t bytes[sizeof(expected)]{};SIZE_T copied=0;
    auto* address=reinterpret_cast<void*>(base+native::Profile::SaveTick);
    if(!ReadProcessMemory(GetCurrentProcess(),address,bytes,sizeof(bytes),&copied) ||
       copied!=sizeof(bytes) || std::memcmp(bytes,expected,sizeof(bytes)))return false;
    return MH_CreateHook(address,reinterpret_cast<void*>(save_step),reinterpret_cast<void**>(&original_save_step))==MH_OK &&
        MH_EnableHook(address)==MH_OK;
}
bool install_native_menu_hooks(std::uintptr_t base) {
    constexpr std::uint8_t build_prefix[]{0x48,0x89,0x5C,0x24,0x20,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56};
    constexpr std::uint8_t finish_prefix[]{0x48,0x89,0x5C,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56};
    auto verify=[](void* address,const std::uint8_t* expected,std::size_t size) {
        std::array<std::uint8_t,32> bytes{};SIZE_T copied=0;
        return size<=bytes.size() && ReadProcessMemory(GetCurrentProcess(),address,bytes.data(),size,&copied) &&
            copied==size && !std::memcmp(bytes.data(),expected,size);
    };
    auto* build=reinterpret_cast<void*>(base+native::ProductionBonfire::Build);
    auto* finish=reinterpret_cast<void*>(base+native::ProductionBonfire::Finish);
    if(!verify(build,build_prefix,sizeof(build_prefix)) || !verify(finish,finish_prefix,sizeof(finish_prefix)))return false;
    if(MH_CreateHook(build,reinterpret_cast<void*>(bonfire_build),reinterpret_cast<void**>(&original_bonfire_build))!=MH_OK ||
       MH_CreateHook(finish,reinterpret_cast<void*>(command_finish),reinterpret_cast<void**>(&original_command_finish))!=MH_OK)return false;
    return MH_QueueEnableHook(build)==MH_OK && MH_QueueEnableHook(finish)==MH_OK && MH_ApplyQueued()==MH_OK;
}
bool install_equipment_hooks(std::uintptr_t base) {
    struct Hook { std::uint32_t rva;void* replacement;void** original;const char* prefix;std::size_t size; };
    const Hook hooks[]{
        {nativeui::EquipmentDraft::PickerConfirm,reinterpret_cast<void*>(picker_confirm),reinterpret_cast<void**>(&original_picker_confirm),"\x40\x55\x53\x56\x57\x41\x56\x48\x8D\x6C\x24\xC9",12},
        {nativeui::EquipmentDraft::EquipCallback,reinterpret_cast<void*>(equip_item),reinterpret_cast<void**>(&original_equip_item),"\x89\x54\x24\x10\x48\x81\xEC\xC8\x00\x00\x00",11},
        {nativeui::EquipmentDraft::ClearCallback,reinterpret_cast<void*>(clear_item),reinterpret_cast<void**>(&original_clear_item),"\x89\x54\x24\x10\x48\x83\xEC\x28",8},
        {nativeui::EquipmentDraft::RemoveSelected,reinterpret_cast<void*>(remove_selected),reinterpret_cast<void**>(&original_remove_selected),"\x40\x55\x41\x57\x48\x8D\x6C\x24\xB1\x48\x81\xEC\xD8\x00\x00\x00",16},
        {nativeui::EquipmentDraft::CanRemoveSelected,reinterpret_cast<void*>(can_remove_selected),reinterpret_cast<void**>(&original_can_remove_selected),"\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20",10},
        {nativeui::EquipmentDraft::ItemFeeder,reinterpret_cast<void*>(equipped_item),reinterpret_cast<void**>(&original_equipped_item),"\x40\x53\x48\x83\xEC\x20\x48\x8B\x05\xE3\xF2\x5D\x01",13},
        {nativeui::EquipmentDraft::TopStep,reinterpret_cast<void*>(equipment_step),reinterpret_cast<void**>(&original_equipment_step),"\x40\x53\x56\x57\x48\x83\xEC\x70\x0F\x29\x74\x24\x60",13},
        {nativeui::EquipmentDraft::SharedGroupUpdate,reinterpret_cast<void*>(shared_step),reinterpret_cast<void**>(&original_shared_step),"\x48\x89\x5C\x24\x18\x55\x56\x57\x48\x83\xEC\x60",12},
        {nativeui::EquipmentDraft::SelectedDescription,reinterpret_cast<void*>(equipment_description),reinterpret_cast<void**>(&original_description),"\x48\x89\x5C\x24\x10\x48\x89\x6C\x24\x18\x48\x89\x74\x24\x20\x57",16},
        {0x8E0D0,reinterpret_cast<void*>(picker_job_factory),reinterpret_cast<void**>(&original_picker_job_factory),"\x48\x89\x5C\x24\x08\x48\x89\x6C\x24\x10\x48\x89\x74\x24\x20",15},
        {0xB000D0,reinterpret_cast<void*>(bundle_parse),reinterpret_cast<void**>(&original_bundle_parse),"\x48\x89\x5C\x24\x20\x55\x56\x57\x41\x54\x41\x55\x41\x56\x41\x57",16},
        {0xB00D20,reinterpret_cast<void*>(layout_parse),reinterpret_cast<void**>(&original_layout_parse),"\x40\x53\x56\x57\x41\x57\x48\x83\xEC\x28",10},
        {0xC68E0,reinterpret_cast<void*>(level_request),reinterpret_cast<void**>(&original_level_request),"\x44\x88\x44\x24\x18\x53\x57\x48\x83\xEC\x28\x41\x0F\xB6\xC0",15},
        {0xCE350,reinterpret_cast<void*>(herald_step),reinterpret_cast<void**>(&original_herald_step),"\x40\x53\x57\x48\x83\xEC\x68\x0F\x29\x74\x24\x50",12},
        {0xC9E80,reinterpret_cast<void*>(herald_increase),reinterpret_cast<void**>(&original_herald_increase),"\x48\x89\x5C\x24\x18\x48\x89\x74\x24\x20\x57\x48\x83\xEC\x50",15},
        {0x1FB730,reinterpret_cast<void*>(herald_can_confirm),reinterpret_cast<void**>(&original_herald_can_confirm),"\x33\xC0\x66\x39\x81\xE6\x00\x00\x00\x0F\x94\xC0",12},
        {0x1FB740,reinterpret_cast<void*>(herald_can_increase),reinterpret_cast<void**>(&original_herald_can_increase),"\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20\x8B\xFA\x48\x8B\xD9",15},
        {native::NativeHeraldDraft::Confirm,reinterpret_cast<void*>(herald_confirm),reinterpret_cast<void**>(&original_herald_confirm),"\x48\x89\x74\x24\x20\x57\x48\x81\xEC\x50\x01\x00\x00",13},
        {0xF30C0,reinterpret_cast<void*>(title_list_update),reinterpret_cast<void**>(&original_title_list_update),"\x40\x53\x48\x83\xEC\x30\x48\x8B\x05\x23\x18\x52\x01",13},
        {0xA0E10,reinterpret_cast<void*>(status_step),reinterpret_cast<void**>(&original_status_step),"\x40\x53\x56\x57\x48\x83\xEC\x40\x48\x8B\x81\xD0\x00\x00\x00",15},
        {0xB07C40,reinterpret_cast<void*>(name_character),reinterpret_cast<void**>(&original_name_character),"\x45\x32\xDB\x45\x33\xD2\x44\x0F\xB7\xC9\x66\x89\x0A",13},
        {0x1D990,reinterpret_cast<void*>(dialog_step),reinterpret_cast<void**>(&original_dialog_step),"\x40\x53\x55\x56\x57\x48\x83\xEC\x78\x0F\x29\x74\x24\x60",14},
        {0xF06DD0,reinterpret_cast<void*>(keyboard_poll),reinterpret_cast<void**>(&original_keyboard_poll),"\x40\x53\x48\x83\xEC\x20\x48\x8B\xD9\x48\x8B\x89\xE8\x00\x00\x00",16},
        {0xF074A0,reinterpret_cast<void*>(mouse_poll),reinterpret_cast<void**>(&original_mouse_poll),"\x40\x53\x48\x83\xEC\x20\x48\x8B\xD9\x48\x8B\x89\xE8\x00\x00\x00",16},
        {0xF46560,reinterpret_cast<void*>(glyph_metrics),reinterpret_cast<void**>(&original_glyph_metrics),"\x48\x89\x5C\x24\x08\x48\x89\x6C\x24\x10\x48\x89\x74\x24\x18\x57",16}};
    std::array<void*,std::size(hooks)> created{};std::size_t count=0;
    for(const auto& hook:hooks) {
        auto* address=reinterpret_cast<void*>(base+hook.rva);
        std::array<std::uint8_t,32> bytes{};SIZE_T copied=0;
        const bool matched=ReadProcessMemory(GetCurrentProcess(),address,bytes.data(),hook.size,&copied) &&
            copied==hook.size && std::memcmp(bytes.data(),hook.prefix,hook.size)==0;
        const auto status=matched ? MH_CreateHook(address,hook.replacement,hook.original) : MH_ERROR_UNSUPPORTED_FUNCTION;
        if(!matched || status!=MH_OK) {
            char message[160]{};
            std::snprintf(message,sizeof message,"Native hook refused at RVA %08x: prefix_matches=%d status=%d",
                hook.rva,matched,static_cast<int>(status));
            log(message);
            for(std::size_t i=0;i<count;++i)MH_RemoveHook(created[i]);return false;
        }
        created[count++]=address;
    }
    for(std::size_t i=0;i<count;++i)if(MH_QueueEnableHook(created[i])!=MH_OK)return false;
    equipment_hooks=MH_ApplyQueued()==MH_OK;return equipment_hooks;
}
// Choose the profile folder and copy profiles left next to this DLL once. A
// failure refuses the mod: a second, empty profile set would look like a new
// character and take over the wrong build as Build1.
bool prepare_data_folder(const std::filesystem::path& config,std::string& detail) {
    wchar_t configured[4096]{},local[4096]{};
    GetPrivateProfileStringW(L"BuildSwap",L"DataFolder",L"",configured,4096,config.c_str());
    std::filesystem::path chosen(configured);
    if(chosen.empty()) {
        const auto length=GetEnvironmentVariableW(L"LOCALAPPDATA",local,4096);
        if(!length || length>=4096) {detail="LOCALAPPDATA is unavailable.";return false;}
        chosen=std::filesystem::path(local)/L"BuildSwap-DS2";
    }
    if(!chosen.is_absolute()) {detail="DataFolder must be an absolute path.";return false;}
    if(!runtime::migrate_profiles(own_folder,chosen,detail))return false;
    data_folder=chosen;return true;
}
DWORD refuse(const std::string& message,const wchar_t* russian,const wchar_t* english) {
    log("BuildSwap refused to start: "+message);
    runtime::show_refusal(russian,english);
    return 0;
}
DWORD WINAPI start(void*) {
    wchar_t path[32768]{};GetModuleFileNameW(own_module,path,32768);
    own_folder=std::filesystem::path(path).parent_path();const auto config=own_folder/L"BuildSwap.ini";
    if(!GetPrivateProfileIntW(L"BuildSwap",L"Enabled",1,config.c_str()))return 0;
    std::string storage;
    if(!prepare_data_folder(config,storage))
        return refuse("data folder: "+storage,
            L"Не удалось подготовить папку с наборами (%LOCALAPPDATA%\\BuildSwap-DS2). Проверьте свободное место и права доступа. Старые наборы не изменены.",
            L"The build folder (%LOCALAPPDATA%\\BuildSwap-DS2) could not be prepared. Check free space and permissions. Existing builds were not changed.");
    if(!storage.empty())log("Build profiles moved to the data folder: "+storage+"; the old copies stay unchanged and are no longer used.");
    diagnostics=GetPrivateProfileIntW(L"BuildSwap",L"DiagnosticsOnly",1,config.c_str())!=0;
    equipment_swaps=GetPrivateProfileIntW(L"BuildSwap",L"EquipmentSwap",0,config.c_str())!=0;
    shared_levels=GetPrivateProfileIntW(L"BuildSwap",L"SharedLevels",0,config.c_str())!=0;
    shared_levels_live=GetPrivateProfileIntW(L"BuildSwap",L"SharedLevelsLive",0,config.c_str())!=0;
    if(shared_levels_live)shared_levels=true;
    hotkey=GetPrivateProfileIntW(L"Hotkey",L"VirtualKey",'B',config.c_str());
    require_ctrl=GetPrivateProfileIntW(L"Hotkey",L"Ctrl",1,config.c_str())!=0;
    require_alt=GetPrivateProfileIntW(L"Hotkey",L"Alt",1,config.c_str())!=0;
    require_shift=GetPrivateProfileIntW(L"Hotkey",L"Shift",0,config.c_str())!=0;
    preset_numbers=GetPrivateProfileIntW(L"Hotkey",L"PresetNumbers",1,config.c_str())!=0;
    preset_numpad=GetPrivateProfileIntW(L"Hotkey",L"PresetNumpad",1,config.c_str())!=0;
    const auto base=reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    adapter=std::make_unique<native::NativeAdapter>(base,runtime_mode());
    auto profile=adapter->verify_profile();
    if(!profile)return refuse("Unsupported executable: "+profile.detail,
        L"Эта версия DarkSoulsII.exe не поддерживается. Нужна Steam-версия Scholar of the First Sin, сборка 9527516. Не прокачивайте персонажа без мода.",
        L"This DarkSoulsII.exe is not supported. The Steam version of Scholar of the First Sin, build 9527516, is required. Do not level up without the mod.");
    wchar_t game_path[32768]{};GetModuleFileNameW(nullptr,game_path,32768);
    auto offline=std::filesystem::path(game_path).parent_path()/L"modengine.ini";
    if(GetPrivateProfileIntW(L"online",L"blockNetworkAccess",0,offline.c_str())!=1) 
        return refuse("Offline Mod Engine required.",
            L"Мод работает только офлайн. Верните blockNetworkAccess=1 в modengine.ini.",
            L"The mod works offline only. Set blockNetworkAccess=1 in modengine.ini.");
    herald=std::make_unique<native::NativeHeraldDraft>(base,*adapter);
    herald_scene=std::make_unique<native::NativeHeraldScene>(base,*adapter);
    dialogs=std::make_unique<native::NativeCommandDialog>(base);
    bonfire=std::make_unique<native::ProductionBonfire>(base,native::append_native_command);
    equipment_scene=std::make_unique<native::NativeEquipmentScene>(base);
    equipment_draft=std::make_unique<nativeui::EquipmentDraft>();
    name_entry=std::make_unique<native::NativeNameEntry>(base);
    log(shared_levels_live ? "Explicit SharedLevelsLive mode selected; statistics require the verified game-thread gate and native calculation."
        : shared_levels ? "Shared-level UI verification enabled; real equipment hotkeys retained; native statistics transaction gate remains closed. Active-build allocation preview only."
        : equipment_swaps ? "Equipment-only swapping enabled; stat, level and soul transactions disabled. Ordinary Herald unchanged."
        : diagnostics ? "Native UI diagnostics; character changes disabled." : "BuildSwap native runtime enabled.");
    log("Direct build keys: numbers="+std::to_string(preset_numbers)+
        "; numpad="+std::to_string(preset_numpad)+"; 1..5 map to builds 1..5.");
    log("Equipment key guard: native menus/transitions blocked; queued input cancelled; fresh press after 250ms in gameplay.");
    const auto hook_init=MH_Initialize();
    if(hook_init!=MH_OK && hook_init!=MH_ERROR_ALREADY_INITIALIZED) 
        return refuse("Hook initialization failed.",L"Код игры отличается от ожидаемого: возможно, мешает другой мод. Отключите остальные моды, кроме Mod Engine и memfix, и перезапустите игру.",
            L"The game code differs from what is expected; another mod may interfere. Disable other mods except Mod Engine and memfix and restart the game.");
    if(diagnostics && !native::install_assert_diagnostics(base,data_folder)) {
        return refuse("Native assertion diagnostics unavailable.",L"Код игры отличается от ожидаемого: возможно, мешает другой мод. Отключите остальные моды, кроме Mod Engine и memfix, и перезапустите игру.",
            L"The game code differs from what is expected; another mod may interfere. Disable other mods except Mod Engine and memfix and restart the game.");
    }
    if(!install_engine_hook(base)) 
        return refuse("Verified game-thread callback unavailable.",L"Код игры отличается от ожидаемого: возможно, мешает другой мод. Отключите остальные моды, кроме Mod Engine и memfix, и перезапустите игру.",
            L"The game code differs from what is expected; another mod may interfere. Disable other mods except Mod Engine and memfix and restart the game.");
    if(!install_equipment_hooks(base)) 
        return refuse("Verified equipment callbacks unavailable.",L"Код игры отличается от ожидаемого: возможно, мешает другой мод. Отключите остальные моды, кроме Mod Engine и memfix, и перезапустите игру.",
            L"The game code differs from what is expected; another mod may interfere. Disable other mods except Mod Engine and memfix and restart the game.");
    if(!install_native_menu_hooks(base)) 
        return refuse("Production bonfire hooks unavailable.",L"Код игры отличается от ожидаемого: возможно, мешает другой мод. Отключите остальные моды, кроме Mod Engine и memfix, и перезапустите игру.",
            L"The game code differs from what is expected; another mod may interfere. Disable other mods except Mod Engine and memfix and restart the game.");
    runtime_ready.store(true,std::memory_order_release);
    log("Game-thread callback installed; runtime uses native game menus.");return 0;
}
} // namespace

extern "C" __declspec(dllexport) const char* BuildSwapVersion() {return "0.4.1";}
BOOL WINAPI DllMain(HINSTANCE instance,DWORD reason,LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) {
        own_module=instance;DisableThreadLibraryCalls(instance);
        HANDLE worker=CreateThread(nullptr,0,start,nullptr,0,nullptr);if(worker)CloseHandle(worker);
    }
    return TRUE;
}
