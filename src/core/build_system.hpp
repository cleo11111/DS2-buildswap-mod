#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace ds2build {

constexpr std::size_t PresetCount = 5;
constexpr std::size_t StatCount = 9;
constexpr std::size_t GearSlotCount = 14;
constexpr std::size_t AmmoSlotCount = 4;
constexpr std::size_t QuickSlotCount = 10;
constexpr std::size_t EquipmentCount = GearSlotCount + AmmoSlotCount + QuickSlotCount;
constexpr std::size_t SpellSlotCount = 14;
constexpr std::int32_t StatCap = 99;
using Stats = std::array<std::int32_t, StatCount>;

// Slot order: left hand 1..3, right hand 1..3, head, body, arms,
// legs, ring 1..4, arrow 1..2, bolt 1..2, quick item 1..10.
// instance_id identifies an existing inventory instance/stack, never a quantity.
struct ItemIdentity {
    std::uint64_t instance_id = 0;
    std::uint32_t item_id = 0;
    std::uint16_t upgrade = 0;
    std::uint16_t infusion = 0;
    bool empty() const;
};
bool operator==(const ItemIdentity&, const ItemIdentity&);
bool operator!=(const ItemIdentity&, const ItemIdentity&);
using Equipment = std::array<ItemIdentity, EquipmentCount>;
// Owned scroll identities in native attunement order. Remaining casts stay in
// the native inventory; profiles never store or restore a use count.
using SpellLoadout = std::array<ItemIdentity, SpellSlotCount>;

struct Preset {
    std::string name;
    Equipment equipment{};
    Stats allocated{};
    bool configured = false;
    // SharedLevels: pages 2..5 receive the full native SL at first import,
    // including the starting-class levels. Build1 keeps its existing stats.
    std::uint32_t initial_points = 0;
    SpellLoadout spells{};
};

struct State {
    std::string character_id;
    Stats class_base{};
    std::uint32_t class_level = 0;
    std::uint32_t purchased_points = 0;
    std::uint32_t active_index = 0;
    std::uint64_t revision = 0;
    // SharedLevels v4+: only pages 2..5 use the pre-class all-one baseline.
    // Legacy profiles retain their old interpretation until a durable upgrade.
    bool secondary_unit_base = false;
    std::array<Preset, PresetCount> presets{};
    bool spells_initialized = false;
};

struct ClassBase {
    Stats stats{};
    std::uint32_t level = 0;
};

struct Context {
    bool at_bonfire = false;
    bool at_herald = false;
    bool alive = false;
    bool can_switch = false;
};

struct GameSnapshot {
    std::string character_id;
    std::uint64_t souls = 0;
    Stats stats{};
    Equipment equipment{};
    std::uint32_t soul_level = 0;
    SpellLoadout spells{};
};
bool operator==(const GameSnapshot&, const GameSnapshot&);
bool operator!=(const GameSnapshot&, const GameSnapshot&);

enum class Error {
    None, InvalidState, InvalidIndex, InvalidItem, WrongCharacter,
    NotAtBonfire, NotAtHerald, UnsafeSwitch, PresetNotConfigured,
    UnspentPoints, StatLimit, InsufficientSouls, MissingItem,
    CostUnavailable, PersistenceFailure, AdapterFailure, RecoveryRequired,
    ExternalProgression, CorruptFile, VersionMismatch, NotInitialized, SavePending,
    InactivePreset, StaleQuote
};

struct Result {
    Error error = Error::None;
    std::string detail;
    explicit operator bool() const { return error == Error::None; }
    static Result success() { return {}; }
    static Result failure(Error error, std::string detail);
};

