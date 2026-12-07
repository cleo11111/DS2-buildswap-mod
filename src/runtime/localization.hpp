#pragma once

namespace ds2build::runtime {

// Captions the mod adds to native menus. Build names typed by the player are
// never translated. Russian keeps the original captions; every other Steam
// language uses English (DS2's own text follows the same Steam setting).
struct UiText {
    const wchar_t* bonfire_entry;    // bonfire command list entry
    const wchar_t* list_title;       // title of the five-build list
    const wchar_t* build;            // "<build> N" / "<build> N: name"
    const wchar_t* equipment;        // build page: open the equipment editor
    const wchar_t* rename;           // build page: open the name window
    const wchar_t* back;             // build page: back to the list
    const wchar_t* name_title;       // name window title, followed by N
    const wchar_t* herald_selector;  // Herald build selector (non-shared mode)
    const wchar_t* level_short;      // save-list card label before the levels
    const wchar_t* clear;            // build page: clear an inactive build
    const wchar_t* clear_title;      // confirmation title, followed by " N?"
    const wchar_t* clear_yes;        // confirmation: clear
    const wchar_t* clear_no;         // confirmation: keep (default row)
    const wchar_t* offline_title;    // character was played without the mod
    const wchar_t* offline_stats;    // "<yes> (stats +N, level +M)" parts
    const wchar_t* offline_level;
    const wchar_t* offline_gear;     // "<yes> (gear only)"
};

inline constexpr UiText RussianText{
    L"Наборы экипировки", L"Наборы билдов", L"Набор", L"Экипировка", L"Переименовать",
    L"Назад к наборам", L"Имя набора", L"Распределение очков: набор", L"Ур.",
    L"Очистить", L"Очистить набор", L"Да", L"Нет",
    L"Учесть игру без мода?", L"статы +", L"уровень +", L"только вещи"};

inline constexpr UiText EnglishText{
    L"Build Sets", L"Builds", L"Build", L"Equipment", L"Rename",
    L"Back to Builds", L"Rename Build", L"Allocate Points: Build", L"Lv.",
    L"Clear", L"Clear Build", L"Yes", L"No",
    L"Add Play Without Mod?", L"stats +", L"level +", L"gear only"};

} // namespace ds2build::runtime
