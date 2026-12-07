#include "build_ui.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <numeric>

namespace ds2build::ui {
namespace {

constexpr ImU32 Gold = IM_COL32(204, 170, 112, 255);
constexpr ImU32 Muted = IM_COL32(154, 154, 148, 255);
constexpr ImU32 Text = IM_COL32(231, 227, 214, 255);
constexpr ImU32 ErrorColor = IM_COL32(241, 135, 122, 255);
constexpr const char* InventoryPicker = "Выбор предмета###inventory-picker";
const ImVec4 Gold4(0.80f, 0.67f, 0.44f, 1.0f);
const ImVec4 Muted4(0.60f, 0.60f, 0.58f, 1.0f);
const ImVec4 Success4(0.58f, 0.77f, 0.56f, 1.0f);
const ImVec4 Error4(0.95f, 0.53f, 0.48f, 1.0f);

constexpr const char* SlotNames[EquipmentCount] = {
    "Левая 1", "Левая 2", "Левая 3", "Правая 1", "Правая 2", "Правая 3",
    "Голова", "Тело", "Руки", "Ноги", "Кольцо 1", "Кольцо 2", "Кольцо 3", "Кольцо 4",
    "Стрелы 1", "Стрелы 2", "Болты 1", "Болты 2", "Расходник 1", "Расходник 2",
    "Расходник 3", "Расходник 4", "Расходник 5", "Расходник 6", "Расходник 7",
    "Расходник 8", "Расходник 9", "Расходник 10"
};
constexpr const char* StatNames[StatCount] = {
    "Жизненная сила", "Выносливость", "Физическая мощь", "Учёность", "Сила",
    "Ловкость", "Адаптируемость", "Интеллект", "Вера"
};
constexpr const char* StatDescriptions[StatCount] = {
    "Здоровье персонажа.", "Запас выносливости.", "Допустимая нагрузка снаряжения.",
    "Ячейки заклинаний и скорость их применения.", "Требования и урон силового оружия.",
    "Требования и урон оружия ловкости.", "Проворство и сопротивления.",
    "Требования и эффективность магии.", "Требования и эффективность чудес."
};

ItemKind slot_kind(std::size_t slot) {
    if (slot < 6) return ItemKind::Weapon;
    if (slot == 6) return ItemKind::Head;
    if (slot == 7) return ItemKind::Body;
    if (slot == 8) return ItemKind::Arms;
    if (slot == 9) return ItemKind::Legs;
    if (slot < GearSlotCount) return ItemKind::Ring;
    if (slot < GearSlotCount + AmmoSlotCount) return ItemKind::Ammo;
    return ItemKind::Consumable;
}

const char* kind_name(ItemKind kind) {
    switch (kind) {
    case ItemKind::Weapon: return "Оружие, щиты и катализаторы";
    case ItemKind::Head: return "Головные уборы";
    case ItemKind::Body: return "Броня для тела";
    case ItemKind::Arms: return "Перчатки и наручи";
    case ItemKind::Legs: return "Броня для ног";
    case ItemKind::Ring: return "Кольца";
    case ItemKind::Ammo: return "Стрелы и болты";
    case ItemKind::Consumable: return "Расходники";
    }
    return "";
}

const InventoryItem* find_item(const Snapshot& snapshot, const ItemIdentity& identity) {
    if (identity.empty()) return nullptr;
    auto it = std::find_if(snapshot.inventory.begin(), snapshot.inventory.end(),
        [&](const InventoryItem& item) { return item.identity == identity; });
    return it == snapshot.inventory.end() ? nullptr : &*it;
}

std::string inventory_caption(const InventoryItem& item) {
    std::string name = item.name.empty() ? "Предмет без названия" : item.name;
    if (item.identity.upgrade > 0) name += " +" + std::to_string(item.identity.upgrade);
    return name;
}

std::string item_name(const Snapshot& snapshot, const ItemIdentity& identity) {
    if (identity.empty()) return "Пусто";
    const auto* item = find_item(snapshot, identity);
    return !item || !item->available ? "Предмет недоступен" : inventory_caption(*item);
}

// Russian and ASCII folding keeps inventory search usable with Cyrillic names.
// Other UTF-8 sequences are copied intact.
std::string folded(std::string input) {
    std::string out;
    out.reserve(input.size());
    for (std::size_t i = 0; i < input.size();) {
        const auto lead = static_cast<unsigned char>(input[i]);
        if (lead < 0x80) {
            char value = input[i++];
            if (value >= 'A' && value <= 'Z') value = static_cast<char>(value + 32);
            out.push_back(value);
            continue;
        }
        if ((lead == 0xD0 || lead == 0xD1) && i + 1 < input.size()) {
            const auto tail = static_cast<unsigned char>(input[i + 1]);
            unsigned cp = ((lead & 0x1F) << 6) | (tail & 0x3F);
            if (cp >= 0x410 && cp <= 0x42F) cp += 32;
            else if (cp == 0x401) cp = 0x451;
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            i += 2;
            continue;
        }
        out.push_back(input[i++]);
    }
    return out;
}

void copy_name(std::array<char, 96>& dst, const std::string& src) {
    const std::size_t count = std::min(src.size(), dst.size() - 1);
    std::memcpy(dst.data(), src.data(), count);
    dst[count] = 0;
    // If a long external name was truncated, remove an incomplete final glyph.
    if (count < src.size()) {
        std::size_t end = count;
        while (end > 0 && (static_cast<unsigned char>(dst[end - 1]) & 0xC0) == 0x80) --end;
        if (end > 0 && static_cast<unsigned char>(dst[end - 1]) >= 0xC0) dst[end - 1] = 0;
    }
}

std::int32_t allocated_sum(const Stats& stats) {
    return std::accumulate(stats.begin(), stats.end(), std::int32_t{0});
}

void help_tooltip(const char* text) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void section_heading(const char* label) {
    ImGui::Spacing();
    ImGui::TextColored(Gold4, "%s", label);
    ImGui::Separator();
}

void emit(const ActionSink& sink, ActionKind kind) {
    if (!sink) return;
    Action action;
    action.kind = kind;
    sink(action);
}

void draw_icon(ImDrawList* draw, const ImVec2& at, ItemKind kind, ImU32 color) {
    const float x = at.x, y = at.y;
    const float w = 28.0f;
    switch (kind) {
    case ItemKind::Weapon:
        draw->AddLine(ImVec2(x + 4, y + 25), ImVec2(x + 23, y + 4), color, 2.0f);
        draw->AddLine(ImVec2(x + 5, y + 18), ImVec2(x + 12, y + 25), color, 2.0f);
        draw->AddTriangle(ImVec2(x + 21, y + 5), ImVec2(x + 25, y + 1), ImVec2(x + 24, y + 8), color, 1.5f);
        break;
    case ItemKind::Head:
        draw->AddRect(ImVec2(x + 6, y + 7), ImVec2(x + 23, y + 24), color, 5, 0, 1.8f);
        draw->AddLine(ImVec2(x + 6, y + 13), ImVec2(x + 23, y + 13), color, 1.6f);
        draw->AddLine(ImVec2(x + 14, y + 13), ImVec2(x + 14, y + 21), color, 1.6f);
        break;
    case ItemKind::Body: {
        const ImVec2 points[] = {ImVec2(x + 4, y + 5), ImVec2(x + 10, y + 2), ImVec2(x + 18, y + 2),
            ImVec2(x + 25, y + 5), ImVec2(x + 21, y + 12), ImVec2(x + 21, y + 26),
            ImVec2(x + 8, y + 26), ImVec2(x + 8, y + 12)};
        draw->AddPolyline(points, 8, color, ImDrawFlags_Closed, 1.8f);
        break;
    }
    case ItemKind::Arms:
        draw->AddRect(ImVec2(x + 8, y + 4), ImVec2(x + 19, y + 22), color, 3, 0, 1.8f);
        draw->AddLine(ImVec2(x + 8, y + 19), ImVec2(x + 6, y + 25), color, 1.8f);
        draw->AddLine(ImVec2(x + 19, y + 19), ImVec2(x + 21, y + 25), color, 1.8f);
        break;
    case ItemKind::Legs:
        draw->AddRect(ImVec2(x + 5, y + 4), ImVec2(x + 23, y + 9), color, 1, 0, 1.8f);
        draw->AddLine(ImVec2(x + 7, y + 9), ImVec2(x + 7, y + 25), color, 2.5f);
        draw->AddLine(ImVec2(x + 21, y + 9), ImVec2(x + 21, y + 25), color, 2.5f);
        break;
    case ItemKind::Ring:
        draw->AddCircle(ImVec2(x + w / 2, y + 16), 9, color, 20, 1.8f);
        draw->AddRect(ImVec2(x + 11, y + 3), ImVec2(x + 17, y + 9), color, 1, 0, 1.5f);
        break;
    case ItemKind::Ammo:
    case ItemKind::Consumable:
        draw->AddRect(ImVec2(x + 6, y + 5), ImVec2(x + 22, y + 25), color, 2, 0, 1.8f);
        break;
    }
}

bool slot_card(const Snapshot& snapshot, const Equipment& equipment, std::size_t slot, float width, bool editable) {
    ImGui::PushID(static_cast<int>(slot));
    ImGui::BeginDisabled(!editable);
    const ImVec2 size(width, 68.0f);
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("equipment", size);
    const bool hovered = ImGui::IsItemHovered();
    const auto* item = find_item(snapshot, equipment[slot]);
    const bool missing = !equipment[slot].empty() && (!item || !item->available);
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(start, ImVec2(start.x + size.x, start.y + size.y),
        hovered && editable ? IM_COL32(53, 48, 38, 255) : IM_COL32(30, 31, 29, 255), 5);
    draw->AddRect(start, ImVec2(start.x + size.x, start.y + size.y),
        missing ? ErrorColor : hovered && editable ? Gold : IM_COL32(71, 69, 61, 255), 5);
    draw->PushClipRect(start, ImVec2(start.x + size.x, start.y + size.y), true);
    draw_icon(draw, ImVec2(start.x + 9, start.y + 4), slot_kind(slot), equipment[slot].empty() ? Muted : Gold);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.82f, ImVec2(start.x + 44, start.y + 10), Muted, SlotNames[slot]);
    const std::string name = item_name(snapshot, equipment[slot]);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.80f, ImVec2(start.x + 8, start.y + 36),
        missing ? ErrorColor : equipment[slot].empty() ? Muted : Text, name.c_str(), nullptr, std::max(20.0f, size.x - 16));
    draw->PopClipRect();
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(name.c_str());
        ImGui::TextDisabled("%s", editable ? "Нажми, чтобы выбрать из инвентаря" : "Выбирать снаряжение можно только у костра");
        ImGui::EndTooltip();
    }
    ImGui::PopID();
    return clicked && editable;
}

} // namespace