// Implementations must call the game's normal equip/stat-recalculation paths.
// No method creates inventory items. apply/rollback must reject a snapshot that
// changed since it was read; failure may be partial, so rollback is mandatory.
class GameAdapter {
public:
    virtual ~GameAdapter() = default;
    virtual Result read(GameSnapshot&, Context&) const = 0;
    // Exact native cost for advancing from shared_soul_level by one level.
    virtual Result level_cost(std::uint32_t shared_soul_level,
                              std::uint64_t& cost) const = 0;
    virtual bool has_item(const ItemIdentity&, std::size_t slot) const = 0;
    virtual bool has_spell(const ItemIdentity& item) const { return item.empty(); }
    virtual Result apply(const GameSnapshot& before, const GameSnapshot& after,
                         std::uint64_t transaction_id) = 0;
    virtual Result rollback(const GameSnapshot& before, const GameSnapshot& after,
                            std::uint64_t transaction_id) = 0;
    // Runtime adapters opt in so a native mutation keeps its durable journal
    // until a correlated successful native autosave acknowledges the snapshot.
    // Preview/fake adapters can finish their transactions synchronously.
    virtual bool requires_save_confirmation() const { return false; }
    // Runs only after the profile after-image and journal are durable. Runtime
    // implementations queue a correlated request without blocking game frames.
    virtual Result begin_native_save(std::uint64_t, const GameSnapshot&) {
        return Result::success();
    }
};

std::uint32_t shared_level(const State&);
std::int32_t allocated_points(const Preset&);
std::int32_t unspent_points(const State&, std::size_t preset);
Stats effective_stats(const State&, std::size_t preset);
Stats preset_base_stats(const State&, std::size_t preset);
std::uint32_t preset_base_level(const State&, std::size_t preset);
bool secondary_baselines_current(const State&);
// Class stat sum minus nine baseline units; purchased_points is added separately.
std::uint32_t secondary_initial_points(const State&);
std::int64_t native_stat_level(const ClassBase&, const Stats&);
enum class SwapMode { FullBuild, EquipmentOnly, SharedLevels };
bool ready(const State&, std::size_t preset, SwapMode = SwapMode::FullBuild);
Result validate(const State&);
// Equipment profiles have a distinct on-disk kind. Their allocation metadata
// never authorizes a native stat, level or soul change.
Result read_state_file(const std::filesystem::path&, State&, SwapMode = SwapMode::FullBuild);

struct LevelQuote {
    std::string character_id;
    std::uint64_t revision = 0;
    std::uint32_t soul_level = 0;
    std::uint64_t cost = 0;
};
struct AllocationQuote {
    std::string character_id;
    std::uint64_t revision = 0;
    std::size_t preset = PresetCount;
    Stats allocation{};
    std::uint32_t new_levels = 0;
    std::uint64_t cost = 0;
};
// A character played without the mod: what the active SharedLevels page would
// take over. The player confirms exactly this image; nothing is guessed.
struct OfflineChanges {
    std::uint64_t revision = 0;
    std::size_t preset = PresetCount;
    std::uint32_t stat_points = 0;  // attributes raised above the saved page
    std::uint32_t new_levels = 0;   // the part above the shared level
    bool gear_changed = false;      // equipment or attuned spells differ
    GameSnapshot observed;
};
// Pure point/cost planning for both the native draft and the durable Engine.
// Reads native prices only; never reads or changes the actor/profile.
Result quote_shared_allocation(const GameAdapter&, const State&, std::size_t,
                               const Stats&, AllocationQuote&);

// The saved page without instances the character no longer owns (sold, dropped
// or otherwise unavailable): their slots become empty and are counted. A page
// with such an item can be neither worn nor opened, so its editor starts from
// this copy. Requires a successful read of `character_id`: an unreadable
// inventory must never look like an empty one.
Result available_equipment(const GameAdapter&, const std::string& character_id,
                           const Equipment& saved, Equipment& available, std::size_t& missing);

// A user page name: valid UTF-8, 1..96 bytes, no control characters and no
// leading/trailing spaces. Native name entry trims; this is the durable check.
Result validate_preset_name(const std::string& name);
// The profile default "Build N" (and "Набор N") means the page is unnamed.
bool default_preset_name(const std::string& name, std::size_t index);

// Use one Engine per character and serialize calls on the game thread. The
// adapter owns native save confirmation; this file format cannot make a DS2
// autosave and a separate preset file atomic by itself. A load mismatch blocks
// mutations instead of repairing souls or stats speculatively.
class Engine {
public:
    Engine(GameAdapter&, std::filesystem::path storage_file, SwapMode = SwapMode::FullBuild);
    // Class base must come from trusted game data. SharedLevels keeps the
    // original allocation in Build1. Build2..5 start at nine ones and receive
    // sum(class stats)-9 plus existing purchased levels as unallocated points.
    // Other modes retain their original bootstrap contract.
    // Optional equipment source is read-only; it must have no pending journal
    // and the actor must wear its active Build1. Existing targets are refused.
    Result initialize(const ClassBase&, const std::filesystem::path& equipment_source = {});
    Result load();
    // Pending transactions compare exact before/after images in their owned
    // domain (equipment+character for EquipmentOnly). Recovery never writes the
    // native actor. An ambiguous equipment image remains blocked.
    Result recover();
    const State& state() const { return state_; }
    bool initialized() const { return initialized_; }
    bool recovery_required() const { return recovery_required_; }
    bool pending_native_save() const { return pending_native_save_; }
    std::uint64_t pending_transaction_id() const { return pending_native_save_ ? state_.revision : 0; }

