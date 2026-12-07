#pragma once

#include "../core/build_system.hpp"

#include <array>
#include <functional>
#include <string>
#include <vector>

namespace ds2build::ui {

enum class Context { None, Bonfire, Herald };
enum class ItemKind { Weapon, Head, Body, Arms, Legs, Ring, Ammo, Consumable };

struct InventoryItem {
    ItemIdentity identity{};
    ItemKind kind = ItemKind::Weapon;
    std::string name;
    // Native inventory enumeration may exclude unavailable items entirely.
    bool available = true;
    // Optional native weapon category, e.g. "Катаны" or "Щиты".
    std::string category;
};

struct Snapshot {
    State state{};
    std::vector<InventoryItem> inventory;
    Context context = Context::None;
    bool initialized = false;
    bool can_edit_gear = false;
    bool can_buy_level = false;
    bool can_edit_stats = false;
    bool can_activate = false;
    bool price_known = false;
    std::uint64_t souls = 0;
    std::uint64_t next_level_cost = 0;
    std::string switch_key_label = "Ctrl + Alt + B";
    std::string block_reason;
    std::string status;
    bool status_is_error = false;
};

enum class ActionKind { SavePreset, BuyLevel, ReplaceAllocation, Activate, Close };

struct Action {
    ActionKind kind = ActionKind::Close;
    std::size_t preset = 0;
    std::string name;
    Equipment equipment{};
    Stats allocated{};
};

using ActionSink = std::function<void(const Action&)>;

// Call once after creating the ImGui context and before building the font atlas.
// Returns false when the Windows Cyrillic font could not be loaded.
bool initialize_style_and_fonts(float scale = 1.0f);

class Menu {
public:
    // The native bonfire/Herald entry handler calls open(); this class does not
    // detect game menus or claim that an overlay is a native game menu entry.
    void open(Context context);
    void close();
    bool is_open() const { return open_; }
    bool captures_input() const { return open_; }
    void render(const Snapshot&, const ActionSink&);

    // Optional contextual entry for the renderer while a confirmed native menu
    // is open. Native entry injection can instead call open() directly.
    void render_context_entry(const Snapshot&);

private:
    struct Draft {
        Equipment equipment{};
        Stats allocated{};
        std::array<char, 96> name{};
        bool gear_dirty = false;
        bool stats_dirty = false;
    };

    void sync(const Snapshot&);
    void render_equipment(const Snapshot&, Draft&, std::size_t, const ActionSink&);
    void render_stats(const Snapshot&, Draft&, std::size_t, const ActionSink&);
    void render_inventory(const Snapshot&, Draft&, std::size_t);

    bool open_ = false;
    bool select_tab_ = true;
    Context opened_at_ = Context::None;
    std::size_t selected_ = 0;
    std::string character_id_;
    std::array<Draft, PresetCount> drafts_{};
    int selected_slot_ = -1;
    std::array<char, 160> search_{};
    int category_filter_ = 0;
};

const char* error_message(Error);

} // namespace ds2build::ui