bool initialize_style_and_fonts(float scale) {
    if (!(scale > 0.0f) || !std::isfinite(scale)) scale = 1.0f;
    ImGui::StyleColorsDark();
    auto& style = ImGui::GetStyle();
    style.WindowRounding = 8;
    style.ChildRounding = 5;
    style.FrameRounding = 4;
    style.PopupRounding = 6;
    style.TabRounding = 4;
    style.WindowPadding = ImVec2(20, 18);
    style.FramePadding = ImVec2(10, 6);
    style.ItemSpacing = ImVec2(10, 8);
    style.CellPadding = ImVec2(6, 6);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.055f, 0.060f, 0.054f, 0.98f);
    style.Colors[ImGuiCol_PopupBg] = ImVec4(0.07f, 0.075f, 0.068f, 1.0f);
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.12f, 0.12f, 0.09f, 1.0f);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.21f, 0.19f, 0.13f, 1.0f);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.16f, 0.16f, 0.12f, 1.0f);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.26f, 0.24f, 0.17f, 1.0f);
    style.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.33f, 0.29f, 0.19f, 1.0f);
    style.Colors[ImGuiCol_Border] = ImVec4(0.30f, 0.28f, 0.22f, 1.0f);
    style.Colors[ImGuiCol_Text] = ImVec4(0.91f, 0.89f, 0.84f, 1.0f);
    style.Colors[ImGuiCol_TextDisabled] = Muted4;
    style.Colors[ImGuiCol_Button] = ImVec4(0.25f, 0.22f, 0.15f, 1.0f);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.38f, 0.32f, 0.21f, 1.0f);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.48f, 0.40f, 0.25f, 1.0f);
    style.Colors[ImGuiCol_Header] = ImVec4(0.22f, 0.21f, 0.16f, 1.0f);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.35f, 0.31f, 0.21f, 1.0f);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.43f, 0.36f, 0.23f, 1.0f);
    style.Colors[ImGuiCol_TabSelected] = ImVec4(0.36f, 0.30f, 0.20f, 1.0f);
    style.Colors[ImGuiCol_Tab] = ImVec4(0.14f, 0.15f, 0.12f, 1.0f);
    style.Colors[ImGuiCol_TabHovered] = ImVec4(0.43f, 0.36f, 0.23f, 1.0f);
    style.Colors[ImGuiCol_CheckMark] = Gold4;
    style.Colors[ImGuiCol_SliderGrab] = Gold4;
    style.Colors[ImGuiCol_NavCursor] = Gold4;
    style.ScaleAllSizes(scale);

    auto& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.IniFilename = nullptr;
    const char* windows = std::getenv("WINDIR");
    const std::string font = std::string(windows && *windows ? windows : "C:/Windows") + "/Fonts/segoeui.ttf";
    std::ifstream available(font, std::ios::binary);
    if (!available) {
        io.Fonts->AddFontDefault();
        return false;
    }
    ImFontConfig config;
    config.OversampleH = 2;
    config.OversampleV = 2;
    // General punctuation includes the em dash used in Russian interface text.
    // ImGui keeps this pointer until the atlas is built, so it must be static.
    static const ImWchar ranges[] = {0x0020, 0x00FF, 0x0400, 0x052F,
        0x2000, 0x206F, 0x2DE0, 0x2DFF, 0xA640, 0xA69F, 0};
    return io.Fonts->AddFontFromFileTTF(font.c_str(), 18.0f * scale, &config, ranges) != nullptr;
}