    // Call only with a receipt from the matching successful native save. Reading
    // the same values from current process memory does not prove a disk save.
    // The journal remains intact on wrong IDs, owned-domain images or I/O
    // failure. Ordinary progression is outside an equipment-only receipt.
    Result confirm_native_save(std::uint64_t transaction_id,
                               const GameSnapshot& confirmed_saved_snapshot);
    Result retry_native_save_request();

    Result save_preset(std::size_t index, const std::string& name,
                       const Equipment& equipment);
    // Profile-only rename of any page; the actor and native save are unchanged.
    Result rename_preset(std::size_t index, const std::string& name);
    // Profile-only reset of an inactive page: no gear and no spells. Its name,
    // stat allocation and credit stay. The active page is refused: it is worn.
    Result clear_preset(std::size_t index);
    Result buy_level();
    Result quote_level(LevelQuote&) const;
    Result buy_level(const LevelQuote&);
    // The Herald spends this active page's existing balance first, then buys
    // only the additional levels at native prices. Other pages get +1 for
    // each newly purchased level, never for points already in the balance.
    Result quote_allocation(std::size_t index, const Stats&, AllocationQuote&) const;
    Result allocate_and_buy(const AllocationQuote&);
    Result replace_allocation(std::size_t index, const Stats& allocation);
    Result activate(std::size_t index);
    // Observe ordinary native attunement into the active page. Legacy profiles
    // import only that page; other builds start with their own empty spell list.
    Result capture_active_spells();
    // Called after a witnessed ordinary native Equipment edit, outside menus.
    // A saved bonfire draft alone must not trigger this capture.
    Result capture_active_equipment();
    Result upgrade_secondary_baselines();
    // DS2 rebuilds native SL from the active attributes on loading a save.
    // SharedLevels can have both unspent points and class-stat starting credit,
    // so that derived level differs from the profile's shared pricing level.
    // Restore only that level, with exact active stats/gear and a durable native
    // transaction; never import purchases, alter balances or repair stats/souls.
    Result restore_shared_level_after_load();
    // SharedLevels only: take over ordinary play without the mod into the active
    // page. Attributes may only have grown, native SL must be exactly the level
    // the game derives from them, and the image must not be another page's.
    // Raised points first use the page's own balance; only levels above the
    // shared level enlarge the pool. Attributes, souls and gear are never
    // written: at most the actor's pricing SL is, as after any reload.
    Result quote_offline_changes(OfflineChanges&) const;
    Result adopt_offline_changes(const OfflineChanges&);
    // Explicit import of a completed ordinary native level-up. It observes the
    // new stats/SL and never writes over them or charges souls a second time.
    // Runtime adapters needing disk-save receipts must use the overload with
    // the preimage captured immediately before the original native purchase.
    Result reconcile_native_progression();
    Result reconcile_native_progression(const GameSnapshot& before_native_purchase);

private:
    Result read_checked(GameSnapshot&, Context&) const;
    Result transact(State next, const GameSnapshot& before,
                    const GameSnapshot& after, bool native_already_applied = false);
    Result reconcile_native_progression_impl(const GameSnapshot* before_native_purchase);
    Result buy_level_impl(const LevelQuote*);
    Result plan_offline_changes(State&, GameSnapshot&, Context&, OfflineChanges&) const;
    Result prepare_allocation_purchase(std::size_t, const Stats&, State&,
                                      GameSnapshot&, std::uint32_t&, std::uint64_t&) const;
    GameAdapter& adapter_;
    std::filesystem::path storage_file_;
    const SwapMode mode_;
    State state_{};
    bool initialized_ = false;
    bool recovery_required_ = false;
    bool pending_native_save_ = false;
};

} // namespace ds2build