void Menu::open(Context context) {
    open_ = true;
    select_tab_ = true;
    opened_at_ = context;
    selected_slot_ = -1;
}

void Menu::close() {
    open_ = false;
    selected_slot_ = -1;
}

void Menu::sync(const Snapshot& snapshot) {
    if (!snapshot.initialized) return;
    const bool different_character = character_id_ != snapshot.state.character_id;
    if (different_character) {
        character_id_ = snapshot.state.character_id;
        drafts_ = {};
        selected_ = std::min<std::size_t>(snapshot.state.active_index, PresetCount - 1);
        selected_slot_ = -1;
        select_tab_ = true;
    }
    for (std::size_t i = 0; i < PresetCount; ++i) {
        auto& draft = drafts_[i];
        const auto& preset = snapshot.state.presets[i];
        if (different_character || !draft.gear_dirty ||
            (draft.equipment == preset.equipment && std::string(draft.name.data()) == preset.name)) {
            draft.equipment = preset.equipment;
            copy_name(draft.name, preset.name);
            draft.gear_dirty = false;
        }
        if (different_character || !draft.stats_dirty || draft.allocated == preset.allocated) {
            draft.allocated = preset.allocated;
            draft.stats_dirty = false;
        }
    }
}

void Menu::render_context_entry(const Snapshot& snapshot) {
    if (open_ || !snapshot.initialized || snapshot.context == Context::None) return;
    ImGui::SetNextWindowPos(ImVec2(ImGui::GetIO().DisplaySize.x - 24, 80), ImGuiCond_Always, ImVec2(1, 0));
    ImGui::SetNextWindowBgAlpha(0.96f);
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove;
    if (ImGui::Begin("##build-context-entry", nullptr, flags)) {
        const bool bonfire = snapshot.context == Context::Bonfire;
        ImGui::TextColored(Gold4, "%s", bonfire ? "Костёр" : "Изумрудная вестница");
        if (ImGui::Button(bonfire ? "Наборы билдов" : "Распределить очки билдов", ImVec2(290, 42)))
            open(snapshot.context);
    }
    ImGui::End();
}

void Menu::render(const Snapshot& snapshot, const ActionSink& sink) {
    if (!open_) return;
    sync(snapshot);
    const auto display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2(std::min(1030.0f, display.x * 0.94f), std::min(850.0f, display.y * 0.94f)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.5f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    const bool was_open = open_;
    if (!ImGui::Begin("Наборы билдов", &open_, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::End();
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) open_ = false;
    if (!snapshot.initialized) {
        ImGui::TextWrapped("%s", snapshot.block_reason.empty() ? "Загрузи персонажа, чтобы открыть наборы билдов." : snapshot.block_reason.c_str());
        ImGui::End();
        if (was_open && !open_) emit(sink, ActionKind::Close);
        return;
    }

    ImGui::TextColored(Gold4, "Общий уровень: %u", shared_level(snapshot.state));
    ImGui::SameLine();
    ImGui::Text("    Души: %llu", static_cast<unsigned long long>(snapshot.souls));
    ImGui::SameLine();
    ImGui::TextDisabled("    Переключение: %s", snapshot.switch_key_label.c_str());
    ImGui::TextDisabled("Экипировка и покупка — у костра. Характеристики — у Вестницы.");
    if (!snapshot.block_reason.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, Error4);
        ImGui::TextWrapped("%s", snapshot.block_reason.c_str());
        ImGui::PopStyleColor();
    }
    if (!snapshot.status.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, snapshot.status_is_error ? Error4 : Success4);
        ImGui::TextWrapped("%s", snapshot.status.c_str());
        ImGui::PopStyleColor();
    }

    // Purchase applies to every page, so its controls stay above page contents.
    section_heading("Покупка уровня для всех пяти наборов");
    const bool can_buy = snapshot.context == Context::Bonfire && snapshot.can_buy_level && snapshot.price_known &&
        snapshot.souls >= snapshot.next_level_cost;
    ImGui::BeginDisabled(!can_buy);
    if (ImGui::Button("Купить уровень", ImVec2(190, 38))) emit(sink, ActionKind::BuyLevel);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (snapshot.price_known)
        ImGui::Text("%llu душ", static_cast<unsigned long long>(snapshot.next_level_cost));
    else ImGui::TextDisabled("Цена пока недоступна");
    ImGui::SameLine();
    ImGui::TextColored(Gold4, "Общий уровень +1  |  Каждому набору +1 очко");
    help_tooltip("Цена равна обычной покупке следующего уровня. Купленный уровень повышает следующую цену и в этом меню, и у Вестницы. Распредели новое очко каждого набора у Вестницы.");
    if (snapshot.context != Context::Bonfire) ImGui::TextDisabled("Покупка доступна у костра");
    else if (snapshot.price_known && snapshot.souls < snapshot.next_level_cost) ImGui::TextColored(Error4, "Не хватает душ");
    ImGui::Spacing();

    if (ImGui::BeginTabBar("build-pages", ImGuiTabBarFlags_FittingPolicyResizeDown)) {
        const auto force_selected = selected_;
        for (std::size_t i = 0; i < PresetCount; ++i) {
            std::string label = "Набор " + std::to_string(i + 1);
            if (snapshot.state.active_index == i) label += " · активный";
            label += "###preset-" + std::to_string(i);
            const auto flags = select_tab_ && force_selected == i ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            if (ImGui::BeginTabItem(label.c_str(), nullptr, flags)) {
                if (selected_ != i) selected_slot_ = -1;
                selected_ = i;
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
        select_tab_ = false;
    }

    auto& draft = drafts_[selected_];
    ImGui::BeginDisabled(!snapshot.can_edit_gear || snapshot.context != Context::Bonfire);
    ImGui::SetNextItemWidth(std::max(180.0f, ImGui::GetContentRegionAvail().x * 0.38f));
    if (ImGui::InputText("Название", draft.name.data(), draft.name.size())) draft.gear_dirty = true;
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool is_ready = ready(snapshot.state, selected_);
    ImGui::TextColored(is_ready ? Success4 : Muted4, "%s", is_ready ? "Готов к переключению" : "Набор ещё не готов");
    help_tooltip("Для готовности сохрани экипировку у костра и распредели все очки характеристик у Вестницы.");
    ImGui::BeginDisabled(!snapshot.can_activate || !is_ready || draft.gear_dirty || draft.stats_dirty);
    ImGui::SameLine();
    if (ImGui::Button("Активировать") && sink) {
        Action action;
        action.kind = ActionKind::Activate;
        action.preset = selected_;
        sink(action);
    }
    ImGui::EndDisabled();

    if (ImGui::BeginTable("preset-layout", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Снаряжение", ImGuiTableColumnFlags_WidthStretch, 0.62f);
        ImGui::TableSetupColumn("Характеристики", ImGuiTableColumnFlags_WidthStretch, 0.38f);
        ImGui::TableNextColumn();
        render_equipment(snapshot, draft, selected_, sink);
        ImGui::TableNextColumn();
        render_stats(snapshot, draft, selected_, sink);
        ImGui::EndTable();
    }

    ImGui::End();
    if (was_open && !open_) emit(sink, ActionKind::Close);
}

void Menu::render_equipment(const Snapshot& snapshot, Draft& draft, std::size_t preset, const ActionSink& sink) {
    const bool editable = snapshot.context == Context::Bonfire && snapshot.can_edit_gear;
    section_heading("Оружие");
    auto group = [&](std::size_t first, std::size_t count, int columns) {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const float width = std::max(85.0f, (ImGui::GetContentRegionAvail().x - gap * (columns - 1)) / columns);
        for (std::size_t j = 0; j < count; ++j) {
            if (j % columns) ImGui::SameLine();
            const std::size_t slot = first + j;
            if (slot_card(snapshot, draft.equipment, slot, width, editable)) {
                selected_slot_ = static_cast<int>(slot);
                search_.fill(0);
                category_filter_ = 0;
                ImGui::OpenPopup(InventoryPicker);
            }
        }
    };
    group(0, 6, 3);
    section_heading("Броня");
    group(6, 4, 4);
    section_heading("Кольца");
    group(10, 4, 4);
    ImGui::Spacing();
    if (editable) {
        if (ImGui::Button("Сохранить набор", ImVec2(190, 38)) && sink) {
            Action action;
            action.kind = ActionKind::SavePreset;
            action.preset = preset;
            action.name = draft.name.data();
            if (action.name.empty()) action.name = "Набор " + std::to_string(preset + 1);
            action.equipment = draft.equipment;
            sink(action);
        }
        ImGui::SameLine();
    }
    if (draft.gear_dirty) ImGui::TextColored(Gold4, "Не сохранён");
    else if (snapshot.state.presets[preset].configured) ImGui::TextColored(Success4, "Сохранён");
    else ImGui::TextDisabled("Пустые слоты допустимы");
    if (!editable) ImGui::TextDisabled("Редактирование доступно только у костра");
    // OpenPopup and BeginPopupModal must use the same parent ID stack. The gear
    // panel lives in a table, whose ID is absent after EndTable in render().
    render_inventory(snapshot, draft, preset);
}

void Menu::render_stats(const Snapshot& snapshot, Draft& draft, std::size_t preset, const ActionSink& sink) {
    const bool editable = snapshot.context == Context::Herald && snapshot.can_edit_stats;
    section_heading("Характеристики набора");
    std::int32_t remaining = static_cast<std::int32_t>(snapshot.state.purchased_points) - allocated_sum(draft.allocated);
    ImGui::TextColored(remaining < 0 ? Error4 : Gold4, "Свободных очков: %d", remaining);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(4, 3));
    if (ImGui::BeginTable("stat-allocation", editable ? 4 : 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("Характеристика", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Уровень", ImGuiTableColumnFlags_WidthFixed, 38);
        if (editable) {
            ImGui::TableSetupColumn("Минус", ImGuiTableColumnFlags_WidthFixed, 30);
            ImGui::TableSetupColumn("Плюс", ImGuiTableColumnFlags_WidthFixed, 30);
        }
        for (std::size_t stat = 0; stat < StatCount; ++stat) {
            ImGui::PushID(static_cast<int>(stat));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(StatNames[stat]);
            help_tooltip(StatDescriptions[stat]);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%d", snapshot.state.class_base[stat] + draft.allocated[stat]);
            if (editable) {
                ImGui::TableNextColumn();
                ImGui::BeginDisabled(draft.allocated[stat] <= 0);
                if (ImGui::Button("-", ImVec2(27, 25))) {
                    --draft.allocated[stat]; ++remaining; draft.stats_dirty = true;
                }
                ImGui::EndDisabled();
                ImGui::TableNextColumn();
                ImGui::BeginDisabled(remaining <= 0 || snapshot.state.class_base[stat] + draft.allocated[stat] >= StatCap);
                if (ImGui::Button("+", ImVec2(27, 25))) {
                    ++draft.allocated[stat]; --remaining; draft.stats_dirty = true;
                }
                ImGui::EndDisabled();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    if (editable) {
        if (ImGui::Button("Сбросить распределение")) {
            draft.allocated.fill(0);
            draft.stats_dirty = true;
        }
        help_tooltip("Возвращает в свободные очки все распределённые уровни этого набора. Базовые характеристики класса сохраняются. Изменения вступят в силу после нажатия «Применить».");
        ImGui::BeginDisabled(remaining < 0 || !draft.stats_dirty);
        if (ImGui::Button("Применить характеристики", ImVec2(-1, 38)) && sink) {
            Action action;
            action.kind = ActionKind::ReplaceAllocation;
            action.preset = preset;
            action.allocated = draft.allocated;
            sink(action);
        }
        ImGui::EndDisabled();
    }
    if (draft.stats_dirty) ImGui::TextColored(Gold4, "Изменения не применены");
    if (!editable) ImGui::TextWrapped("Распределять и перераспределять очки можно только у Изумрудной вестницы.");
    if (remaining > 0) ImGui::TextDisabled("Распредели все очки, чтобы переключать этот набор");
}

void Menu::render_inventory(const Snapshot& snapshot, Draft& draft, std::size_t) {
    ImGui::SetNextWindowSize(ImVec2(580, 500), ImGuiCond_Appearing);
    const bool editable = snapshot.context == Context::Bonfire && snapshot.can_edit_gear;
    if (!ImGui::BeginPopupModal(InventoryPicker, nullptr, ImGuiWindowFlags_NoSavedSettings)) return;
    if (selected_slot_ < 0 || selected_slot_ >= static_cast<int>(EquipmentCount) || !editable) {
        selected_slot_ = -1;
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    const std::size_t slot = static_cast<std::size_t>(selected_slot_);
    const auto kind = slot_kind(slot);
    ImGui::TextColored(Gold4, "Выбрать предмет: %s", SlotNames[slot]);
    ImGui::TextDisabled("Тип: %s", kind_name(kind));
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##search", "Поиск в своём инвентаре", search_.data(), search_.size());
    std::vector<std::string> categories;
    for (const auto& item : snapshot.inventory) {
        if (item.available && item.kind == kind && !item.category.empty() &&
            std::find(categories.begin(), categories.end(), item.category) == categories.end()) categories.push_back(item.category);
    }
    std::sort(categories.begin(), categories.end());
    if (category_filter_ > static_cast<int>(categories.size())) category_filter_ = 0;
    if (!categories.empty()) {
        ImGui::SetNextItemWidth(-1);
        const char* current = category_filter_ ? categories[category_filter_ - 1].c_str() : "Все подходящие типы";
        if (ImGui::BeginCombo("##category", current)) {
            if (ImGui::Selectable("Все подходящие типы", category_filter_ == 0)) category_filter_ = 0;
            for (std::size_t i = 0; i < categories.size(); ++i)
                if (ImGui::Selectable(categories[i].c_str(), category_filter_ == static_cast<int>(i + 1))) category_filter_ = static_cast<int>(i + 1);
            ImGui::EndCombo();
        }
    }
    if (ImGui::Selectable("Пустой слот", draft.equipment[slot].empty())) {
        draft.equipment[slot] = {};
        draft.gear_dirty = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::Separator();
    const auto query = folded(search_.data());
    std::size_t visible = 0;
    ImGui::BeginChild("owned-items", ImVec2(0, -48), ImGuiChildFlags_Borders);
    for (std::size_t i = 0; i < snapshot.inventory.size(); ++i) {
        const auto& item = snapshot.inventory[i];
        if (!item.available || item.identity.empty() || item.kind != kind) continue;
        if (category_filter_ && item.category != categories[category_filter_ - 1]) continue;
        const std::string name = inventory_caption(item);
        if (!query.empty() && folded(name).find(query) == std::string::npos) continue;
        bool used_elsewhere = false;
        for (std::size_t j = 0; j < EquipmentCount; ++j)
            if (j != slot && draft.equipment[j] == item.identity) used_elsewhere = true;
        ImGui::PushID(static_cast<int>(i));
        ImGui::BeginDisabled(used_elsewhere);
        if (ImGui::Selectable(name.c_str(), draft.equipment[slot] == item.identity)) {
            draft.equipment[slot] = item.identity;
            draft.gear_dirty = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        if (used_elsewhere && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Этот экземпляр уже выбран в другом слоте набора");
        ImGui::PopID();
        ++visible;
    }
    if (!visible) ImGui::TextWrapped("В инвентаре нет подходящих предметов для этого поиска.");
    ImGui::EndChild();
    if (ImGui::Button("Назад", ImVec2(140, 34)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

const char* error_message(Error error) {
    switch (error) {
    case Error::None: return "Готово";
    case Error::InvalidState: return "Данные набора некорректны";
    case Error::InvalidIndex: return "Выбран неизвестный набор";
    case Error::InvalidItem: return "Этот предмет нельзя поместить в выбранный слот";
    case Error::WrongCharacter: return "Наборы принадлежат другому персонажу";
    case Error::NotAtBonfire: return "Это действие доступно только у костра";
    case Error::NotAtHerald: return "Распределять очки можно только у Изумрудной вестницы";
    case Error::UnsafeSwitch: return "Сейчас переключение недоступно. Заверши текущее действие";
    case Error::PresetNotConfigured: return "Сначала сохрани экипировку этого набора у костра";
    case Error::UnspentPoints: return "Распредели все очки характеристик этого набора у Вестницы";
    case Error::StatLimit: return "Характеристики выходят за допустимые границы";
    case Error::InsufficientSouls: return "Для следующего уровня не хватает душ";
    case Error::MissingItem: return "Один из предметов набора больше недоступен в инвентаре";
    case Error::CostUnavailable: return "Не удалось получить цену следующего уровня";
    case Error::SavePending: return "Игра ещё сохраняет изменения. Подожди завершения сохранения";
    case Error::PersistenceFailure: return "Не удалось сохранить наборы на диске";
    case Error::AdapterFailure: return "Игра не применила изменение. Действие отменено";
    case Error::RecoveryRequired: return "Нужно восстановить незавершённое изменение перед продолжением";
    case Error::ExternalProgression: return "Обнаружена обычная прокачка персонажа. Сначала обнови данные наборов";
    case Error::CorruptFile: return "Файл наборов повреждён";
    case Error::VersionMismatch: return "Версия файла наборов не поддерживается";
    case Error::NotInitialized: return "Загрузи персонажа, чтобы начать";
    }
    return "Не удалось выполнить действие";
}

} // namespace ds2build::ui
