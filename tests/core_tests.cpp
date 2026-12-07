#include "../src/core/build_system.hpp"
#include "../src/runtime/build_hotkeys.hpp"
#include "../src/runtime/runtime_policy.hpp"
#include "../src/runtime/character_bootstrap.hpp"
#include "../src/runtime/profile_storage.hpp"
#include "../src/runtime/level_restore_policy.hpp"
#include "../src/game/native_save_state.hpp"
#include "../src/game/native_menu_state.hpp"
#include "../src/game/herald_display.hpp"
#include "../src/game/herald_point_ledger.hpp"
#include "../src/game/native_statistics_plan.hpp"
#include "../src/game/health_share.hpp"
#include "../src/game/player_action.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

using namespace ds2build;
namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void good(const Result& result, const char* message) {
    if (!result) throw std::runtime_error(std::string(message) + ": " + result.detail);
}
void error(const Result& result, Error expected, const char* message) {
    require(result.error == expected, message);
}
void remove_test_directory(const std::filesystem::path& directory) {
    const auto root = std::filesystem::absolute(std::filesystem::path("tests") / "core-temp").lexically_normal();
    const auto resolved = std::filesystem::absolute(directory).lexically_normal();
    require(resolved.parent_path() == root && !resolved.filename().empty(), "Test cleanup target must stay directly inside tests/core-temp.");
    std::error_code ignored;
    std::filesystem::remove_all(resolved, ignored);
}

struct FakeGame : GameAdapter {
    GameSnapshot game;
    Context context{true, false, true, true};
    std::map<std::uint32_t, std::uint64_t> prices{{2, 1234}, {3, 2345}, {4, 3456}};
    std::vector<ItemIdentity> inventory;
    mutable std::vector<std::uint32_t> quoted_levels;
    int applies = 0;
    int rollbacks = 0;
    bool fail_apply = false;
    bool partial_apply = false;
    bool fail_rollback = false;
    bool corrupt_result = false;
    bool block_statistics = false;
    bool deferred_save = false;
    bool fail_save_request = false;
    int save_requests = 0;
    std::uint64_t requested_transaction = 0;
    GameSnapshot requested_snapshot;
    std::function<void()> after_apply;
    std::function<void()> before_save_request;

    FakeGame() {
        game.character_id = "test-character-A"; game.souls = 100000;
        game.soul_level = 2; game.stats.fill(6); game.stats[0] = 7;
        inventory.push_back({123, 100100, 5, 2});
        inventory.push_back({124, 100100, 5, 2});
        inventory.push_back({456, 300100, 0, 0});
    }
    Result read(GameSnapshot& out, Context& out_context) const override {
        out = game; out_context = context; return Result::success();
    }
    Result level_cost(std::uint32_t level, std::uint64_t& price) const override {
        quoted_levels.push_back(level);
        auto found = prices.find(level);
        if (found == prices.end()) return Result::failure(Error::CostUnavailable, "Test fixture has no native price.");
        price = found->second; return Result::success();
    }
    bool has_item(const ItemIdentity& item, std::size_t slot) const override {
        if (slot >= EquipmentCount) return false;
        for (const auto& candidate : inventory) if (item == candidate) return true;
        return false;
    }
    bool has_spell(const ItemIdentity& item) const override {
        return item.empty() || std::find(inventory.begin(),inventory.end(),item)!=inventory.end();
    }
    Result apply(const GameSnapshot& before, const GameSnapshot& after, std::uint64_t) override {
        ++applies;
        if (game != before) return Result::failure(Error::AdapterFailure, "Stale preimage.");
        if (block_statistics && (before.stats!=after.stats || before.soul_level!=after.soul_level || before.souls!=after.souls))
            return Result::failure(Error::AdapterFailure,"Native statistics gate is closed.");
        if (partial_apply) game.souls = after.souls;
        if (fail_apply) return Result::failure(Error::AdapterFailure, "Injected apply failure.");
        game = after;
        if (corrupt_result) ++game.souls;
        if (after_apply) after_apply();
        return Result::success();
    }
    Result rollback(const GameSnapshot& before, const GameSnapshot&, std::uint64_t) override {
        ++rollbacks;
        if (fail_rollback) return Result::failure(Error::AdapterFailure, "Injected rollback failure.");
        game = before; return Result::success();
    }
    bool requires_save_confirmation() const override { return deferred_save; }
    Result begin_native_save(std::uint64_t transaction, const GameSnapshot& after) override {
        ++save_requests; requested_transaction = transaction; requested_snapshot = after;
        if (before_save_request) before_save_request();
        if (fail_save_request) return Result::failure(Error::AdapterFailure, "Injected save request failure.");
        return Result::success();
    }
};

struct Fixture {
    std::filesystem::path directory;
    std::filesystem::path file;
    FakeGame game;
    Engine engine;
    explicit Fixture(const char* name, SwapMode mode = SwapMode::FullBuild)
        : directory(std::filesystem::path("tests") / "core-temp" / name),
          file(directory / "builds.dat"), engine(game, file, mode) {
        remove_test_directory(directory);
        std::filesystem::create_directories(directory);
        ClassBase base; base.stats.fill(6); base.level = 1;
        good(engine.initialize(base), "initialize");
    }
    ~Fixture() {
        remove_test_directory(directory);
    }
    Equipment equipment() const {
        Equipment result{}; result[3] = game.inventory[0]; result[10] = game.inventory[2]; return result;
    }
};

void bootstrap_and_binding() {
    Fixture fixture("bootstrap");
    const auto& state = fixture.engine.state();
    require(state.purchased_points == 1 && shared_level(state) == 2, "Existing levels must seed a shared point pool.");
    for (std::size_t index = 0; index < PresetCount; ++index) {
        require(effective_stats(state, index) == fixture.game.game.stats, "All five initial allocations must preserve native stats.");
        require(unspent_points(state, index) == 0 && ready(state, index) == (index == 0), "Only the captured initial page is configured.");
        require(state.presets[index].equipment == Equipment{}, "This fixture starts unequipped, including its captured first page.");
    }
    Engine duplicate(fixture.game, fixture.file);
    ClassBase base; base.stats.fill(6); base.level = 1;
    error(duplicate.initialize(base), Error::InvalidState, "Reinitialization must not overwrite saves.");
    auto native_before = fixture.game.game;
    fixture.game.game.character_id = "other-character";
    error(duplicate.load(), Error::WrongCharacter, "Another character must not inherit points.");
    require(fixture.game.applies == 0 && fixture.game.game.souls == native_before.souls, "Binding validation must be read-only.");
}

void shared_economy() {
    Fixture fixture("economy");
    auto before = fixture.game.game;
    good(fixture.engine.buy_level(), "buy level");
    require(fixture.game.game.souls == before.souls - 1234, "Exactly one native level price must be charged.");
    require(fixture.game.game.soul_level == 3 && fixture.engine.state().purchased_points == 2, "Purchase increases shared SL immediately.");
    require(fixture.game.game.stats == before.stats, "Buying a point must not silently allocate stats.");
    for (std::size_t index = 0; index < PresetCount; ++index)
        require(unspent_points(fixture.engine.state(), index) == 1, "Each of five presets receives exactly one point.");
    good(fixture.engine.buy_level(), "buy second level");
    require(fixture.game.game.souls == before.souls - 1234 - 2345, "Second purchase must use the next native price.");
    require(fixture.game.quoted_levels == std::vector<std::uint32_t>({2, 3}), "Price calls must use shared progression.");
    fixture.game.game.souls = 1;
    auto revision = fixture.engine.state().revision;
    auto point_pool = fixture.engine.state().purchased_points;
    error(fixture.engine.buy_level(), Error::InsufficientSouls, "Insufficient souls must reject purchase.");
    require(fixture.engine.state().revision == revision && fixture.engine.state().purchased_points == point_pool
        && fixture.game.game.souls == 1, "Rejected purchase cannot grant points or refund/spend souls.");
    fixture.game.context.at_bonfire = false;
    error(fixture.engine.buy_level(), Error::NotAtBonfire, "Purchases only at bonfires.");
}

void gear_and_ready() {
    Fixture fixture("equipment");
    error(fixture.engine.activate(1), Error::PresetNotConfigured, "Other empty pages require explicit confirmation.");
    auto gear = fixture.equipment();
    fixture.game.context.at_bonfire = false;
    error(fixture.engine.save_preset(1, "Mage", gear), Error::NotAtBonfire, "Equipment editing only at bonfire.");
    fixture.game.context.at_bonfire = true;
    auto duplicate = gear; duplicate[0] = duplicate[3];
    error(fixture.engine.save_preset(1, "Mage", duplicate), Error::InvalidItem, "Same item instance cannot be duplicated into slots.");
    auto unknown = gear; unknown[3].instance_id = 999;
    error(fixture.engine.save_preset(1, "Mage", unknown), Error::MissingItem, "Unknown instances must never spawn.");
    good(fixture.engine.save_preset(1, "Mage", gear), "save gear");
    require(fixture.game.game.equipment != gear, "Saving an inactive page cannot equip it.");
    fixture.game.context.can_switch = false;
    error(fixture.engine.activate(1), Error::UnsafeSwitch, "Unsafe animation blocks switch.");
    fixture.game.context.can_switch = true;
    good(fixture.engine.activate(1), "activate build");
    require(fixture.game.game.equipment == gear, "Activation equips the exact saved instances including upgrade/infusion.");
    require(fixture.game.game.souls == 100000, "Activation cannot generate or consume souls.");
    fixture.game.inventory.erase(fixture.game.inventory.begin());
    error(fixture.engine.activate(1), Error::MissingItem, "A sold/upgraded/replaced instance blocks activation.");
    require(fixture.game.inventory.size() == 2, "No operation adds inventory items.");
    good(fixture.engine.save_preset(2, "Intentional bare build", Equipment{}), "explicit empty build");
    good(fixture.engine.activate(2), "activate empty build");
    for (const auto& item : fixture.game.game.equipment) require(item.empty(), "Explicit empty slots unequip instead of creating items.");
}

void allocation_and_limits() {
    Fixture fixture("allocation");
    good(fixture.engine.buy_level(), "buy point");
    Stats allocation{}; allocation[1] = 2;
    error(fixture.engine.replace_allocation(1, allocation), Error::NotAtHerald, "Stats allocation only at Herald.");
    fixture.game.context.at_herald = true;
    auto before = fixture.game.game;
    good(fixture.engine.replace_allocation(1, allocation), "allocate inactive build");
    require(fixture.game.game == before, "Inactive allocation must not change current character stats.");
    good(fixture.engine.save_preset(1, "Dex", fixture.equipment()), "save ready gear");
    good(fixture.engine.activate(1), "activate allocated build");
    require(fixture.game.game.stats[0] == 6 && fixture.game.game.stats[1] == 8, "Switch adopts target allocation.");
    auto souls = fixture.game.game.souls;
    allocation = {}; allocation[5] = 2;
    good(fixture.engine.replace_allocation(1, allocation), "redistribute existing points");
    require(fixture.game.game.stats[1] == 6 && fixture.game.game.stats[5] == 8
        && fixture.game.game.souls == souls && fixture.engine.state().purchased_points == 2,
        "Respec reuses points without charging souls or increasing shared pool.");
    good(fixture.engine.replace_allocation(1, Stats{}), "clear allocation");
    require(unspent_points(fixture.engine.state(), 1) == 2, "Reset returns only previously purchased points.");
    error(fixture.engine.activate(1), Error::UnspentPoints, "Partially allocated builds are not ready.");
    allocation[5] = 3;
    error(fixture.engine.replace_allocation(1, allocation), Error::UnspentPoints, "Allocation cannot exceed shared pool.");
    allocation = {}; allocation[0] = -1;
    error(fixture.engine.replace_allocation(1, allocation), Error::StatLimit, "No stat below starting class base.");
    State high = fixture.engine.state();
    high.purchased_points = 93; high.presets[0].allocated = {}; high.presets[0].allocated[0] = 93;
    good(validate(high), "99 cap accepts 99");
    high.presets[0].allocated[0] = 94;
    error(validate(high), Error::StatLimit, "100 stat must reject");
    high.presets[0].allocated[0] = 84;
    good(validate(high), "90 is valid below native 99 cap");
}

void transaction_failures() {
    Fixture fixture("rollback");
    auto before = fixture.game.game;
    fixture.game.fail_apply = true; fixture.game.partial_apply = true;
    error(fixture.engine.buy_level(), Error::AdapterFailure, "Partial adapter failure must surface.");
    require(fixture.game.game == before && fixture.engine.state().purchased_points == 1,
        "Failed purchase rolls back souls and all five point pools.");
    require(fixture.game.rollbacks == 1 && !fixture.engine.recovery_required(), "Successful rollback clears journal.");
    State disk; good(read_state_file(fixture.file, disk), "rollback saved state");
    require(disk.purchased_points == 1 && disk.revision == 0, "Rollback cannot persist a point grant.");
    fixture.game.fail_apply = false; fixture.game.partial_apply = false; fixture.game.corrupt_result = true;
    error(fixture.engine.buy_level(), Error::AdapterFailure, "Incorrect adapter success snapshot is rejected.");
    require(fixture.game.game == before && fixture.engine.state().purchased_points == 1, "Bad adapter cannot create souls or points.");
    fixture.game.corrupt_result = false; fixture.game.fail_apply = true; fixture.game.fail_rollback = true;
    error(fixture.engine.buy_level(), Error::RecoveryRequired, "Failed rollback blocks further writes.");
    error(fixture.engine.buy_level(), Error::RecoveryRequired, "Pending transaction cannot be replayed as another purchase.");
    fixture.game.fail_apply = false; fixture.game.fail_rollback = false;
    good(fixture.engine.recover(), "recover unchanged native preimage");
    require(fixture.engine.state().purchased_points == 1 && fixture.game.game == before, "Preimage recovery does not grant points.");
    good(fixture.engine.buy_level(), "purchase after recovery");
    require(fixture.game.game.souls == before.souls - 1234, "A recovered retry charges once.");

    fixture.game.fail_apply = true; fixture.game.partial_apply = true; fixture.game.fail_rollback = true;
    auto committed = fixture.game.game;
    error(fixture.engine.buy_level(), Error::RecoveryRequired, "Partial debit with failed rollback stays pending.");
    auto ambiguous = fixture.game.game;
    error(fixture.engine.recover(), Error::RecoveryRequired, "A partial native snapshot must not be guessed as committed or rolled back.");
    require(fixture.game.game == ambiguous && fixture.engine.state().purchased_points == 2,
        "Ambiguous recovery cannot overwrite game state or issue points.");
    fixture.game.game = committed; fixture.game.fail_apply = false;
    fixture.game.partial_apply = false; fixture.game.fail_rollback = false;
    good(fixture.engine.recover(), "recover restored exact preimage");
}

void pending_recovery_and_persistence_failure() {
    Fixture fixture("pending");
    auto before = fixture.game.game;
    fixture.game.after_apply = [&] {
        // Simulate an I/O failure after native mutation: obstruct the main file's
        // temporary path. The journal itself has already been durably written.
        auto obstacle = fixture.file; obstacle += ".new";
        std::filesystem::create_directory(obstacle);
    };
    error(fixture.engine.buy_level(), Error::RecoveryRequired, "Unrestorable disk failure retains recovery journal.");
    require(fixture.game.game == before, "Native soul debit is rolled back even when durable commit fails.");
    auto obstacle = fixture.file; obstacle += ".new";
    std::filesystem::remove(obstacle);
    fixture.game.after_apply = {};
    good(fixture.engine.recover(), "recover disk failure preimage");
    require(fixture.engine.state().purchased_points == 1, "Disk failure does not grant points.");

    // Leave the exact after-image when apply succeeded but rollback failed.
    fixture.game.after_apply = [&] { std::filesystem::create_directory(obstacle); };
    fixture.game.fail_rollback = true;
    error(fixture.engine.buy_level(), Error::RecoveryRequired, "After-image transaction remains pending.");
    require(fixture.game.game.souls == before.souls - 1234 && fixture.game.game.soul_level == 3, "One debit remains in native after-image.");
    std::filesystem::remove(obstacle);
    fixture.game.after_apply = {}; fixture.game.fail_rollback = false;
    Engine reloaded(fixture.game, fixture.file);
    error(reloaded.load(), Error::RecoveryRequired, "Restart recognizes durable pending journal.");
    good(reloaded.recover(), "recover exact after-image");
    require(reloaded.state().purchased_points == 2 && fixture.game.game.souls == before.souls - 1234,
        "After-image recovery publishes one point and never repeats the soul debit.");
    good(reloaded.recover(), "idempotent recovery");
    require(reloaded.state().purchased_points == 2, "Repeated recovery cannot duplicate point grants.");
}

void corruption_and_external_progression() {
    Fixture fixture("corrupt");
    fixture.game.game.soul_level = 3; ++fixture.game.game.stats[1]; fixture.game.game.souls -= 1234;
    error(fixture.engine.buy_level(), Error::ExternalProgression, "Unexpected native progression cannot be overwritten.");
    auto progressed = fixture.game.game;
    good(fixture.engine.reconcile_native_progression(), "import native progression");
    require(fixture.game.game == progressed && fixture.engine.state().purchased_points == 2,
        "Native progression import is read-only and charges nothing twice.");
    require(unspent_points(fixture.engine.state(), 0) == 0, "Active build preserves the native allocation.");
    for (std::size_t index = 1; index < PresetCount; ++index)
        require(unspent_points(fixture.engine.state(), index) == 1, "Other builds inherit one point from native level-up.");
    error(fixture.engine.reconcile_native_progression(), Error::ExternalProgression, "Same native progression cannot be imported twice.");
    std::fstream file(fixture.file, std::ios::binary | std::ios::in | std::ios::out);
    file.seekg(30); char value = 0; file.read(&value, 1); value ^= 0x40;
    file.seekp(30); file.write(&value, 1); file.close();
    State untouched; untouched.character_id = "sentinel";
    error(read_state_file(fixture.file, untouched), Error::CorruptFile, "Checksum rejects mutated persistent data.");
    require(untouched.character_id == "sentinel", "Failed decode cannot partially publish corrupted state.");
    Engine reloaded(fixture.game, fixture.file);
    error(reloaded.load(), Error::CorruptFile, "Corrupt file must not initialize free pools.");
    require(fixture.game.game == progressed, "Corrupt storage never rewrites native state.");
}

void unsupported_and_truncated_files() {
    Fixture fixture("format");
    std::fstream file(fixture.file, std::ios::binary | std::ios::in | std::ios::out);
    file.seekp(8); char unsupported = 3; file.write(&unsupported, 1); file.close();
    State state;
    error(read_state_file(fixture.file, state), Error::VersionMismatch, "A newer format cannot be silently reinterpreted.");
    std::ofstream truncated(fixture.file, std::ios::binary | std::ios::trunc);
    truncated.write("DS2BLD", 6); truncated.close();
    error(read_state_file(fixture.file, state), Error::CorruptFile, "Truncated file must reject without generating points.");
    auto before = fixture.game.game;
    error(fixture.engine.buy_level(), Error::CorruptFile, "A corrupt current file blocks mutations before soul debit.");
    require(fixture.game.game == before && fixture.game.applies == 0, "Corrupt durable state cannot trigger native writes.");
}

void number_key_latching() {
    using namespace ds2build::runtime;
    std::array<bool,PresetCount> keys{};
    BuildKeyLatch latch;
    keys[0]=true;
    require(latch.poll(keys,false,true,true).kind==BuildKeyKind::None,"A held key at DLL startup must be ignored.");
    keys={};latch.poll(keys,false,true,true);
    keys[0]=true;
    auto request=latch.poll(keys,false,true,true);
    require(request.kind==BuildKeyKind::Direct && request.preset==0,"Key1 must address Build1.");
    require(latch.poll(keys,false,true,true).kind==BuildKeyKind::None,"Holding a number must never repeat.");
    keys={};latch.poll(keys,false,true,true);
    keys[4]=true;
    request=latch.poll(keys,false,false,false);
    require(request.kind==BuildKeyKind::None,"A number in a menu/unfocused window/with modifiers is ignored.");
    require(latch.poll(keys,false,true,true).kind==BuildKeyKind::None,"Restored focus/closed menu must not replay a held number.");
    keys={};latch.poll(keys,false,true,true);
    keys[4]=true;request=latch.poll(keys,false,true,true);
    require(request.kind==BuildKeyKind::Direct && request.preset==4,"A fresh Key5 after focus returns must address Build5.");
    keys={};latch.poll(keys,false,true,true);
    keys[0]=keys[1]=true;
    require(latch.poll(keys,false,true,true).kind==BuildKeyKind::None,"Simultaneous number presses must not choose an arbitrary build.");
    keys={};latch.poll(keys,false,true,true);
    require(latch.poll(keys,true,false,true).kind==BuildKeyKind::Cycle,"The legacy cycle key must remain available.");
    require(latch.poll(keys,true,false,true).kind==BuildKeyKind::None,"The cycle chord must not repeat while held.");
}

void number_key_exact_build_activation() {
    using namespace ds2build::runtime;
    Fixture fixture("direct-build-key");
    auto fifth=fixture.equipment();fifth[3]=fixture.game.inventory[1];
    good(fixture.engine.save_preset(1,"Second",fixture.equipment()),"prepare second build");
    good(fixture.engine.save_preset(4,"Fifth",fifth),"prepare fifth build");
    const auto applies_before=fixture.game.applies;
    const auto actor_before=fixture.game.game;
    BuildKeyLatch latch;std::array<bool,PresetCount> keys{};latch.poll(keys,false,true,false);
    keys[3]=true;auto request=latch.poll(keys,false,true,false);
    require(request.kind==BuildKeyKind::Direct && request.preset==3,"Key4 must address exactly Build4.");
    error(fixture.engine.activate(request.preset),Error::PresetNotConfigured,"An empty target cannot silently skip to the next ready build.");
    require(fixture.game.applies==applies_before && fixture.game.game==actor_before,
            "Refusing an unconfigured key target must not apply another build.");
    keys={};latch.poll(keys,false,true,false);keys[4]=true;request=latch.poll(keys,false,true,false);
    good(fixture.engine.activate(request.preset),"activate direct key target in fake adapter");
    require(fixture.engine.state().active_index==4 && fixture.game.game.equipment==fifth,
            "Key5 must activate Build5's full28slot equipment rather than cycle.");
    require(latch.poll(keys,false,true,false).kind==BuildKeyKind::None,"Holding Key5 must not issue another transaction.");
}

void extended_equipment_storage() {
    Fixture fixture("extended-equipment");
    auto gear=fixture.equipment();
    for(std::size_t slot=GearSlotCount;slot<EquipmentCount;++slot) {
        ItemIdentity item{1000+slot,static_cast<std::uint32_t>(60000000+slot),0,0};
        fixture.game.inventory.push_back(item);gear[slot]=item;
    }
    good(fixture.engine.save_preset(0,"Full equipment",gear),"save 28 slots");
    State stored;
    good(read_state_file(fixture.file,stored),"read expanded profile");
    require(stored.presets[0].equipment==gear,"All ammo and quick slots must round-trip exactly.");
    require(stored.presets[1].equipment==Equipment{},"Other pages must stay independent.");
    auto duplicate=gear;duplicate.back()=duplicate[3];
    error(fixture.engine.save_preset(1,"Duplicate",duplicate),Error::InvalidItem,
          "An instance cannot be duplicated into an appended slot.");
    fixture.game.deferred_save=true;
    good(fixture.engine.activate(0),"activate full equipment in fake adapter");
    require(fixture.game.game.equipment==gear,"The adapter transaction must receive all 28 slots.");
    Engine restarted(fixture.game,fixture.file);
    error(restarted.load(),Error::RecoveryRequired,"Expanded pending journal must survive restart.");
    good(restarted.recover(),"recover expanded after-image");
    require(restarted.state().presets[0].equipment==gear,"Journal recovery must retain appended slots.");
}

void legacy_equipment_migration() {
    Fixture fixture("legacy-equipment");
    std::filesystem::copy_file("tests/fixtures/legacy-14-clean.builds",fixture.file,
                              std::filesystem::copy_options::overwrite_existing);
    State state;
    good(read_state_file(fixture.file,state),"read original v1 fixture");
    require(state.presets[1].name=="Legacy 14" &&
            state.presets[1].equipment[3]==fixture.game.inventory[0] &&
            state.presets[1].equipment[10]==fixture.game.inventory[2],
            "Legacy item identities and preset boundaries must not shift.");
    for(const auto& preset:state.presets)
        for(std::size_t slot=GearSlotCount;slot<EquipmentCount;++slot)
            require(preset.equipment[slot].empty(),"New slots in v1 profiles must start empty.");
    auto pending=fixture.file;pending+=".pending";
    std::filesystem::copy_file("tests/fixtures/legacy-14-transaction.pending",pending);
    Engine restarted(fixture.game,fixture.file);
    error(restarted.load(),Error::RecoveryRequired,"Legacy pending journal must not be discarded.");
    good(restarted.recover(),"recover original v1 before-image");
    require(fixture.game.applies==0 && fixture.game.game.souls==100000,
            "Legacy migration/recovery must not invent a native transaction.");
    require(restarted.state().presets[1].equipment==state.presets[1].equipment,
            "Legacy journal snapshots must decode with the old slot count.");
    good(restarted.save_preset(2,"Migrated",fixture.equipment()),"write migrated v2 profile");
    std::ifstream file(fixture.file,std::ios::binary);file.seekg(8);
    require(file.get()==2,"A newly saved profile must use the expanded v2 format.");
    good(read_state_file(fixture.file,state),"read migrated profile");
    require(state.presets[1].name=="Legacy 14","Resaving must preserve the old page.");
}

void native_progression_with_unspent_points() {
    Fixture fixture("native-unspent");
    good(fixture.engine.buy_level(), "purchase unallocated shared point");
    require(unspent_points(fixture.engine.state(), 0) == 1, "Active build has an existing unspent point.");
    fixture.game.game.soul_level = 4; ++fixture.game.game.stats[2]; fixture.game.game.souls -= 2345;
    auto before_import = fixture.game.game;
    good(fixture.engine.reconcile_native_progression(), "native purchase with existing unspent shared points");
    require(fixture.game.game == before_import && fixture.engine.state().purchased_points == 3,
        "Native import neither allocates old unspent points nor charges again.");
    require(unspent_points(fixture.engine.state(), 0) == 1, "Existing active unspent point is preserved.");
    for (std::size_t index = 1; index < PresetCount; ++index)
        require(unspent_points(fixture.engine.state(), index) == 2, "Other builds receive one point for the bonfire purchase and one for the native purchase.");
    fixture.game.game.soul_level = 5; fixture.game.game.stats[2] += 2;
    error(fixture.engine.reconcile_native_progression(), Error::ExternalProgression, "Stat changes beyond the new native level must not be silently imported.");
    require(fixture.engine.state().purchased_points == 3, "Rejected import cannot duplicate point pools.");
}

void deferred_save_confirmation() {
    Fixture fixture("save-confirmation");
    fixture.game.deferred_save = true;
    good(fixture.engine.buy_level(), "purchase pending native save");
    require(fixture.engine.pending_native_save() && !fixture.engine.recovery_required(), "Committed purchase awaits native confirmation.");
    auto transaction = fixture.engine.pending_transaction_id();
    require(transaction == 1, "Native receipt uses the committed profile generation.");
    auto pending = fixture.file; pending += ".pending";
    require(std::filesystem::exists(pending), "Journal must remain durable until the native save succeeds.");
    auto after = fixture.game.game;
    auto applies = fixture.game.applies;
    error(fixture.engine.buy_level(), Error::SavePending, "No second purchase before native confirmation.");
    error(fixture.engine.save_preset(0, "No replay", fixture.equipment()), Error::SavePending, "No equipment edits before confirmation.");
    error(fixture.engine.replace_allocation(0, Stats{}), Error::SavePending, "No stats edits before confirmation.");
    error(fixture.engine.activate(0), Error::SavePending, "No activation before confirmation.");
    error(fixture.engine.reconcile_native_progression(), Error::SavePending, "No native progression import before confirmation.");
    error(fixture.engine.recover(), Error::SavePending, "Current memory is insufficient evidence of a durable native save.");
    require(fixture.game.game == after && fixture.game.applies == applies, "Pending state blocks all extra game mutations.");
    error(fixture.engine.confirm_native_save(transaction + 1, after), Error::InvalidState, "Receipt from another transaction cannot finish this one.");
    auto wrong_snapshot = after; ++wrong_snapshot.souls;
    error(fixture.engine.confirm_native_save(transaction, wrong_snapshot), Error::AdapterFailure, "A different saved snapshot cannot finish the transaction.");
    require(std::filesystem::exists(pending) && fixture.engine.pending_native_save(), "Rejected receipts leave the journal intact.");
    good(fixture.engine.confirm_native_save(transaction, after), "confirm exact correlated native save");
    require(!fixture.engine.pending_native_save() && !std::filesystem::exists(pending), "Correct acknowledgement clears durable receipt.");
    error(fixture.engine.confirm_native_save(transaction, after), Error::InvalidState, "An acknowledgement cannot replay a completed transaction.");
    require(fixture.engine.state().purchased_points == 2 && fixture.game.game == after, "Duplicate acknowledgement creates neither points nor souls.");
    good(fixture.engine.buy_level(), "purchase after acknowledgement");
    require(fixture.engine.pending_transaction_id() == 2, "Next purchase has a new receipt generation.");
    good(fixture.engine.confirm_native_save(2, fixture.game.game), "confirm second native save");

    auto no_game_change = fixture.game.game;
    good(fixture.engine.save_preset(1, "Only profile data", fixture.equipment()), "save inactive equipment metadata");
    require(!fixture.engine.pending_native_save(), "A pure profile edit needs no native save.");
    fixture.game.context.at_herald = true;
    Stats allocation{}; allocation[2] = 3;
    good(fixture.engine.replace_allocation(1, allocation), "allocate inactive metadata");
    require(!fixture.engine.pending_native_save() && fixture.game.game == no_game_change,
        "An inactive allocation commits synchronously without touching the game.");
}

void restart_before_native_save() {
    Fixture fixture("restart-before-save");
    fixture.game.deferred_save = true;
    auto before = fixture.game.game;
    good(fixture.engine.buy_level(), "purchase before unsaved process crash");
    State disk; good(read_state_file(fixture.file, disk), "read after-image profile");
    require(disk.purchased_points == 2 && disk.revision == 1, "Own profile can commit before native disk save.");
    // New game process loads the old native save, without the pending purchase.
    fixture.game.game = before;
    Engine restarted(fixture.game, fixture.file);
    error(restarted.load(), Error::RecoveryRequired, "A new process finds the unfinished cross-file receipt.");
    good(restarted.recover(), "restore profile preimage from native old save");
    require(restarted.state().purchased_points == 1 && restarted.state().revision == 0
        && fixture.game.game == before, "Only the own profile is rolled back; no native refund or free points.");
    good(read_state_file(fixture.file, disk), "read restored profile");
    require(disk.purchased_points == 1 && disk.revision == 0, "Old profile restoration is durable.");
    good(restarted.buy_level(), "purchase once after restart recovery");
    require(fixture.game.game.souls == before.souls - 1234 && restarted.state().purchased_points == 2,
        "A retry following crash recovery debits exactly once.");
    good(restarted.confirm_native_save(restarted.pending_transaction_id(), fixture.game.game), "confirm recovered purchase");
}

void save_request_order_and_retry() {
    Fixture fixture("save-request-retry");
    fixture.game.deferred_save = true;
    fixture.game.fail_save_request = true;
    auto pending = fixture.file; pending += ".pending";
    fixture.game.before_save_request = [&] {
        State disk;
        good(read_state_file(fixture.file, disk), "profile must be durable before save request");
        require(disk.revision == fixture.game.requested_transaction && disk.purchased_points == 2
            && std::filesystem::exists(pending), "Native request starts only after both own after-image and journal exist.");
        require(fixture.game.game == fixture.game.requested_snapshot,
            "Native request receives the already-applied after-image.");
    };
    auto before = fixture.game.game;
    error(fixture.engine.buy_level(), Error::SavePending, "A failed save request leaves the committed purchase pending.");
    require(fixture.engine.pending_native_save() && !fixture.engine.recovery_required()
        && fixture.engine.state().purchased_points == 2 && fixture.game.save_requests == 1,
        "Request failure cannot roll back the committed pool or lose the receipt.");
    require(fixture.game.game.souls == before.souls - 1234 && fixture.game.applies == 1 && fixture.game.rollbacks == 0,
        "Request failure cannot refund or reapply the native purchase.");
    auto transaction = fixture.game.requested_transaction;
    auto after = fixture.game.requested_snapshot;
    error(fixture.engine.buy_level(), Error::SavePending, "A failed request still blocks a second charge.");
    fixture.game.fail_save_request = false;
    good(fixture.engine.retry_native_save_request(), "retry only the native save request");
    require(fixture.game.save_requests == 2 && fixture.game.requested_transaction == transaction
        && fixture.game.requested_snapshot == after && fixture.game.applies == 1 && fixture.game.game == after,
        "Save retry uses the same transaction and performs no gameplay mutation.");
    good(fixture.engine.confirm_native_save(transaction, after), "confirm successful retried save");
    require(!std::filesystem::exists(pending) && !fixture.engine.pending_native_save(), "Successful retry acknowledgement clears its receipt.");
    error(fixture.engine.retry_native_save_request(), Error::InvalidState, "Completed saves cannot be requested again through the core.");
}

void restart_after_native_save() {
    Fixture fixture("restart-after-save");
    fixture.game.deferred_save = true;
    auto souls_before = fixture.game.game.souls;
    good(fixture.engine.buy_level(), "purchase saved natively before receipt cleanup");
    auto native_saved_after = fixture.game.game;
    Engine restarted(fixture.game, fixture.file);
    error(restarted.load(), Error::RecoveryRequired, "A retained receipt is checked on startup.");
    good(restarted.recover(), "retain after-image when the new game loaded it from disk");
    require(restarted.state().purchased_points == 2 && fixture.game.game == native_saved_after
        && fixture.game.game.souls == souls_before - 1234, "Native saved after-image keeps one purchase without charging again.");
    good(restarted.recover(), "restart recovery is idempotent");
    require(restarted.state().purchased_points == 2, "Repeated restart recovery cannot issue more points.");
}

void durable_native_progression_import() {
    Fixture fixture("native-import-receipt");
    fixture.game.deferred_save = true;
    good(fixture.engine.buy_level(), "buy one unallocated shared point");
    good(fixture.engine.confirm_native_save(fixture.engine.pending_transaction_id(), fixture.game.game), "confirm shared purchase");
    auto before_native = fixture.game.game;
    fixture.game.game.soul_level = 4; ++fixture.game.game.stats[3]; fixture.game.game.souls -= 2345;
    auto after_native = fixture.game.game;
    auto applies = fixture.game.applies; auto rollbacks = fixture.game.rollbacks;
    fixture.game.fail_apply = true;
    error(fixture.engine.reconcile_native_progression(), Error::ExternalProgression, "A durable runtime import needs the real native preimage.");
    auto incorrect_before = before_native; ++incorrect_before.souls;
    error(fixture.engine.reconcile_native_progression(incorrect_before), Error::ExternalProgression, "A mismatching native debit cannot be guessed or imported.");
    good(fixture.engine.reconcile_native_progression(before_native), "record completed ordinary purchase");
    require(fixture.game.applies == applies && fixture.game.rollbacks == rollbacks && fixture.game.game == after_native,
        "Native import cannot reapply the purchase, charge twice, or refund it.");
    require(fixture.engine.state().purchased_points == 3 && unspent_points(fixture.engine.state(), 0) == 1,
        "Ordinary purchase preserves previous unspent points and advances the shared pool.");
    require(fixture.engine.pending_native_save(), "Imported native progression retains a disk-save receipt.");

    // The next process loads the native preimage: the original ordinary purchase
    // had not reached the native save file before the crash.
    fixture.game.game = before_native;
    Engine restarted(fixture.game, fixture.file);
    error(restarted.load(), Error::RecoveryRequired, "Native import receipt survives restart.");
    good(restarted.recover(), "restore old profile from captured ordinary-purchase preimage");
    require(restarted.state().purchased_points == 2 && fixture.game.game == before_native,
        "Native before-image restores only the profile, without refunding or modifying the game.");
    require(fixture.game.applies == applies && fixture.game.rollbacks == rollbacks,
        "Recovery of external native progression performs no game writes.");
}

void native_import_storage_failure() {
    Fixture fixture("native-import-failure");
    fixture.game.deferred_save = true;
    auto before_native = fixture.game.game;
    fixture.game.game.soul_level = 3; ++fixture.game.game.stats[4]; fixture.game.game.souls -= 1234;
    auto after_native = fixture.game.game;
    auto obstacle = fixture.file; obstacle += ".new";
    std::filesystem::create_directory(obstacle);
    error(fixture.engine.reconcile_native_progression(before_native), Error::RecoveryRequired,
        "Native import persistence failure must retain its receipt.");
    require(fixture.game.game == after_native && fixture.game.applies == 0 && fixture.game.rollbacks == 0,
        "An unrelated file failure cannot undo or refund a legitimate native purchase.");
    require(fixture.engine.state().purchased_points == 1 && fixture.engine.recovery_required(),
        "Failed import blocks further mutations without partially publishing the profile.");
    std::filesystem::remove(obstacle);
    Engine restarted(fixture.game, fixture.file);
    error(restarted.load(), Error::RecoveryRequired, "Failed native import journal is durable.");
    good(restarted.recover(), "publish native after-image after restart");
    require(restarted.state().purchased_points == 2 && fixture.game.game == after_native,
        "Recovery publishes exactly one imported purchase and charges nothing again.");
}

void equipment_only_swaps_and_progression() {
    Fixture f("equipment-only", SwapMode::EquipmentOnly);
    auto first=f.equipment();
    ItemIdentity arrow{900,400100,0,0}, bolt{901,400200,0,0}, quick{902,600100,0,0};
    f.game.inventory.insert(f.game.inventory.end(), {arrow,bolt,quick});
    first[14]=arrow;first[16]=bolt;first[27]=quick;
    auto second=first;second[3]=f.game.inventory[1];second[14]={};second[27]={};
    const auto original=f.game.game;
    good(f.engine.save_preset(0,"First",first),"save first gear page");
    good(f.engine.save_preset(4,"Fifth",second),"save fifth gear page");
    require(f.game.game==original,"Editing gear pages must leave the actor unchanged.");
    error(f.engine.buy_level(),Error::InvalidState,"Gear mode cannot buy levels.");
    error(f.engine.replace_allocation(0,{}),Error::InvalidState,"Gear mode cannot allocate stats.");
    error(f.engine.reconcile_native_progression(),Error::InvalidState,"Gear mode has no stat import.");
    // A legitimate vanilla level-up/respec must not bind gear to an old ledger.
    f.game.game.soul_level=31;f.game.game.stats={12,8,10,9,14,15,6,7,5};f.game.game.souls=321;
    const auto leveled=f.game.game;
    good(f.engine.activate(4),"activate fifth after ordinary native progression");
    require(f.game.game.equipment==second && f.engine.state().active_index==4,"Exact page five must be activated.");
    require(f.game.game.stats==leveled.stats && f.game.game.soul_level==leveled.soul_level && f.game.game.souls==leveled.souls,
        "Equipment activation must preserve current native stats, souls and SL.");
    Engine loaded(f.game,f.file,SwapMode::EquipmentOnly);
    good(loaded.load(),"reload equipment pages after native progression");
    good(loaded.activate(0),"switch back to first, including ammo and quick slots");
    require(f.game.game.equipment==first && f.game.game.stats==leveled.stats && f.game.game.souls==321 && f.game.game.soul_level==31,
        "Repeated gear swaps must never restore the old baseline or create stat points.");
    auto revision=loaded.state().revision;auto before=f.game.game;auto applies=f.game.applies;
    f.game.inventory.erase(f.game.inventory.begin()+1);
    error(loaded.activate(4),Error::MissingItem,"Missing saved instance must reject gear swap.");
    require(loaded.state().revision==revision && f.game.game==before && f.game.applies==applies,"Missing-item refusal must be read-only.");
    State state;
    error(read_state_file(f.file,state),Error::CorruptFile,"Full-build reader must reject equipment file kind.");
    good(read_state_file(f.file,state,SwapMode::EquipmentOnly),"equipment reader");
    Fixture full("full-file-kind");
    error(read_state_file(full.file,state,SwapMode::EquipmentOnly),Error::CorruptFile,"Equipment reader must reject stat profile kind.");
}

void equipment_only_native_save_and_recovery() {
    Fixture f("equipment-save",SwapMode::EquipmentOnly);
    good(f.engine.save_preset(1,"Second",f.equipment()),"save second");
    f.game.deferred_save=true;
    f.game.game.souls=8765;f.game.game.stats[4]=40;f.game.game.soul_level=42;
    auto before=f.game.game;
    good(f.engine.activate(1),"gear swap with correlated save");
    auto after=f.game.game;auto tx=f.engine.pending_transaction_id();
    require(tx && f.game.requested_snapshot==after && f.engine.pending_native_save(),"Gear mutation must wait for a correlated native save.");
    error(f.engine.activate(0),Error::SavePending,"Another swap must wait for save confirmation.");
    error(f.engine.confirm_native_save(tx+1,after),Error::InvalidState,"Wrong receipt cannot acknowledge gear swap.");
    auto wrong=after;wrong.equipment[3]={};
    error(f.engine.confirm_native_save(tx,wrong),Error::AdapterFailure,"Different equipment cannot confirm gear journal.");
    auto applies=f.game.applies;
    f.game.game=before;
    Engine restarted(f.game,f.file,SwapMode::EquipmentOnly);
    error(restarted.load(),Error::RecoveryRequired,"Gear save journal must survive a restart.");
    good(restarted.recover(),"recover native preimage using gear journal");
    require(f.game.game==before && f.game.applies==applies && restarted.state().active_index==0,
        "Gear recovery must restore only the profile, never the actor.");
    good(restarted.activate(1),"retry gear switch after recovery");
    f.game.game.souls+=150;f.game.game.stats[1]+=1;f.game.game.soul_level+=1;
    good(restarted.confirm_native_save(restarted.pending_transaction_id(),f.game.game),"confirm equipment save after ordinary native progression");
    require(!restarted.pending_native_save(),"Matching receipt must retire gear journal.");
    // A second crash with a native saved after-image chooses the other endpoint.
    auto other=f.equipment();other[3]=f.game.inventory[1];
    good(restarted.save_preset(3,"Fourth",other),"save fourth page");
    good(restarted.activate(3),"switch fourth before restart");
    // Native progression is outside the gear journal's ownership, even if it
    // differs after restart. Recovery must never restore its old values.
    f.game.game.souls+=55;f.game.game.stats[2]+=3;f.game.game.soul_level+=3;
    auto saved=f.game.game;applies=f.game.applies;
    Engine saved_restart(f.game,f.file,SwapMode::EquipmentOnly);
    error(saved_restart.load(),Error::RecoveryRequired,"Saved after-image still has pending receipt.");
    f.game.game.equipment[10]={};
    error(saved_restart.recover(),Error::RecoveryRequired,"A mixed equipment image must remain blocked.");
    require(f.game.applies==applies,"Ambiguous gear recovery cannot write the game.");
    f.game.game=saved;
    good(saved_restart.recover(),"recover gear after-image");
    require(saved_restart.state().active_index==3 && f.game.game==saved && f.game.applies==applies,
        "Saved gear after-image must recover without writing native stats or equipment.");
}

void equipment_only_failure_rollback() {
    Fixture f("equipment-rollback",SwapMode::EquipmentOnly);
    good(f.engine.save_preset(2,"Third",f.equipment()),"save third");
    f.game.game.stats[6]=18;f.game.game.soul_level=77;f.game.game.souls=33;
    auto before=f.game.game;auto revision=f.engine.state().revision;
    auto obstacle=f.file;obstacle+=".new";
    f.game.after_apply=[&] {std::filesystem::create_directory(obstacle);};
    error(f.engine.activate(2),Error::RecoveryRequired,"Failed profile write must retain journal if old profile cannot be flushed.");
    require(f.game.game==before && f.game.rollbacks==1 && f.engine.state().revision==revision,
        "Equipment rollback must preserve native progression and reverse only this swap.");
    std::filesystem::remove(obstacle);
    Engine restarted(f.game,f.file,SwapMode::EquipmentOnly);
    error(restarted.load(),Error::RecoveryRequired,"Failed gear commit retains recovery evidence.");
    good(restarted.recover(),"recover rolled-back gear transaction");
    require(f.game.game==before && restarted.state().revision==revision,"Recovery may not replace stats with the gear baseline.");
}

void queued_save_does_not_block_equipment() {
    require(native::NativeSaveState{0,false,false}.idle(),"Idle save system must allow equipment mutation.");
    require(native::NativeSaveState{0,false,true}.idle(),"Queued cooldown request has not serialized and cannot block equipment.");
    require(!native::NativeSaveState{1,true,false}.idle(),"Active serialization must block equipment mutation.");
    require(!native::NativeSaveState{1,false,true}.idle(),"A non-idle native operation must remain blocked.");
    require(!native::NativeSaveState{0,true,true}.idle(),"Active polling must remain blocked even if operation is zero.");
}

void native_menus_block_build_mutation() {
    native::NativeMenuState menu;
    require(!menu.world(),"Missing native context must fail closed.");
    menu.verified=true;
    require(menu.world(),"Verified idle type0 with closed Ingame menu is gameplay.");
    menu.ingame_menu=true;
    require(!menu.world(),"Ordinary Equipment also uses type0 and must still block swaps.");
    Fixture f("native-menu-swap",SwapMode::EquipmentOnly);
    good(f.engine.save_preset(1,"Second",f.equipment()),"save gear page before menu opens");
    auto before=f.game.game;auto revision=f.engine.state().revision;auto applies=f.game.applies;
    f.game.context.can_switch=menu.world();
    error(f.engine.activate(1),Error::UnsafeSwitch,"Opening ordinary Equipment must reject native mutation.");
    require(f.game.game==before && f.game.applies==applies && f.engine.state().revision==revision,
        "Blocked menu swap must not reach the adapter or commit a profile revision.");
    auto journal=f.file;journal+=".pending";
    require(!std::filesystem::exists(journal),"Blocked menu keys cannot create a transaction journal.");
    menu.ingame_menu=false;menu.transition=true;
    require(!menu.world(),"Pending opening/closing jobs must block gear mutation.");
    menu.transition=false;menu.event_type=10;
    require(!menu.world(),"Bonfire event menu must block hotkey swaps.");
    menu.event_type=13;require(!menu.world(),"Herald event menu must block hotkey swaps.");
    menu.event_type=1;require(!menu.world(),"Other event menus must fail closed.");
    menu.event_type=0;f.game.context.can_switch=menu.world();
    good(f.engine.activate(1),"fresh gameplay request after closing menu");
    require(f.game.game.equipment==f.equipment(),"Normal gameplay activation must remain usable.");
}

void native_menu_keys_do_not_replay_after_close() {
    runtime::WorldSwitchGate gate;runtime::BuildKeyLatch keys;
    std::array<bool,PresetCount> pressed{};
    auto poll=[&](bool clear,std::uint64_t now) {
        const bool allowed=gate.poll(clear,now);
        return keys.poll(pressed,false,allowed,allowed);
    };
    require(poll(true,1000).kind==runtime::BuildKeyKind::None,"Prime keys during stable-world warmup.");
    poll(true,1250);
    pressed[1]=true;
    require(poll(false,1300).kind==runtime::BuildKeyKind::None,"Digit in ordinary Equipment must be consumed.");
    require(poll(false,1400).kind==runtime::BuildKeyKind::None,"Holding a digit in the picker must remain blocked.");
    require(poll(true,1500).kind==runtime::BuildKeyKind::None,"Menu closing must start a fresh grace period.");
    require(poll(true,1750).kind==runtime::BuildKeyKind::None,"Held digit cannot replay after native cleanup.");
    pressed[1]=false;poll(true,1800);pressed[1]=true;
    auto request=poll(true,1810);
    require(request.kind==runtime::BuildKeyKind::Direct && request.preset==1,"A fresh digit in gameplay must still select its exact page.");
    pressed[1]=false;poll(false,1900);poll(true,2000);pressed[0]=true;
    require(poll(true,2249).kind==runtime::BuildKeyKind::None,"Keys during the post-menu graphics interval must be consumed.");
    require(poll(true,2250).kind==runtime::BuildKeyKind::None,"Finishing the grace period must not replay consumed input.");
}

void initial_equipment_is_first_build() {
    for (const auto mode : {SwapMode::EquipmentOnly,SwapMode::FullBuild}) {
        const auto directory=std::filesystem::path("tests")/"core-temp"/
            (mode==SwapMode::EquipmentOnly ? "initial-gear-only" : "initial-full-build");
        remove_test_directory(directory);std::filesystem::create_directories(directory);
        const auto file=directory/"builds.dat";
        FakeGame game;
        for(std::size_t slot=0;slot<EquipmentCount;++slot) {
            ItemIdentity item{1000+slot,static_cast<std::uint32_t>(700000+slot),0,0};
            game.inventory.push_back(item);game.game.equipment[slot]=item;
        }
        const auto original=game.game;
        game.deferred_save=true;
        Engine engine(game,file,mode);ClassBase base;base.stats.fill(6);base.level=1;
        good(engine.initialize(base),"capture first build on profile creation");
        require(engine.state().active_index==0 && engine.state().revision==0 && ready(engine.state(),0),
            "Captured Build1 must be active/configured without a native transaction.");
        require(engine.state().presets[0].equipment==original.equipment,"All28 initial native equipment slots must be captured exactly.");
        for(std::size_t page=1;page<PresetCount;++page)
            require(!engine.state().presets[page].configured && engine.state().presets[page].equipment==Equipment{},
                "Only pages2..5 must start empty and unconfigured.");
        require(game.game==original && game.applies==0 && game.rollbacks==0 && game.save_requests==0,
            "Initial capture must not equip items, change the actor or request a native save.");
        game.game.equipment[0]={};
        Engine loaded(game,file,mode);good(loaded.load(),"load initial snapshot after native gear changed");
        require(loaded.state().presets[0].equipment==original.equipment,"Reload must preserve the original snapshot instead of recapturing current gear.");
        good(loaded.activate(0),"activate original Build1 without editing it first");
        require(game.game==original && loaded.pending_native_save(),"Build1 must restore its exact initial gear and use the ordinary save protocol.");
        good(loaded.confirm_native_save(loaded.pending_transaction_id(),game.game),"confirm initial build activation");
        auto edited=original.equipment;edited[3]={};
        good(loaded.save_preset(0,"Edited first",edited),"edit captured Build1 later at bonfire");
        Engine reloaded(game,file,mode);good(reloaded.load(),"reload edited first page");
        require(reloaded.state().presets[0].equipment==edited,"User edits to Build1 must never be overwritten by automatic capture.");
        error(reloaded.initialize(base),Error::InvalidState,"Initialization cannot reset an existing profile or its edited Build1.");
        remove_test_directory(directory);
    }
}
void shared_levels_initial_credit_and_import() {
    const auto directory=std::filesystem::path("tests")/"core-temp"/"shared-import";
    remove_test_directory(directory);std::filesystem::create_directories(directory);
    FakeGame game;game.game.soul_level=25;game.game.stats.fill(6);game.game.stats[0]=28;
    game.game.equipment[3]=game.inventory[0];
    ClassBase base;base.stats.fill(6);base.level=3;
    const auto original=game.game;
    const auto source=directory/"gear.builds",target=directory/"shared.builds";
    Engine gear(game,source,SwapMode::EquipmentOnly);good(gear.initialize(base),"existing equipment profile");
    Equipment second{};second[3]=game.inventory[1];
    good(gear.save_preset(1,"Saved second",second),"preserve second equipment page");
    auto bytes=[](const std::filesystem::path& p) {std::ifstream f(p,std::ios::binary);return std::vector<char>(std::istreambuf_iterator<char>(f),{});};
    const auto original_source=bytes(source);const auto applies=game.applies;
    Engine shared(game,target,SwapMode::SharedLevels);good(shared.initialize(base,source),"import gear pages without actor changes");
    require(game.game==original && game.applies==applies && game.save_requests==0,"Migration must not mutate or save the native actor.");
    require(bytes(source)==original_source,"Migration must preserve the original gear file byte for byte.");
    require(shared_level(shared.state())==25 && shared.state().active_index==0,"Import must preserve exact native pricing SL and start on original Build1.");
    require(effective_stats(shared.state(),0)==original.stats && unspent_points(shared.state(),0)==0,"Build1 must keep its original allocated stats.");
    for(std::size_t page=1;page<PresetCount;++page) {
        Stats ones;ones.fill(1);
        require(effective_stats(shared.state(),page)==ones && allocated_points(shared.state().presets[page])==0 &&
            preset_base_level(shared.state(),page)==1,
            "Pages2..5 must start at all-one stats and level1 with zero allocated points.");
        require(unspent_points(shared.state(),page)==67,"Initial free credit is class stat sum minus9 plus22 existing purchased levels.");
        require(shared.state().presets[page].equipment==gear.state().presets[page].equipment &&
            shared.state().presets[page].configured==gear.state().presets[page].configured,"Every imported equipment page must be preserved.");
    }
    Engine reload(game,target,SwapMode::SharedLevels);good(reload.load(),"reload shared credit");
    require(unspent_points(reload.state(),4)==67 && reload.state().presets[1].name=="Saved second","Initial credit and gear names must be durable.");
    State state;error(read_state_file(target,state,SwapMode::EquipmentOnly),Error::VersionMismatch,"Shared kind/version cannot be read as gear.");
    error(read_state_file(source,state,SwapMode::SharedLevels),Error::VersionMismatch,"Gear files cannot silently become shared profiles.");
    error(reload.initialize(base,source),Error::InvalidState,"Reload/reinitialization must never grant initial points twice.");
    std::ofstream(source.string()+".pending").put('x');
    Engine pending(game,directory/"blocked.builds",SwapMode::SharedLevels);
    error(pending.initialize(base,source),Error::RecoveryRequired,"Import with an equipment journal must fail without deleting it.");
    require(std::filesystem::exists(source.string()+".pending") && game.game==original,"Source journal and native actor must be preserved.");
    remove_test_directory(directory);
}

void shared_levels_active_allocation_and_unspent_switch() {
    Fixture fixture("shared-active",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    good(engine.save_preset(1,"Second",fixture.equipment()),"configure second page");
    require(ready(engine.state(),1,SwapMode::SharedLevels) && unspent_points(engine.state(),1)==46,
        "An unallocated configured page must be selectable so its points can be allocated later.");
    const auto souls=game.game.souls;const auto level=game.game.soul_level;
    game.context.at_herald=true;Stats allocation{};allocation[1]=1;
    const auto revision=engine.state().revision;const auto before=game.game;
    error(engine.replace_allocation(1,allocation),Error::InactivePreset,"Herald must reject allocation of an inactive page.");
    require(game.game==before && engine.state().revision==revision,"Rejected inactive edit cannot mutate the ledger or actor.");
    game.context.at_herald=false;game.context.at_bonfire=false;
    good(engine.activate(1),"switch to unallocated second page");
    require(game.game.stats==preset_base_stats(engine.state(),1) && game.game.equipment==fixture.equipment(),"Switch must apply the selected page's existing allocation and all gear.");
    game.context.at_herald=true;good(engine.replace_allocation(1,allocation),"allocate the now active second page");
    require(game.game.stats[1]==2 && unspent_points(engine.state(),1)==45 && unspent_points(engine.state(),2)==46,
        "Spending active points must not spend another page's balance.");
    require(game.game.souls==souls && game.game.soul_level==level,"Herald allocation cannot charge souls or buy a level when using free credit.");
    const auto allocated=game.game;
    error(engine.reconcile_native_progression(),Error::InvalidState,"Shared mode must never import a vanilla purchase.");
    require(game.game==allocated,"Refused ordinary import must not restore old stats or souls.");
    game.context.at_herald=false;good(engine.activate(0),"return to original first build");
    require(game.game.stats[0]==7 && game.game.stats[1]==6,"Build1 must preserve its original stats independently.");
}

void shared_levels_quotes_and_purchase() {
    Fixture fixture("shared-quotes",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;LevelQuote quote;
    const auto original=game.game;
    good(engine.quote_level(quote),"read native quote");
    require(quote.cost==1234 && quote.soul_level==2 && game.game==original && game.applies==0,"Quote must be read-only and use actual pricing SL.");
    game.prices[2]=1235;
    error(engine.buy_level(quote),Error::StaleQuote,"A changed native price must not be silently charged.");
    require(engine.state().revision==0 && game.game==original,"A stale price cannot charge or credit points.");
    good(engine.quote_level(quote),"refresh quote");good(engine.buy_level(quote),"buy exactly one shared level");
    require(game.game.souls==original.souls-1235 && game.game.soul_level==3 && game.game.stats==original.stats,
        "Purchase must debit once and advance only the shared pricing level, without allocating stats.");
    require(unspent_points(engine.state(),0)==1,"Build1 gets one newly purchased point.");
    for(std::size_t page=1;page<PresetCount;++page)
        require(unspent_points(engine.state(),page)==47,"Every initially unallocated page gets exactly one new point.");
    const auto after=game.game;error(engine.buy_level(quote),Error::StaleQuote,"A confirmation must not purchase twice.");
    require(game.game==after,"Repeated confirmation cannot debit twice.");
    good(engine.quote_level(quote),"next level quote");require(quote.soul_level==3 && quote.cost==2345,"Next price must follow shared native SL.");
    game.game.souls=0;error(engine.buy_level(quote),Error::InsufficientSouls,"Current souls must be checked at confirmation.");
}

void shared_levels_save_receipts_and_recovery() {
    Fixture fixture("shared-save",SwapMode::SharedLevels);
    auto& game=fixture.game;auto& engine=fixture.engine;game.deferred_save=true;
    const auto original=game.game;good(engine.buy_level(),"purchase with durable native receipt");
    require(engine.pending_native_save() && std::filesystem::exists(fixture.file.string()+".pending"),"Native purchase must retain its shared-kind journal until the correlated save.");
    error(engine.buy_level(),Error::SavePending,"Pending purchase cannot be repeated.");
    error(engine.confirm_native_save(engine.pending_transaction_id()+1,game.game),Error::InvalidState,"Wrong receipt cannot acknowledge a level purchase.");
    // Restart with native disk still at the before-image. Recover our sidecar
    // only, without refunding or rewriting the actor.
    game.game=original;const auto applies=game.applies;
    Engine restarted(game,fixture.file,SwapMode::SharedLevels);
    error(restarted.load(),Error::RecoveryRequired,"Interrupted shared purchase must require recovery.");
    good(restarted.recover(),"recover original native endpoint");
    require(game.game==original && game.applies==applies && unspent_points(restarted.state(),1)==46,
        "Preimage recovery must remove no initial credit and must grant no purchased point.");
    good(restarted.buy_level(),"purchase after recovery");
    good(restarted.confirm_native_save(restarted.pending_transaction_id(),game.game),"confirm matching save");
    Engine loaded(game,fixture.file,SwapMode::SharedLevels);good(loaded.load(),"load confirmed shared purchase");
    require(unspent_points(loaded.state(),0)==1 && unspent_points(loaded.state(),4)==47,"Initial and purchased credits must both survive restart.");
}

void shared_levels_credit_uses_actual_level() {
    for (const auto level : {3u,25u,40u,100u,838u}) {
        const auto directory=std::filesystem::path("tests")/"core-temp"/("shared-credit-"+std::to_string(level));
        remove_test_directory(directory);std::filesystem::create_directories(directory);
        FakeGame game;ClassBase base;base.stats.fill(6);base.level=3;
        // Keep the fixture's class progression within native 99 caps.
        game.game.stats=base.stats;game.game.soul_level=level;
        auto remaining=level-base.level;
        for(auto& stat : game.game.stats) {
            const auto spent=std::min<std::uint32_t>(remaining,StatCap-stat);stat+=spent;remaining-=spent;
        }
        // The synthetic six-per-stat class has capacity837, enough for835.
        require(remaining==0,"Fixture stats must match native progression.");
        Engine shared(game,directory/"shared.builds",SwapMode::SharedLevels);
        good(shared.initialize(base),"initialize stat credit for arbitrary existing level");
        require(shared_level(shared.state())==level && unspent_points(shared.state(),0)==0,"Build1/native SL must remain unchanged.");
        for(std::size_t page=1;page<PresetCount;++page)
            require(unspent_points(shared.state(),page)==45+static_cast<std::int32_t>(level)-3,"Credit must equal45 starting stat increments plus existing purchased levels.");
        if(level==838)error(shared.buy_level(),Error::StatLimit,"Native shared-level cap still applies to purchases.");
        remove_test_directory(directory);
    }
}

void shared_ui_retains_real_equipment_swaps() {
    require(runtime::actor_swap_mode(true,true)==SwapMode::EquipmentOnly &&
        runtime::actor_swap_mode(false,true)==SwapMode::EquipmentOnly,
        "Shared UI diagnostics must never route actor swaps through full stat activation.");
    require(runtime::actor_swap_mode(true,true,true)==SwapMode::SharedLevels,
        "Only the explicit live progression gate may select actor stat transactions.");
    Fixture fixture("shared-ui-gear",runtime::actor_swap_mode(true,true));
    auto& game=fixture.game;auto& gear=fixture.engine;
    ClassBase base;base.stats.fill(6);base.level=1;
    const auto model_file=fixture.directory/"shared-model.builds";
    Engine model(game,model_file,SwapMode::SharedLevels);good(model.initialize(base,fixture.file),"initialize separate UI point ledger");
    game.block_statistics=true;game.deferred_save=true;
    const auto original=game.game;
    good(gear.save_preset(1,"Second",fixture.equipment()),"save second gear page during shared UI diagnostics");
    good(gear.activate(1),"digit2 must still switch actual gear with native stat gate closed");
    require(game.game.equipment==fixture.equipment() && game.game.stats==original.stats &&
        game.game.soul_level==original.soul_level && game.game.souls==original.souls,
        "UI testing cannot disable proven equipment swaps or change any progression.");
    require(gear.pending_native_save(),"Equipment swap must retain its ordinary native receipt protocol.");
    good(gear.confirm_native_save(gear.pending_transaction_id(),game.game),"acknowledge real equipment save");
    require(model.state().active_index==0 && unspent_points(model.state(),1)==46,
        "A gear-only selection cannot be recorded as a completed stat activation or consume preview points.");
    State projected=model.state();projected.active_index=gear.state().active_index;
    Stats tentative{};tentative[1]=47;AllocationQuote preview;
    good(quote_shared_allocation(game,projected,projected.active_index,tentative,preview),"plan native UI costs without actor writes");
    require(preview.new_levels==1 && preview.cost==1234 && game.game.stats==original.stats,
        "UI and Engine must share the same native-cost planner, without treating a projected selection as a live stat activation.");
    const auto before=game.game;
    error(model.buy_level(),Error::AdapterFailure,"UI model cannot buy an actual level through the closed native gate.");
    require(game.game==before && model.state().purchased_points==1 && !model.recovery_required(),
        "Refused diagnostic purchase must neither charge souls nor grant points nor leave an ambiguous journal.");
    good(gear.activate(0),"digit1 must restore original gear during shared UI testing");
    good(gear.confirm_native_save(gear.pending_transaction_id(),game.game),"acknowledge return gear save");
    require(game.game==original,"The accepted1->2->1 gear path must remain intact.");
}

void herald_shared_purchase_and_free_points() {
    Fixture fixture("herald-shared-buy",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    good(engine.buy_level(),"buy one shared point at bonfire first");
    game.context.at_bonfire=false;game.context.at_herald=true;
    Stats allocation{};allocation[0]=4;AllocationQuote quote;
    good(engine.quote_allocation(0,allocation,quote),"quote mixed free and paid Herald allocation");
    require(quote.new_levels==2 && quote.cost==2345+3456,
        "Herald must spend existing balance first and quote only two additional native levels.");
    const auto before=game.game;const auto applies=game.applies;
    good(engine.allocate_and_buy(quote),"buy and allocate selected stats at Herald atomically");
    require(game.game.souls==before.souls-2345-3456 && game.game.soul_level==5 && game.game.stats[0]==10,
        "Herald must debit exact native prices once and allocate only the active build.");
    require(game.applies==applies+1 && unspent_points(engine.state(),0)==0,
        "The combined debit, shared credit and active allocation must use one transaction.");
    for(std::size_t page=1;page<PresetCount;++page)
        require(unspent_points(engine.state(),page)==49 && allocated_points(engine.state().presets[page])==0,
            "All other builds receive the purchased points without allocating any of their stats.");
    const auto after=game.game;error(engine.allocate_and_buy(quote),Error::StaleQuote,"Repeated Herald confirmation must not charge again.");
    require(game.game==after,"A repeated confirmation must preserve the actor.");
    allocation[0]=3;good(engine.quote_allocation(0,allocation,quote),"quote redistribution with no new purchase");
    require(quote.new_levels==0 && quote.cost==0,"Existing purchased points are free to redistribute.");
    good(engine.allocate_and_buy(quote),"apply redistribution with no debit");
    require(game.game.souls==after.souls && game.game.soul_level==5 && unspent_points(engine.state(),0)==1,
        "Returning one allocated point must not buy, charge or refund a native level.");
    allocation[1]=1;game.game.souls=0;good(engine.quote_allocation(0,allocation,quote),"quote free existing point with zero souls");
    good(engine.allocate_and_buy(quote),"spend the free point with no souls");
    require(game.game.souls==0 && game.game.soul_level==5 && unspent_points(engine.state(),4)==49,
        "Spending an existing free point must not duplicate credit to other builds.");
}

void herald_purchase_quotes_and_safety() {
    Fixture fixture("herald-shared-quote",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    Stats allocation{};allocation[0]=2;AllocationQuote quote;
    error(engine.quote_allocation(0,allocation,quote),Error::NotAtHerald,"Herald purchase cannot be quoted from arbitrary gameplay.");
    game.context.at_herald=true;
    error(engine.quote_allocation(1,allocation,quote),Error::InactivePreset,"Herald must not purchase or allocate for an inactive build.");
    good(engine.quote_allocation(0,allocation,quote),"quote one purchased point");
    const auto before=game.game;game.prices[2]=1235;
    error(engine.allocate_and_buy(quote),Error::StaleQuote,"Changed native price must require a fresh confirmation.");
    require(game.game==before && engine.state().revision==0,"Stale Herald quote cannot debit souls or grant points.");
    good(engine.quote_allocation(0,allocation,quote),"refresh native price");
    game.game.souls=0;error(engine.allocate_and_buy(quote),Error::InsufficientSouls,"Herald purchase must check actual souls at confirmation.");
    allocation[0]=94;error(engine.quote_allocation(0,allocation,quote),Error::StatLimit,"Herald cannot quote a stat above99.");
    allocation[0]=-1;error(engine.quote_allocation(0,allocation,quote),Error::StatLimit,"Herald cannot quote a stat below its class baseline.");
}

void herald_combined_purchase_receipts_and_rollback() {
    Fixture fixture("herald-shared-save",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    game.context.at_herald=true;game.deferred_save=true;
    Stats allocation{};allocation[1]=2;AllocationQuote quote;
    good(engine.quote_allocation(0,allocation,quote),"quote combined transaction");
    const auto before=game.game;game.fail_apply=true;game.partial_apply=true;
    error(engine.allocate_and_buy(quote),Error::AdapterFailure,"Partial combined purchase must surface its native failure.");
    require(game.game==before && engine.state().purchased_points==1 && !engine.recovery_required(),
        "Owned rollback must restore the failed debit without granting points or allocation.");
    game.fail_apply=false;game.partial_apply=false;
    good(engine.allocate_and_buy(quote),"retry combined transaction after owned rollback");
    require(engine.pending_native_save() && game.save_requests==1,
        "Combined Herald purchase must hold one shared journal until its matching native save.");
    error(engine.allocate_and_buy(quote),Error::StaleQuote,"Old confirmation must not repeat a pending combined purchase.");
    good(engine.confirm_native_save(engine.pending_transaction_id(),game.game),"confirm exact shared save receipt");
    Engine loaded(game,fixture.file,SwapMode::SharedLevels);good(loaded.load(),"reload completed combined purchase");
    require(loaded.state().presets[0].allocated==allocation && unspent_points(loaded.state(),1)==47,
        "Selected allocation and all other pages' credits must both survive restart.");
}

void same_shared_ledger(const State& actual,const State& expected) {
    require(actual.character_id==expected.character_id && actual.class_base==expected.class_base &&
        actual.class_level==expected.class_level && actual.purchased_points==expected.purchased_points &&
        actual.active_index==expected.active_index && actual.secondary_unit_base==expected.secondary_unit_base,
        "Reload restoration must preserve shared ledger identity, baseline policy and purchases.");
    for(std::size_t page=0;page<PresetCount;++page) {
        const auto& a=actual.presets[page];const auto& b=expected.presets[page];
        require(a.name==b.name && a.equipment==b.equipment && a.allocated==b.allocated &&
            a.configured==b.configured && a.initial_points==b.initial_points &&
            unspent_points(actual,page)==unspent_points(expected,page),
            "Reload restoration cannot grant, spend, redistribute or rename any page.");
    }
}

void shared_reload_restores_only_pricing_level() {
    const auto directory=std::filesystem::path("tests")/"core-temp"/"shared-reload-level";
    remove_test_directory(directory);std::filesystem::create_directories(directory);
    // Independent page levels must retain their credit when native SL rebuilds.
    // Also cover unspent points -> a native level below the shared level.
    for(const auto spent : {0,22,54}) {
        const auto file=directory/(std::to_string(spent)+".builds");
        FakeGame game;ClassBase base;base.stats.fill(6);base.level=3;
        game.game.soul_level=55;game.game.stats=base.stats;game.game.stats[0]+=52;
        Engine original(game,file,SwapMode::SharedLevels);good(original.initialize(base),"initialize real class3/SL55 model");
        good(original.save_preset(1,"Second",Equipment{}),"configure reload page");
        game.context.at_bonfire=false;good(original.activate(1),"activate independent credit page");
        game.context.at_herald=true;Stats allocation{};allocation[1]=spent;
        good(original.replace_allocation(1,allocation),"allocate part or all of SL-minus-one credit");
        game.context.at_herald=false;
        const auto ledger=original.state();const auto intended=game.game;
        game.game.soul_level=static_cast<std::uint32_t>(native_stat_level(base,game.game.stats));const auto loaded=game.game;game.deferred_save=true;
        Engine restarted(game,file,SwapMode::SharedLevels);
        error(restarted.load(),Error::ExternalProgression,"Load must expose the derived SL mismatch without writing.");
        const auto applies=game.applies;
        good(restarted.restore_shared_level_after_load(),"restore separate shared pricing level after reload");
        require(game.game==intended && game.applies==applies+1 && loaded.souls==game.game.souls,
            "Only SL may change: stats, all gear and souls must remain exact.");
        same_shared_ledger(restarted.state(),ledger);
        require(restarted.state().revision==ledger.revision+1 && restarted.pending_native_save() && game.save_requests==1,
            "Level restoration needs one durable transaction and native save receipt.");
        error(restarted.restore_shared_level_after_load(),Error::SavePending,"Restoration cannot duplicate a pending transaction.");
        // This journal moves no souls, so they may differ (see
        // foreign_souls_do_not_block_a_switch). Every owned value stays exact.
        for(const int field : {0,1,2,3}) {
            auto wrong=game.game;
            if(field==0)++wrong.stats[3];else if(field==1)++wrong.soul_level;
            else if(field==2)wrong.equipment[27]=game.inventory[2];else wrong.character_id="other";
            error(restarted.confirm_native_save(restarted.pending_transaction_id(),wrong),Error::AdapterFailure,
                "Matching transaction ID with a wrong owned value is not a save receipt.");
        }
        good(restarted.confirm_native_save(restarted.pending_transaction_id(),game.game),"confirm exact SL-only save");
        good(restarted.restore_shared_level_after_load(),"restoring an already correct SL is idempotent");
        require(game.applies==applies+1 && game.save_requests==1,"Correct SL cannot cause a repeated apply or save.");
        // A second restart can rebuild the level again. Never treat it as new
        // vanilla progression and repeatedly credit every page.
        game.game.soul_level=static_cast<std::uint32_t>(native_stat_level(base,game.game.stats));
        Engine again(game,file,SwapMode::SharedLevels);error(again.load(),Error::ExternalProgression,"second derived reload");
        good(again.restore_shared_level_after_load(),"restore another reload without granting any points");
        same_shared_ledger(again.state(),ledger);
        good(again.confirm_native_save(again.pending_transaction_id(),game.game),"confirm second restoration");
    }
    remove_test_directory(directory);
}

void shared_reload_rejects_unowned_changes() {
    Fixture fixture("shared-reload-refuse",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    good(engine.buy_level(),"create an unspent shared point on Build1");
    const auto ledger=engine.state();const auto intended=game.game;
    game.game.soul_level=2;const auto derived=game.game;const auto applies=game.applies;
    const auto refused=[&](Error expected,const char* detail) {
        const auto actor=game.game;
        error(engine.restore_shared_level_after_load(),expected,detail);
        require(game.game==actor && game.applies==applies && engine.state().revision==ledger.revision &&
            !std::filesystem::exists(fixture.file.string()+".pending"),"Refusal must leave actor/profile/journal untouched.");
        same_shared_ledger(engine.state(),ledger);
    };
    game.context.can_switch=false;refused(Error::UnsafeSwitch,"ordinary menu/transition must defer restoration");
    game.context.can_switch=true;game.context.alive=false;refused(Error::UnsafeSwitch,"dead actor must defer restoration");
    game.context.alive=true;
    game.game.character_id="other";refused(Error::WrongCharacter,"wrong character cannot restore a profile's SL");game.game=derived;
    ++game.game.stats[0];refused(Error::ExternalProgression,"changed attributes cannot be repaired");game.game=derived;
    game.game.equipment[27]=game.inventory[0];refused(Error::ExternalProgression,"all28 slots must match, including quick items");game.game=derived;
    game.game.soul_level=4;refused(Error::ExternalProgression,"unexplained higher SL must not be imported or overwritten");game.game=derived;
    game.block_statistics=true;
    error(engine.restore_shared_level_after_load(),Error::AdapterFailure,"closed native stat gate must prevent restoration");
    require(game.game==derived && engine.state().revision==ledger.revision && !engine.recovery_required(),
        "Closed gate cannot mutate the actor, ledger or leave a journal.");
    same_shared_ledger(engine.state(),ledger);
    require(game.rollbacks==1,"A rejected adapter apply still needs its owned rollback protocol.");
    // The adapter was invoked once but no actor mutation or ledger grant occurred.
    require(game.applies==applies+1,"Exactly one refused apply was attempted.");
    game.block_statistics=false;good(engine.restore_shared_level_after_load(),"restore after native gate opens");
    require(game.game==intended,"Shared SL restoration must retain all ordinary souls and stats.");
    for(const auto mode : {SwapMode::FullBuild,SwapMode::EquipmentOnly}) {
        Fixture other(mode==SwapMode::FullBuild ? "reload-full-refuse" : "reload-gear-refuse",mode);
        error(other.engine.restore_shared_level_after_load(),Error::InvalidState,"Other modes cannot rewrite SL on load.");
        require(other.game.applies==0,"Other mode rejection must not invoke the adapter.");
    }
}

void shared_reload_pending_recovery_endpoints() {
    for(const bool saved_after : {false,true}) {
        Fixture fixture(saved_after ? "shared-reload-after" : "shared-reload-before",SwapMode::SharedLevels);
        auto& game=fixture.game;auto& engine=fixture.engine;
        good(engine.save_preset(1,"Second",fixture.equipment()),"configure recovery page");
        game.context.at_bonfire=false;good(engine.activate(1),"activate recovery page");
        const auto before=game.game;const auto before_ledger=engine.state();
        game.context.at_herald=true;game.deferred_save=true;Stats allocation{};allocation[0]=1;
        good(engine.replace_allocation(1,allocation),"commit allocation with native save still pending");
        const auto after=game.game;const auto after_ledger=engine.state();
        game.context.at_herald=false;game.game=saved_after ? after : before;
        game.game.soul_level=static_cast<std::uint32_t>(native_stat_level(
            {engine.state().class_base,engine.state().class_level},game.game.stats));const auto loaded=game.game;const auto applies=game.applies;
        Engine restarted(game,fixture.file,SwapMode::SharedLevels);
        error(restarted.load(),Error::RecoveryRequired,"Restart must recover pending intent before SL restoration.");
        error(restarted.restore_shared_level_after_load(),Error::RecoveryRequired,"Pending intent cannot be bypassed by restoring SL.");
        // A changed stat or quick slot is ambiguous even when level is canonical.
        // Souls are not: this allocation moved none.
        ++game.game.stats[4];error(restarted.recover(),Error::RecoveryRequired,"Recovery must not accept unexplained attributes");game.game=loaded;
        game.game.equipment[27]=game.inventory[2];error(restarted.recover(),Error::RecoveryRequired,"Recovery must compare every equipment slot");game.game=loaded;
        good(restarted.recover(),"recover matching derived before/after endpoint without touching native state");
        require(game.game==loaded && game.applies==applies,"Recovery may update only the matching sidecar endpoint.");
        same_shared_ledger(restarted.state(),saved_after ? after_ledger : before_ledger);
        good(restarted.restore_shared_level_after_load(),"normalize the recovered endpoint as a separate transaction");
        require(game.game==(saved_after ? after : before),"Endpoint restoration must neither replay allocation nor spend souls.");
        good(restarted.confirm_native_save(restarted.pending_transaction_id(),game.game),"confirm recovered SL restoration");
    }
}

void shared_reload_purchase_recovery_and_failed_restore() {
    Fixture fixture("shared-reload-purchase",SwapMode::SharedLevels);
    auto& game=fixture.game;auto& engine=fixture.engine;game.deferred_save=true;
    good(engine.buy_level(),"buy one unspent level before restart");
    const auto bought=game.game;const auto ledger=engine.state();game.game.soul_level=2;
    Engine restarted(game,fixture.file,SwapMode::SharedLevels);
    error(restarted.load(),Error::RecoveryRequired,"Purchased level journal survives restart");
    const auto applies=game.applies;good(restarted.recover(),"recognize purchase after-image despite derived lower SL");
    same_shared_ledger(restarted.state(),ledger);
    require(game.game.souls==bought.souls && game.applies==applies,"Recovery cannot charge the level a second time.");
    game.fail_apply=true;
    error(restarted.restore_shared_level_after_load(),Error::AdapterFailure,"Failed SL apply must roll back without changing credit");
    same_shared_ledger(restarted.state(),ledger);
    require(!restarted.recovery_required() && game.game.soul_level==2 && game.game.souls==bought.souls,
        "Owned failed restoration cannot lose the paid level or refund its souls.");
    game.fail_apply=false;game.fail_save_request=true;
    error(restarted.restore_shared_level_after_load(),Error::SavePending,"Committed restoration retains journal if native save request fails");
    require(restarted.pending_native_save() && game.game==bought,"Committed SL restoration must not replay the purchase.");
    const auto restored_ledger=restarted.state();game.game.soul_level=2;
    Engine again(game,fixture.file,SwapMode::SharedLevels);
    error(again.load(),Error::RecoveryRequired,"SL-only journal must survive another restart");
    good(again.recover(),"recover SL-only intent with native rebuilt level");
    same_shared_ledger(again.state(),ledger);
    require(again.state().revision==restored_ledger.revision,"Both equal-ledger endpoints must finish durable intent without new credit.");
    game.fail_save_request=false;good(again.restore_shared_level_after_load(),"restore after interrupted save request");
    good(again.confirm_native_save(again.pending_transaction_id(),game.game),"confirm final SL-only save");
    require(game.game==bought && unspent_points(again.state(),4)==47,"One purchase must still grant exactly one point per build.");
}

void shared_empty_pages_direct_keys_and_return() {
    Fixture fixture("shared-empty-keys",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    // Include armor, both weapon sides, ammo and quick items: an empty page
    // must clear all28 slots without deleting inventory instances.
    Equipment worn{};
    for(std::size_t slot=0;slot<EquipmentCount;++slot) {
        worn[slot]={1000+slot,static_cast<std::uint32_t>(5000+slot),0,0};
        game.inventory.push_back(worn[slot]);
    }
    game.game.equipment=worn;good(engine.save_preset(0,"Original",worn),"capture original all-slot loadout");
    game.context.at_bonfire=false;game.deferred_save=true;
    const auto original=game.game;const auto ledger=engine.state();const auto inventory=game.inventory;
    runtime::BuildKeyLatch keys;std::array<bool,PresetCount> down{};keys.poll(down,false,true,false);
    for(std::size_t page=2;page<PresetCount;++page) {
        require(!engine.state().presets[page].configured && ready(engine.state(),page,SwapMode::SharedLevels),
            "Untouched shared builds3-5 must be selectable without a bonfire equipment edit.");
        down[page]=true;const auto request=keys.poll(down,false,true,false);
        require(request.kind==runtime::BuildKeyKind::Direct && request.preset==page,"Digits3/4/5 must select that exact page.");
        good(engine.activate(request.preset),"select untouched empty shared build");
        require(engine.state().active_index==page && engine.state().presets[page].configured &&
            game.game.equipment==Equipment{} && engine.state().presets[page].equipment==Equipment{},
            "Empty shared selection must leave the character unequipped, without copying worn gear.");
        require(game.game.stats==preset_base_stats(ledger,page) && game.game.soul_level==original.soul_level && game.game.souls==original.souls,
            "Only the selected independent allocation applies; no purchase or soul debit.");
        for(std::size_t other=0;other<PresetCount;++other)
            require(unspent_points(engine.state(),other)==unspent_points(ledger,other) &&
                engine.state().presets[other].allocated==ledger.presets[other].allocated &&
                engine.state().presets[other].initial_points==ledger.presets[other].initial_points,
                "First selection cannot grant, spend or redistribute any build's points.");
        if(engine.pending_native_save()) {
            error(engine.activate(0),Error::SavePending,"A pending empty-loadout swap must block the next mutation.");
            good(engine.confirm_native_save(engine.pending_transaction_id(),game.game),"confirm empty-loadout native save");
        }
        down[page]=false;keys.poll(down,false,true,false);
    }
    down[0]=true;const auto back=keys.poll(down,false,true,false);good(engine.activate(back.preset),"return to dressed original build");
    require(game.game==original && game.inventory==inventory,"Returning to1 must restore all28 original slots and stats, with inventory intact.");
    good(engine.confirm_native_save(engine.pending_transaction_id(),game.game),"confirm dressed return");
    Engine loaded(game,fixture.file,SwapMode::SharedLevels);good(loaded.load(),"reload first-selection flags and empty pages");
    for(std::size_t page=2;page<PresetCount;++page)
        require(loaded.state().presets[page].configured && loaded.state().presets[page].equipment==Equipment{} &&
            unspent_points(loaded.state(),page)==46,"Empty pages must stay independent and retain their stat credit on reload.");
}

void shared_empty_page_failure_and_recovery() {
    for(const bool saved_after : {false,true}) {
        Fixture fixture(saved_after ? "shared-empty-after" : "shared-empty-before",SwapMode::SharedLevels);
        auto& game=fixture.game;auto& engine=fixture.engine;
        game.game.equipment=fixture.equipment();good(engine.save_preset(0,"Original",game.game.equipment),"capture dressed source");
        game.context.at_bonfire=false;game.deferred_save=true;
        const auto before=game.game;const auto ledger=engine.state();
        game.context.can_switch=false;
        error(engine.activate(2),Error::UnsafeSwitch,"Native menus must block even the first empty selection.");
        require(!engine.state().presets[2].configured && game.game==before,"Blocked key cannot initialize or strip an empty page.");
        game.context.can_switch=true;game.corrupt_result=true;
        error(engine.activate(2),Error::AdapterFailure,"Failed native readback must roll back empty-page activation.");
        require(!engine.state().presets[2].configured && game.game==before && engine.state().revision==ledger.revision,
            "Rollback must restore dressed actor, active page and unconfigured target flag.");
        game.corrupt_result=false;good(engine.activate(2),"activate empty page after owned rollback");
        const auto after=game.game;game.game=saved_after ? after : before;
        if(saved_after)game.game.soul_level=1; // Native reload of zero allocated stats.
        const auto loaded_actor=game.game;const auto applies=game.applies;
        Engine restarted(game,fixture.file,SwapMode::SharedLevels);
        error(restarted.load(),Error::RecoveryRequired,"First selection must retain pending intent across restart.");
        good(restarted.recover(),"recover exact dressed-before or derived naked-after endpoint");
        require(game.game==loaded_actor && game.applies==applies && restarted.state().active_index==(saved_after ? 2u : 0u) &&
            restarted.state().presets[2].configured==saved_after,
            "Recovery may choose only the actual saved endpoint, without copying gear or replaying a swap.");
        require(unspent_points(restarted.state(),2)==46 && game.game.souls==before.souls,"Recovery cannot spend free points or souls.");
        if(saved_after) {
            good(restarted.restore_shared_level_after_load(),"restore pricing SL for the selected empty page");
            require(game.game==after && game.game.equipment==Equipment{},"Pricing restoration must leave an empty build naked.");
            good(restarted.confirm_native_save(restarted.pending_transaction_id(),game.game),"confirm empty-page pricing restoration");
        }
    }
    Fixture gear("empty-gear-unchanged",SwapMode::EquipmentOnly);
    error(gear.engine.activate(2),Error::PresetNotConfigured,"Equipment-only diagnostics retain explicit configuration guard.");
}

void herald_level_counts_active_build_allocation() {
    Fixture fixture("herald-level-preview",SwapMode::SharedLevels);
    auto& engine=fixture.engine;auto& game=fixture.game;
    good(engine.buy_level(),"buy one point to make a free balance for the header preview");
    game.context.at_herald=true;
    const auto original=engine.state().presets[0].allocated;
    const auto actor=game.game;const auto revision=engine.state().revision;
    const auto class_level=engine.state().class_level;
    const auto level=class_level+allocated_points(engine.state().presets[0]);Stats draft=original;AllocationQuote quote;
    require(nativeui::allocation_level(class_level,original)==level && nativeui::allocation_level(class_level,draft)==level,
        "Opening the menu must include the native class level and this build's allocated points on both sides.");
    require(game.game.soul_level!=level && nativeui::level_colour_animation(level,level)==0x67,
        "Free unspent shared levels must not colour an unchanged build level blue at menu entry.");
    ++draft[1];good(engine.quote_allocation(0,draft,quote),"quote a free point");
    require(quote.new_levels==0 && quote.cost==0 && nativeui::allocation_level(class_level,draft)==level+1,
        "Spending a free point must preview +1 even though no shared level is bought.");
    require(nativeui::level_colour_animation(level,nativeui::allocation_level(class_level,draft))==0x99,
        "Using a free point must still colour the displayed increase blue.");
    ++draft[1];good(engine.quote_allocation(0,draft,quote),"quote a free point plus a paid point");
    require(quote.new_levels==1 && quote.cost==2345 && nativeui::allocation_level(class_level,draft)==level+2,
        "Mixed free/paid points must preview +2 without double-counting the purchased level.");
    draft=original;--draft[0];good(engine.quote_allocation(0,draft,quote),"quote returning an original allocated point");
    require(quote.new_levels==0 && quote.cost==0 && nativeui::allocation_level(class_level,draft)==level-1,
        "Returning a point must preview -1 without refunding souls or lowering shared SL.");
    require(nativeui::level_colour_animation(level,nativeui::allocation_level(class_level,draft))==0x98,
        "Returning an allocated point must colour the displayed decrease red.");
    ++draft[1];good(engine.quote_allocation(0,draft,quote),"quote redistribution");
    require(nativeui::allocation_level(class_level,draft)==level && quote.new_levels==0,
        "One decrease and one increase must cancel in the level header.");
    require(nativeui::level_colour_animation(level,nativeui::allocation_level(class_level,draft))==0x67,
        "Redistribution with an unchanged level must restore its normal colour.");
    require(game.game==actor && engine.state().revision==revision && game.applies==1,
        "Preview calculations and quotes must leave the actor and saved ledger untouched.");
    const auto empty=engine.state().presets[2].allocated;
    const auto available=unspent_points(engine.state(),2);
    require(available>0 && nativeui::allocation_level(class_level,empty)==class_level,
        "An untouched build must show its starting-class level despite its free points and the global purchased level.");
    auto selected_empty=engine.state();selected_empty.active_index=2;
    draft=empty;++draft[8];good(quote_shared_allocation(game,selected_empty,2,draft,quote),"quote one point on an untouched active build");
    require(quote.new_levels==0 && quote.cost==0 && nativeui::allocation_level(class_level,draft)==class_level+1 &&
        nativeui::allocation_level(class_level,engine.state().presets[0].allocated)==level,
        "An untouched build must preview class level -> class level+1 without changing another build or buying a level.");
    draft=empty;good(quote_shared_allocation(game,selected_empty,2,draft,quote),"return the tentative point");
    require(nativeui::allocation_level(class_level,draft)==class_level,"Returning the first draft point must preview the class level again.");
    require(nativeui::allocation_level(class_level,engine.state().presets[2].allocated)==class_level &&
        unspent_points(engine.state(),2)==available && game.game==actor && engine.state().revision==revision && game.applies==1,
        "Unused credit must remain available and must never be counted as build level.");
    require(nativeui::allocation_level(3,empty)==3 && nativeui::allocation_level(12,empty)==12,
        "The starting level must come from the character's class, never a hardcoded zero or three.");
    Stats one{};one[8]=1;
    require(nativeui::allocation_level(3,one)==4 && nativeui::allocation_level(12,one)==13,
        "One point in any stat must add exactly one level on top of that class's starting level.");
}
void write_legacy_shared_fixture(const std::filesystem::path& path,const State& state,std::uint32_t version=3) {
    std::vector<unsigned char> payload;
    auto integer=[&](std::uint64_t value,unsigned bytes){for(unsigned i=0;i<bytes;++i)payload.push_back(static_cast<unsigned char>(value>>(i*8)));};
    auto string=[&](const std::string& value){integer(value.size(),4);payload.insert(payload.end(),value.begin(),value.end());};
    auto stats=[&](const Stats& values){for(auto value:values)integer(static_cast<std::uint32_t>(value),4);};
    string(state.character_id);stats(state.class_base);integer(state.class_level,4);integer(state.purchased_points,4);
    integer(state.active_index,4);integer(state.revision,8);
    if(version>=4)integer(state.secondary_unit_base?1:0,1);
    for(const auto& page:state.presets) {
        string(page.name);
        for(const auto& item:page.equipment){integer(item.instance_id,8);integer(item.item_id,4);integer(item.upgrade,2);integer(item.infusion,2);}
        stats(page.allocated);integer(page.configured?1:0,1);integer(page.initial_points,4);
    }
    std::uint32_t crc=0xffffffffu;
    for(auto byte:payload){crc^=byte;for(unsigned i=0;i<8;++i)crc=(crc>>1)^(0xedb88320u & (0u-(crc&1u)));}
    std::vector<unsigned char> body=std::move(payload);payload={'D','S','2','B','L','D',1,0};
    integer(version,4);integer(5,4);integer(body.size(),4);integer(~crc,4);payload.insert(payload.end(),body.begin(),body.end());
    std::ofstream file(path,std::ios::binary|std::ios::trunc);file.write(reinterpret_cast<const char*>(payload.data()),payload.size());
    require(static_cast<bool>(file),"Write independent legacy shared-profile fixture.");
}

void secondary_unit_stats_levels_caps_and_reload() {
    Fixture fixture("unit-secondary",SwapMode::SharedLevels);auto& game=fixture.game;auto& engine=fixture.engine;
    const auto original=game.game;Stats ones;ones.fill(1);
    require(secondary_baselines_current(engine.state()),"New shared profiles must include level1 in the initial credit.");
    game.context.at_bonfire=false;
    for(std::size_t page=1;page<PresetCount;++page) {
        good(engine.activate(page),"activate a secondary unit page");
        require(game.game.stats==ones && preset_base_level(engine.state(),page)==1 &&
            unspent_points(engine.state(),page)==46 && game.game.soul_level==original.soul_level && game.game.souls==original.souls,
            "Every secondary starts at nine ones/level1 without charging souls or consuming its starting credit.");
    }
    game.context.at_herald=true;Stats allocation{};allocation[8]=1;AllocationQuote quote;
    good(engine.quote_allocation(4,allocation,quote),"quote the first free secondary point");
    require(quote.cost==0 && quote.new_levels==0 && nativeui::allocation_level(preset_base_level(engine.state(),4),quote.allocation)==2,
        "The first free point must show1->2 rather than native class or shared pricing level.");
    good(engine.allocate_and_buy(quote),"apply one free point on the unit page");
    require(game.game.stats[8]==2 && unspent_points(engine.state(),4)==45 && unspent_points(engine.state(),1)==46,
        "One active secondary allocation must affect only its own balance and stat.");
    const auto ledger=engine.state();const auto intended=game.game;
    game.game.soul_level=1;game.context.at_herald=false;
    Engine restarted(game,fixture.file,SwapMode::SharedLevels);
    error(restarted.load(),Error::ExternalProgression,"Unit stats can rebuild to native SL1 on reload");
    good(restarted.restore_shared_level_after_load(),"restore only pricing SL for a below-class unit page");
    require(game.game==intended && restarted.state().secondary_unit_base &&
        restarted.state().presets[4].allocated==ledger.presets[4].allocated,
        "Restoration must preserve below-class stats and manually allocated points.");
    good(restarted.activate(0),"return to the captured original class build");
    require(game.game==original,"Build1 must restore its exact original class stats, level, souls and equipment.");

    ClassBase knight{{12,6,7,4,11,8,9,3,6},13};
    game.game.soul_level=100;game.game.stats=knight.stats;game.game.stats[0]=99;
    Engine capped(game,fixture.directory/"class13.builds",SwapMode::SharedLevels);
    good(capped.initialize(knight),"initialize a class13 character with old levels");
    good(capped.activate(1),"activate a unit page of a high-level class13 character");
    game.context.at_herald=true;allocation={};allocation[0]=98;
    good(capped.quote_allocation(1,allocation,quote),"a unit baseline permits98 added points up to stat99");
    require(quote.cost==0 && quote.new_levels==0,"Class starting stats must not lower the secondary stat cap.");
    ++allocation[0];error(capped.quote_allocation(1,allocation,quote),Error::StatLimit,"Stat100 must still be refused.");
}

void legacy_secondary_upgrade_and_save_recovery() {
    for(const bool saved_after:{false,true}) {
        Fixture fixture(saved_after?"unit-upgrade-after":"unit-upgrade-before",SwapMode::SharedLevels);
        auto& game=fixture.game;State legacy=fixture.engine.state();legacy.secondary_unit_base=false;
        for(std::size_t page=1;page<PresetCount;++page)legacy.presets[page].initial_points=legacy.class_level;
        legacy.presets[1].allocated[1]=1;
        write_legacy_shared_fixture(fixture.file,legacy);
        Engine loaded(game,fixture.file,SwapMode::SharedLevels);good(loaded.load(),"read a genuine v3 class-baseline profile");
        require(!loaded.state().secondary_unit_base,"Legacy files must never be silently reinterpreted as unit stats.");
        game.context.at_bonfire=false;good(loaded.activate(1),"activate the legacy secondary allocation");
        require(game.game.stats[1]==7,"Legacy allocation must retain its old class baseline until explicit upgrade.");
        const auto before=game.game;const auto before_state=loaded.state();game.deferred_save=true;
        good(loaded.upgrade_secondary_baselines(),"upgrade through the ordinary journal/save protocol");
        const auto after=game.game;const auto after_state=loaded.state();const auto applies=game.applies;
        require(after.stats[1]==2 && secondary_baselines_current(loaded.state()) && loaded.pending_native_save() &&
            after.souls==before.souls && after.soul_level==before.soul_level &&
            after_state.presets[1].allocated==before_state.presets[1].allocated &&
            unspent_points(after_state,1)==unspent_points(before_state,1)+44,
            "Upgrade preserves every allocated point and changes class1 credit to45 stat increments.");
        good(loaded.upgrade_secondary_baselines(),"upgrading an already-upgraded ledger is idempotent");
        require(game.applies==applies && loaded.state().revision==after_state.revision,"A repeat cannot write or grant credit twice.");
        game.game=saved_after?after:before;
        const auto& endpoint=saved_after?after_state:before_state;
        game.game.soul_level=static_cast<std::uint32_t>(native_stat_level({endpoint.class_base,endpoint.class_level},game.game.stats));
        Engine restarted(game,fixture.file,SwapMode::SharedLevels);
        error(restarted.load(),Error::RecoveryRequired,"The unit-baseline migration journal survives a restart");
        good(restarted.recover(),"recover the exact legacy or upgraded endpoint without replaying stats");
        require(game.applies==applies && restarted.state().secondary_unit_base==saved_after &&
            restarted.state().presets[1].allocated==legacy.presets[1].allocated,
            "Recovery must retain the observed endpoint and never replay or reset allocation.");
        good(restarted.restore_shared_level_after_load(),"restore pricing SL of the recovered endpoint");
        if(restarted.pending_native_save())
            good(restarted.confirm_native_save(restarted.pending_transaction_id(),game.game),"confirm recovered endpoint pricing save");
        require(game.game==(saved_after?after:before),"Recovery cannot change stats, souls, equipment or shared pricing level.");
    }
}

void secondary_credit_uses_class_stat_sum() {
    Fixture fixture("stat-credit-knight",SwapMode::SharedLevels);
    auto& game=fixture.game;ClassBase knight{{12,6,7,4,11,8,9,3,6},13};
    game.game.stats=knight.stats;game.game.soul_level=13;game.prices[13]=500;
    const auto original=game.game;
    Engine knight_engine(game,fixture.directory/"knight.builds",SwapMode::SharedLevels);
    good(knight_engine.initialize(knight),"initialize actual class13 Knight");
    require(game.game==original && unspent_points(knight_engine.state(),0)==0,
        "Initialization preserves Build1 and the native actor.");
    game.context.at_bonfire=false;good(knight_engine.activate(1),"activate level1 secondary");
    for(std::size_t page=1;page<PresetCount;++page)
        require(unspent_points(knight_engine.state(),page)==57,"Knight stat sum66 minus nine existing units must grant57 points.");
    game.context.at_herald=true;Stats allocation{};allocation[0]=57;AllocationQuote quote;
    good(knight_engine.quote_allocation(1,allocation,quote),"quote all57 starting points");
    require(quote.cost==0 && quote.new_levels==0 &&
        nativeui::allocation_level(preset_base_level(knight_engine.state(),1),quote.allocation)==58,
        "Stat-based free credit changes the displayed build level, never shared pricing SL.");
    good(knight_engine.allocate_and_buy(quote),"commit57 free points");
    ++allocation[0];good(knight_engine.quote_allocation(1,allocation,quote),"quote next point after free credit");
    require(quote.new_levels==1 && quote.cost==500,"The58th point must buy exactly one native shared level at SL13 price.");
    const auto before=game.game;
    good(knight_engine.allocate_and_buy(quote),"buy one level after exhausting free stat credit");
    require(game.game.souls==before.souls-500 && shared_level(knight_engine.state())==14 &&
        unspent_points(knight_engine.state(),0)==1 && unspent_points(knight_engine.state(),1)==0,
        "One paid point advances shared SL once and is allocated only in the active build.");
    for(std::size_t page=2;page<PresetCount;++page)
        require(unspent_points(knight_engine.state(),page)==58,"Each other secondary receives exactly one purchased point.");

    // Profile formats v4 and v5 both migrate without actor writes.
    for(const auto version:{4u,5u})for(const auto spent:{0,12}) {
        const auto fixture_name="stat-credit-v"+std::to_string(version)+"-"+std::to_string(spent);
        Fixture old(fixture_name.c_str(),SwapMode::SharedLevels);
        auto& actor=old.game;State legacy=old.engine.state();legacy.active_index=1;
        legacy.class_base=knight.stats;legacy.class_level=13;legacy.purchased_points=0;legacy.revision=17;
        legacy.presets[0].allocated={};
        for(std::size_t page=1;page<PresetCount;++page)legacy.presets[page].initial_points=version==4?13:12;
        legacy.presets[1].allocated[0]=spent;legacy.presets[1].configured=true;
        actor.game.stats=effective_stats(legacy,1);actor.game.soul_level=13;
        write_legacy_shared_fixture(old.file,legacy,version);
        Engine loaded(actor,old.file,SwapMode::SharedLevels);good(loaded.load(),"load old unit credit profile");
        require(!secondary_baselines_current(loaded.state()),"Old level-based credit needs stat-based migration.");
        actor.context.at_bonfire=false;
        const auto actor_before=actor.game;const auto ledger_before=loaded.state();actor.deferred_save=true;
        const bool interrupted=version==5 && spent==12;
        if(interrupted) {
            actor.after_apply=[] {throw std::runtime_error("simulated credit-only interruption");};
            bool observed=false;
            try {loaded.upgrade_secondary_baselines();}
            catch(const std::runtime_error& failure){observed=std::string(failure.what())=="simulated credit-only interruption";}
            require(observed,"Interrupt identical native endpoints after durable intent.");actor.after_apply={};
        } else {
            good(loaded.upgrade_secondary_baselines(),"migrate credit using durable transaction");
            require(!loaded.pending_native_save() && actor.save_requests==0 &&
                !std::filesystem::exists(old.file.string()+".pending"),"Credit-only migration requires no native autosave.");
        }
        const auto migration_applies=actor.applies;Engine restarted(actor,old.file,SwapMode::SharedLevels);
        if(interrupted) {
            error(restarted.load(),Error::RecoveryRequired,"Credit-only intent survives restart");
            good(restarted.recover(),"finish durable credit-only intent");
        } else good(restarted.load(),"reload v6 stat credit");
        require(actor.game==actor_before && actor.applies==migration_applies && secondary_baselines_current(restarted.state()),
            "Migration and recovery leave native stats, souls, level and all items unchanged.");
        for(std::size_t page=0;page<PresetCount;++page) {
            require(restarted.state().presets[page].allocated==ledger_before.presets[page].allocated &&
                restarted.state().presets[page].equipment==ledger_before.presets[page].equipment &&
                unspent_points(restarted.state(),page)==(page?57-(page==1?spent:0):0),
                "Retain allocations and gear: page2 with12 allocated gets45 free; pages3-5 get57.");
        }
        std::ifstream file(old.file,std::ios::binary);file.seekg(8);require(file.get()==7,"New shared state must be version7.");file.close();
        const auto revision=restarted.state().revision;
        good(restarted.upgrade_secondary_baselines(),"migration is idempotent");
        require(restarted.state().revision==revision && actor.applies==migration_applies,"Never grant starting credit twice.");
    }
    Fixture level_one("stat-credit-level1",SwapMode::SharedLevels);
    level_one.game.game.soul_level=1;level_one.game.game.stats.fill(6);ClassBase base;base.stats.fill(6);base.level=1;
    Engine first(level_one.game,level_one.directory/"level1.builds",SwapMode::SharedLevels);
    good(first.initialize(base),"initialize native level1 with nonunit stats");
    require(unspent_points(first.state(),4)==45,"Even SL1 grants45 existing stat increments when class stats are all6.");
}

void stat_credit_caps_and_overallocated_refusal() {
    Fixture fixture("stat-credit-caps",SwapMode::SharedLevels);auto& actor=fixture.game;
    ClassBase base;base.stats.fill(99);base.level=1;actor.game.stats=base.stats;actor.game.soul_level=1;
    Engine capped(actor,fixture.directory/"cap.builds",SwapMode::SharedLevels);
    good(capped.initialize(base),"initialize maximum882 stat increment credit");
    require(unspent_points(capped.state(),1)==882,"Nine stats at99 grant882 increments without the old838 credit ceiling.");
    Engine reload(actor,fixture.directory/"cap.builds",SwapMode::SharedLevels);good(reload.load(),"reload full stat credit");
    base.stats.fill(1);base.level=13;actor.game.stats=base.stats;actor.game.soul_level=13;
    Engine units(actor,fixture.directory/"units.builds",SwapMode::SharedLevels);good(units.initialize(base),"unit class has zero increments");
    require(unspent_points(units.state(),4)==0,"Nine existing units grant no additional stat points regardless of class level.");
    auto old=units.state();old.active_index=1;
    for(std::size_t page=1;page<PresetCount;++page)old.presets[page].initial_points=13;
    old.presets[1].allocated[0]=2;old.presets[1].configured=true;actor.game.stats=effective_stats(old,1);
    const auto file=fixture.directory/"overallocated.builds";write_legacy_shared_fixture(file,old,4);
    Engine loaded(actor,file,SwapMode::SharedLevels);good(loaded.load(),"load old allocation exceeding new zero credit");
    actor.context.at_bonfire=false;const auto before=actor.game;const auto applies=actor.applies;
    error(loaded.upgrade_secondary_baselines(),Error::UnspentPoints,"Never pick a stat to remove from an over-budget build");
    require(actor.game==before && actor.applies==applies && loaded.state().revision==old.revision &&
        !std::filesystem::exists(file.string()+".pending"),"Refusal precedes any actor or durable write.");
    Engine unchanged(actor,file,SwapMode::SharedLevels);good(unchanged.load(),"refused profile remains readable");
    same_shared_ledger(unchanged.state(),old);
}

void herald_stat_credit_exceeding_pricing_level() {
    nativeui::HeraldPointLedger model;
    require(nativeui::herald_point_ledger(13,57,0,model) && model.remaining==57 &&
        model.base_level==-44 && model.base_level+static_cast<std::int32_t>(model.budget)==13,
        "Empty Knight secondary must seed Herald with57 free points despite pricingSL13.");
    Stats empty{};
    require(nativeui::allocation_level(1,empty)==1,"The empty page header stays1, independent of signed pricing base.");
    for(const auto spent:{1,12,57}) {
        require(nativeui::herald_point_ledger(13,57,spent,model) && model.remaining==57-spent && model.base_level==-44,
            "UI allocations consume free credit without changing pricingSL or accounting base.");
    }
    require(nativeui::herald_point_ledger(14,58,58,model) && model.remaining==0 && model.base_level==-44,
        "After the first paid point, pricing and budget advance together, leaving signed base unchanged.");
    require(nativeui::herald_point_ledger(13,0,0,model) && model.remaining==0 && model.base_level==13,
        "Original Build1 remains valid without secondary credit.");
    require(nativeui::herald_point_ledger(55,55,22,model) && model.remaining==33 && model.base_level==0,
        "Previously supported full-SL drafts keep their exact ledger fields.");
    require(nativeui::herald_point_ledger(838,882,0,model) && model.remaining==882 && model.base_level==-44,
        "Native signed ledger accepts the maximum all-stat budget without capping it to pricingSL.");
    require(nativeui::herald_point_ledger(1,0x7FFF,0,model) && model.remaining==0x7FFF,
        "Signed16 remaining boundary is representable.");
    require(!nativeui::herald_point_ledger(13,0x8000,0,model) &&
        !nativeui::herald_point_ledger(13,57,-1,model) && !nativeui::herald_point_ledger(13,57,58,model) &&
        !nativeui::herald_point_ledger(0,57,0,model) && !nativeui::herald_point_ledger(839,57,0,model),
        "Out-of-range native pools, allocations and pricing levels must still fail closed.");
}

void native_statistics_stat_budget_boundaries() {
    const ClassBase knight{{12,6,7,4,11,8,9,3,6},13};
    native::StatisticsTargetPlan plan;
    Stats target;target.fill(1);target[0]=24;target[1]=35;
    good(native::prepare_statistics_target(knight,target,13,SwapMode::SharedLevels,plan),"prepare actual23VGR+34END confirm target");
    require(plan.allocated==57 && plan.budget==57 && plan.validation.budget==57 &&
        plan.validation.base_level==-44 && plan.validation.remaining==0,
        "Real apply must accept all57 class-stat points at pricingSL13 with a completed signed validation ledger.");
    ++target[0];
    error(native::prepare_statistics_target(knight,target,13,SwapMode::SharedLevels,plan),Error::InvalidState,"An extra58th stat point still needs another shared level");
    good(native::prepare_statistics_target(knight,target,14,SwapMode::SharedLevels,plan),"prepare one newly purchased point");
    require(plan.allocated==58 && plan.budget==58 && plan.validation.base_level==-44,"Purchase increases the native stat budget once.");
    target.fill(1);
    good(native::prepare_statistics_target(knight,target,1,SwapMode::SharedLevels,plan),"prepare exact native rebuiltSL1 endpoint");
    require(plan.allocated==0 && plan.budget==45,"Reload endpoint budget uses signed class-level difference, without wrap.");
    target[0]=46;good(native::prepare_statistics_target(knight,target,1,SwapMode::SharedLevels,plan),"derivedSL1 permits45 actual stat increments");
    ++target[0];error(native::prepare_statistics_target(knight,target,1,SwapMode::SharedLevels,plan),Error::InvalidState,"A derivedSL2 target cannot fit nativeSL1");
    good(native::prepare_statistics_target(knight,knight.stats,13,SwapMode::SharedLevels,plan),"restore unchanged Build1");
    require(plan.allocated==0 && plan.validation.budget==1 && plan.validation.base_level==12,
        "An unchanged starting class preserves its original one-step native apply interval.");
    auto legacy=knight.stats;legacy[0]+=13;
    good(native::prepare_statistics_target(knight,legacy,13,SwapMode::SharedLevels,plan),"retain previously readable class-based SharedLevels endpoint");
    error(native::prepare_statistics_target(knight,legacy,13,SwapMode::FullBuild,plan),Error::InvalidState,"FullBuild keeps its original purchased-only budget");
    error(native::prepare_statistics_target(knight,knight.stats,13,SwapMode::EquipmentOnly,plan),Error::InvalidState,"Equipment-only mode cannot acquire stat mutation permission");
    target.fill(1);
    error(native::prepare_statistics_target(knight,target,13,SwapMode::FullBuild,plan),Error::StatLimit,"FullBuild cannot lower starting class stats");
    target[0]=100;error(native::prepare_statistics_target(knight,target,13,SwapMode::SharedLevels,plan),Error::StatLimit,"Stat cap99 remains enforced");
    target[0]=0;error(native::prepare_statistics_target(knight,target,13,SwapMode::SharedLevels,plan),Error::StatLimit,"Stat floor1 remains enforced");
    target.fill(1);error(native::prepare_statistics_target(knight,target,839,SwapMode::SharedLevels,plan),Error::InvalidState,"PricingSL cap838 remains enforced");
    good(native::prepare_statistics_target(knight,target,838,SwapMode::SharedLevels,plan),"prepare highest native shared level");
    require(plan.budget==882 && plan.validation.base_level==-44,"Maximum unit budget fits all9 stats at99.");
}

void confirm_stat_credit_through_native_plan_and_receipt() {
    struct PlannedGame : FakeGame {
        ClassBase base{{12,6,7,4,11,8,9,3,6},13};
        int plans=0;
        Result apply(const GameSnapshot& before,const GameSnapshot& after,std::uint64_t id) override {
            native::StatisticsTargetPlan plan;
            auto result=native::prepare_statistics_target(base,after.stats,after.soul_level,SwapMode::SharedLevels,plan);
            if(!result)return result;
            ++plans;return FakeGame::apply(before,after,id);
        }
        Result rollback(const GameSnapshot& before,const GameSnapshot& after,std::uint64_t id) override {
            native::StatisticsTargetPlan plan;
            auto result=native::prepare_statistics_target(base,before.stats,before.soul_level,SwapMode::SharedLevels,plan);
            if(!result)return result;
            return FakeGame::rollback(before,after,id);
        }
    } game;
    const auto directory=std::filesystem::path("tests")/"core-temp"/"native-stat-confirm";
    remove_test_directory(directory);std::filesystem::create_directories(directory);
    game.game.stats=game.base.stats;game.game.soul_level=13;game.game.souls=150;game.prices[13]=948;
    Engine engine(game,directory/"knight.builds",SwapMode::SharedLevels);
    good(engine.initialize(game.base),"initialize real Knight ledger");game.context.at_bonfire=false;
    good(engine.activate(2),"select empty Build3 through real native target planner");
    game.context.at_herald=true;game.deferred_save=true;
    Stats allocation{};allocation[0]=23;allocation[1]=34;AllocationQuote quote;
    good(engine.quote_allocation(2,allocation,quote),"quote the user's57 free points");
    require(quote.cost==0 && quote.new_levels==0,"All57 must be free, without a hidden level purchase.");
    const auto before=game.game;
    game.fail_apply=true;game.partial_apply=true;
    error(engine.allocate_and_buy(quote),Error::AdapterFailure,"Injected native refusal must remain recoverable through the same planner");
    require(game.game==before && engine.state().presets[2].allocated==Stats{} && !engine.recovery_required(),
        "Failed application preserves the original profile and native endpoint.");
    game.fail_apply=false;game.partial_apply=false;
    good(engine.allocate_and_buy(quote),"confirm57 through native planner and save protocol");
    Stats expected;expected.fill(1);expected[0]=24;expected[1]=35;
    require(game.game.stats==expected && game.game.soul_level==13 && game.game.souls==150 &&
        engine.state().presets[2].allocated==allocation && unspent_points(engine.state(),2)==0 &&
        unspent_points(engine.state(),1)==57 && game.plans>=3,
        "Confirmed stats become24/35/ones with no debit, no pricingSL change and no other page spending.");
    require(engine.pending_native_save() && game.save_requests==1,"Changed native stats require the correlated save receipt.");
    good(engine.confirm_native_save(engine.pending_transaction_id(),game.game),"confirm exact57-point native save");
    Engine loaded(game,directory/"knight.builds",SwapMode::SharedLevels);good(loaded.load(),"reload committed57 points");
    require(loaded.state().presets[2].allocated==allocation && !loaded.pending_native_save(),"Committed stats and allocation survive restart.");
    ++allocation[0];good(loaded.quote_allocation(2,allocation,quote),"quote the first paid point after57");
    error(loaded.allocate_and_buy(quote),Error::InsufficientSouls,"The58th point still costs948 and cannot be granted with150 souls");
    remove_test_directory(directory);
}

void character_bootstrap_waits_for_loaded_data() {
    FakeGame game; ClassBase base; base.stats.fill(6); base.level=1;
    runtime::CharacterBootstrap bootstrap;
    auto loading=game.game;loading.stats[0]=5;
    require(!bootstrap.observe(100,loading,game.context,&base) &&
        !bootstrap.observe(3000,loading,game.context,&base),
        "Stable but below-class loading data must never initialize a profile.");
    require(!bootstrap.observe(3100,game.game,game.context,&base) &&
        !bootstrap.observe(3599,game.game,game.context,&base) &&
        bootstrap.observe(3600,game.game,game.context,&base),
        "A coherent character must stabilize for 500ms before initialization.");
    auto purchase=game.game;purchase.souls-=100;purchase.equipment[0]=game.inventory[0];
    require(bootstrap.observe(3700,purchase,game.context,&base),
        "Unrelated souls and equipment changes must not delay profile readiness.");
    auto transition=game.context;transition.at_bonfire=false;transition.can_switch=false;
    require(!bootstrap.observe(3800,game.game,transition,&base) &&
        !bootstrap.observe(5000,game.game,game.context,&base) &&
        bootstrap.observe(5500,game.game,game.context,&base),
        "A loading/menu transition must restart the stable-data interval.");
    auto other=game.game;other.character_id="other-character";
    require(!bootstrap.observe(5600,other,game.context,&base) &&
        bootstrap.observe(6100,other,game.context,&base),
        "Character changes must never reuse the previous readiness interval.");
    bootstrap.reset();
    require(!bootstrap.observe(8000,other,game.context,&base),
        "A failed native read must clear readiness.");
    auto unspent=game.game;unspent.stats=base.stats;unspent.soul_level=1;
    require(!bootstrap.observe(8100,unspent,game.context,&base) &&
        bootstrap.observe(8600,unspent,game.context,&base),
        "An unallocated page at its derived class level must still be loadable.");
    base.level=3;unspent.soul_level=55;unspent.stats[0]+=55;
    require(!bootstrap.observe(8700,unspent,game.context,&base) &&
        bootstrap.observe(9200,unspent,game.context,&base),
        "Full-SL initial credit must be accepted above the usual SL-minus-class budget.");
    unspent.stats[0]=62;
    require(!bootstrap.observe(9300,unspent,game.context,&base),
        "A mixed actor snapshot beyond even full-SL credit must be rejected.");
}

void character_bootstrap_retries_failed_initialization() {
    Fixture fixture("bootstrap-retry",SwapMode::SharedLevels);
    const auto file=fixture.directory/"new-character.builds";
    Engine engine(fixture.game,file,SwapMode::SharedLevels);
    ClassBase base; base.stats.fill(6);base.level=1;
    auto wrong_base=base;wrong_base.stats[0]+=2;wrong_base.stats[1]-=2;
    const auto actor=fixture.game.game;
    error(engine.initialize(wrong_base),Error::StatLimit,
        "Reproduce the startup allocation error with a transient wrong class sheet.");
    require(!engine.initialized() && !std::filesystem::exists(file),
        "A rejected initialization must create no profile and remain retryable.");
    runtime::BootstrapRetry retry;
    require(retry.due(100,actor.character_id) && !retry.due(2099,actor.character_id) &&
        retry.due(2100,actor.character_id),"Retry read/bootstrap failures after 2s, never every frame.");
    good(engine.initialize(base),"Retry the failed engine after the native class is loaded");
    require(engine.initialized(),"A failed first attempt must not disable all mod features for the session.");
    Engine reloaded(fixture.game,file,SwapMode::SharedLevels);
    good(reloaded.load(),"The retried profile must load normally");
    require(reloaded.state().class_base==base.stats &&
        shared_level(reloaded.state())==actor.soul_level && fixture.game.game==actor && fixture.game.applies==0,
        "Bootstrap and reload must preserve native stats, level, souls and equipment.");
    const auto revision=engine.state().revision;
    error(engine.initialize(base),Error::InvalidState,"Retries must never overwrite initialized data");
    require(engine.state().revision==revision && !std::filesystem::exists(std::filesystem::path(file.string()+".pending")),
        "Read/bootstrap retries must not create a transaction journal.");
    require(retry.due(2101,"another-character"),"A different character must not inherit retry backoff.");
}
void separate_native_spell_pages() {
    Fixture f("spell-pages",SwapMode::SharedLevels);
    const ItemIdentity fire{609,33010000,0,0}, other{801,33020000,0,0};
    f.game.inventory.push_back(fire);f.game.inventory.push_back(other);
    f.game.game.spells[0]=fire;
    const auto stats=f.game.game.stats;const auto souls=f.game.game.souls;
    good(f.engine.capture_active_spells(),"capture native fireball");
    require(f.engine.state().presets[0].spells[0]==fire,"Active page must own its attuned scroll.");
    for(std::size_t i=1;i<PresetCount;++i)
        require(f.engine.state().presets[i].spells==SpellLoadout{},"Other pages must start empty.");
    const auto revision=f.engine.state().revision;
    good(f.engine.capture_active_spells(),"unchanged native attunement");
    require(f.engine.state().revision==revision,"Unchanged spells must not write every frame.");
    f.game.context.can_switch=false;
    error(f.engine.capture_active_spells(),Error::UnsafeSwitch,"Menu cannot capture partial attunement");
    f.game.context.can_switch=true;
    good(f.engine.activate(1),"select empty spell page");
    require(f.game.game.spells==SpellLoadout{},"Empty page must clear native attunement.");
    f.game.game.spells[0]=other;f.game.game.spells[1]=fire;
    good(f.engine.capture_active_spells(),"capture ordered spells on page2");
    good(f.engine.activate(0),"restore page1 fireball");
    require(f.game.game.spells[0]==fire && f.game.game.spells[1].empty(),"Page1 must retain its original list.");
    require(f.game.game.stats==stats && f.game.game.souls==souls,"Returning must preserve original stats and soul balance.");
    Engine reloaded(f.game,f.file,SwapMode::SharedLevels);good(reloaded.load(),"reload spell profile v7");
    good(reloaded.activate(1),"restore ordered second list after reload");
    require(f.game.game.spells[0]==other && f.game.game.spells[1]==fire,"Spell order and shared scroll identity must persist.");
    f.game.game.spells[1]=other;
    error(reloaded.capture_active_spells(),Error::InvalidItem,"One scroll cannot be bound twice");
    f.game.game.spells=reloaded.state().presets[1].spells;
    f.game.inventory.erase(std::find(f.game.inventory.begin(),f.game.inventory.end(),fire));
    error(reloaded.activate(0),Error::MissingItem,"Missing scroll must refuse switching");
    require(reloaded.state().active_index==1,"Rejected switch must retain the active spell page.");
}
void spell_receipts_and_legacy_import() {
    Fixture f("spell-receipt",SwapMode::SharedLevels);
    const ItemIdentity fire{609,33010000,0,0};f.game.inventory.push_back(fire);
    f.game.game.spells[0]=fire;good(f.engine.capture_active_spells(),"capture spell before deferred save");
    f.game.deferred_save=true;
    good(f.engine.activate(1),"activate empty page with correlated native save");
    require(f.engine.pending_native_save(),"Spell mutation must retain its journal until native save.");
    auto incorrect=f.game.game;incorrect.spells[0]=fire;
    error(f.engine.confirm_native_save(f.engine.state().revision,incorrect),Error::AdapterFailure,"Receipt must include exact spell bindings");
    const auto after=f.game.game;
    Engine recovered(f.game,f.file,SwapMode::SharedLevels);
    error(recovered.load(),Error::RecoveryRequired,"Interrupted spell transaction must recover");
    good(recovered.recover(),"recover exact persisted spell after-image");
    require(recovered.state().active_index==1 && f.game.game==after,"Recovery must not mutate the actor.");
    f.game.deferred_save=false;
    good(recovered.activate(0),"return to fireball before legacy test");
    const auto native_before=f.game.game;
    auto legacy=recovered.state();write_legacy_shared_fixture(f.file,legacy,6);
    Engine migrated(f.game,f.file,SwapMode::SharedLevels);good(migrated.load(),"read existing v6");
    require(!migrated.state().spells_initialized,"Legacy load must not invent spell bindings.");
    good(migrated.capture_active_spells(),"import current native spells into legacy active page");
    require(migrated.state().spells_initialized && migrated.state().presets[0].spells[0]==fire &&
        migrated.state().presets[1].spells==SpellLoadout{},"Migration must import exactly the active page.");
    require(f.game.game==native_before,"Spell migration must not change native stats, gear, souls or attunement.");
}
void ordinary_equipment_capture_and_draft_isolation() {
    Fixture f("native-gear-capture",SwapMode::SharedLevels);
    const auto worn=f.equipment();f.game.game.equipment=worn;
    const auto native=f.game.game;
    f.game.context.can_switch=false;
    error(f.engine.capture_active_equipment(),Error::UnsafeSwitch,"Do not capture a partial menu edit");
    f.game.context.can_switch=true;
    good(f.engine.capture_active_equipment(),"capture ordinary native gear");
    require(f.game.game==native && f.engine.state().presets[0].equipment==worn,
        "Gear capture must store actual worn identities without mutating the actor.");
    const auto revision=f.engine.state().revision;
    good(f.engine.capture_active_equipment(),"unchanged gear capture");
    require(f.engine.state().revision==revision,"Unchanged worn gear must not write a new generation.");
    good(f.engine.activate(1),"switch to empty page");
    good(f.engine.activate(0),"return to captured flame/shield page");
    require(f.game.game.equipment==worn,"Ordinary native gear must return with its build.");
    good(f.engine.save_preset(0,"New draft",Equipment{}),"save an unapplied empty bonfire draft");
    good(f.engine.capture_active_spells(),"spell capture after a gear draft");
    require(f.engine.state().presets[0].equipment==Equipment{} && f.game.game.equipment==worn,
        "Spell capture must not overwrite an unapplied gear draft with old worn items.");
    good(f.engine.activate(0),"apply explicit empty draft");
    require(f.game.game.equipment==Equipment{},"Explicit same-page draft activation must still work.");
    f.game.game.equipment=worn;f.game.game.equipment[0]={999,123456,0,0};
    error(f.engine.capture_active_equipment(),Error::MissingItem,"Reject unowned worn identities");
}
void preset_rename_profile_only() {
    for (const auto mode : {SwapMode::SharedLevels, SwapMode::EquipmentOnly}) {
        Fixture f("preset-rename", mode);
        require(default_preset_name(f.engine.state().presets[1].name, 1)
                && default_preset_name("\xD0\x9D\xD0\xB0\xD0\xB1\xD0\xBE\xD1\x80 3", 2)
                && !default_preset_name("Build 2", 2) && !default_preset_name("Pyro", 0),
            "Only the exact page default means unnamed.");
        const auto native = f.game.game; const auto before = f.engine.state();
        f.game.context.can_switch = false;  // still inside the native bonfire menu
        const std::string pyro = "\xD0\x9F\xD0\xB8\xD1\x80\xD0\xBE\xD0\xBC\xD0\xB0\xD0\xBD\xD1\x82 2";  // "Пиромант 2"
        good(f.engine.rename_preset(1, pyro), "rename inside the native menu");
        require(f.game.game == native && f.engine.state().presets[1].name == pyro
                && f.engine.state().revision == before.revision + 1 && !f.engine.pending_native_save(),
            "Renaming must be one profile-only generation without native changes or saves.");
        const auto& after = f.engine.state();
        bool unchanged = after.character_id == before.character_id && after.class_base == before.class_base
            && after.class_level == before.class_level && after.purchased_points == before.purchased_points
            && after.active_index == before.active_index && after.secondary_unit_base == before.secondary_unit_base
            && after.spells_initialized == before.spells_initialized;
        for (std::size_t page = 0; page < PresetCount; ++page) {
            const auto& a = after.presets[page]; const auto& b = before.presets[page];
            unchanged = unchanged && a.equipment == b.equipment && a.allocated == b.allocated && a.spells == b.spells
                && a.configured == b.configured && a.initial_points == b.initial_points && (page == 1 || a.name == b.name);
        }
        require(unchanged, "Renaming must not touch gear, stats, spells, balances or the active page.");
        const auto revision = f.engine.state().revision;
        good(f.engine.rename_preset(1, pyro), "unchanged rename");
        require(f.engine.state().revision == revision, "An unchanged name must not write a new generation.");
        {
            Engine reloaded(f.game, f.file, mode); good(reloaded.load(), "reload renamed profile");
            require(reloaded.state().presets[1].name == pyro, "A renamed page must persist.");
        }
        for (const std::string& bad : {std::string(), std::string(" Pyro"), std::string("Pyro "), std::string(97, 'a'),
                                      std::string("Py\nro"), std::string("\xD0"), std::string("\xC0\xAF"),
                                      std::string("\xED\xA0\x80"), std::string("a\0b", 3)})
            error(f.engine.rename_preset(2, bad), Error::InvalidState, "Reject an invalid build name");
        good(f.engine.rename_preset(2, std::string(96, 'a')), "96-byte name");
        error(f.engine.rename_preset(PresetCount, "x"), Error::InvalidIndex, "Reject an unknown page");
        f.game.context.alive = false;
        error(f.engine.rename_preset(3, "Dead"), Error::UnsafeSwitch, "Rename needs a loaded character");
        f.game.context.alive = true; f.game.game.character_id = "other";
        error(f.engine.rename_preset(3, "Other"), Error::WrongCharacter, "Rename only the bound character");
        require(f.engine.state().presets[3].name == before.presets[3].name, "Refused renames must not persist.");
    }
}

// DS2 rebuilds SL from the attributes on load; without the mod nothing puts the
// shared pricing level back.
void reload_without_mod(FakeGame& game, const State& state) {
    game.game.soul_level = static_cast<std::uint32_t>(
        native_stat_level({state.class_base, state.class_level}, game.game.stats));
}

void offline_progress_is_adopted_only_when_exact() {
    Fixture f("offline-progress", SwapMode::SharedLevels);
    auto& engine = f.engine; auto& game = f.game;
    OfflineChanges changes;
    error(engine.quote_offline_changes(changes), Error::InvalidState, "Nothing changed, nothing to adopt");
    good(engine.save_preset(1, "Second", f.equipment()), "second page gear");
    good(engine.save_preset(2, "Third", Equipment{}), "third page");
    // Build1 has no balance: every ordinary level is a new shared level.
    const auto start = shared_level(engine.state()); const auto other = unspent_points(engine.state(), 1);
    game.game.stats[2] += 3; game.game.souls -= 500; reload_without_mod(game, engine.state());
    error(engine.activate(1), Error::ExternalProgression, "The mismatch blocks builds before it is adopted");
    const auto native = game.game;
    good(engine.quote_offline_changes(changes), "quote three ordinary levels");
    require(changes.stat_points == 3 && changes.new_levels == 3 && !changes.gear_changed && changes.preset == 0,
        "Build1 without a balance turns each raised point into one shared level.");
    require(game.game == native && shared_level(engine.state()) == start, "A quote changes nothing.");
    auto stale = changes; stale.observed.souls += 1;
    error(engine.adopt_offline_changes(stale), Error::StaleQuote, "Only the confirmed image may be adopted");
    game.context.can_switch = false;
    error(engine.adopt_offline_changes(changes), Error::UnsafeSwitch, "Never adopt inside a native menu");
    game.context.can_switch = true;
    good(engine.adopt_offline_changes(changes), "adopt three ordinary levels");
    require(shared_level(engine.state()) == start + 3 && unspent_points(engine.state(), 0) == 0
            && unspent_points(engine.state(), 1) == other + 3 && game.game.stats == native.stats
            && game.game.souls == native.souls && game.game.soul_level == start + 3,
        "Other pages gain the new levels; attributes and souls are never written.");
    error(engine.adopt_offline_changes(changes), Error::InvalidState, "One progress cannot be adopted twice");

    // A page with a balance spends it first: cheap low-level purchases made
    // without the mod must not become shared levels.
    good(engine.activate(1), "wear the unallocated second page");
    const auto pool = shared_level(engine.state()); const auto balance = unspent_points(engine.state(), 1);
    reload_without_mod(game, engine.state());
    require(game.game.soul_level < pool, "Unspent points lower the derived level.");
    game.game.stats[5] += 4; reload_without_mod(game, engine.state());
    good(engine.quote_offline_changes(changes), "quote raised attributes within the balance");
    require(changes.stat_points == 4 && changes.new_levels == 0, "Points inside the balance buy no shared level.");
    good(engine.adopt_offline_changes(changes), "adopt within the balance");
    require(shared_level(engine.state()) == pool && game.game.soul_level == pool
            && unspent_points(engine.state(), 1) == balance - 4 && unspent_points(engine.state(), 2) == balance,
        "The page spends its own balance and the shared pricing level returns.");

    // Gear changed without the mod while SL is rebuilt: the restore refuses it.
    reload_without_mod(game, engine.state()); game.game.equipment[10] = {};
    error(engine.restore_shared_level_after_load(), Error::ExternalProgression, "Changed gear blocks the plain restore");
    good(engine.quote_offline_changes(changes), "quote changed gear");
    require(changes.gear_changed && !changes.stat_points && !changes.new_levels, "Only gear differs.");
    const auto gear = game.game.equipment;
    good(engine.adopt_offline_changes(changes), "adopt changed gear");
    require(engine.state().presets[1].equipment == gear && game.game.equipment == gear && game.game.soul_level == pool,
        "The active page takes the worn gear; the actor keeps it.");
    Engine restarted(game, f.file, SwapMode::SharedLevels);
    good(restarted.load(), "an adopted profile loads without a mismatch");
}

void offline_progress_refuses_ambiguous_images() {
    Fixture f("offline-refusals", SwapMode::SharedLevels);
    auto& engine = f.engine; auto& game = f.game; OfflineChanges changes;
    const auto first = game.game;
    good(engine.activate(1), "wear an all-one page");
    const auto second = game.game; const auto revision = engine.state().revision;
    const auto refused = [&](Error expected, const char* why) {
        const auto image = game.game;
        error(engine.quote_offline_changes(changes), expected, why);
        require(game.game == image && engine.state().revision == revision && changes.preset == PresetCount,
            "A refusal changes neither the actor nor the profile.");
        game.game = second;
    };
    // An older save where Build1 was worn only looks like many raised stats.
    game.game = first; reload_without_mod(game, engine.state());
    refused(Error::ExternalProgression, "Another build's attributes are never progress");
    game.game.stats = engine.state().class_base; reload_without_mod(game, engine.state());
    refused(Error::ExternalProgression, "A recreated character never inherits the old profile's levels");
    game.game.stats[0] += 2;  // in memory only: SL still is the pricing level
    refused(Error::ExternalProgression, "SL must be derived from the attributes");
    game.game.stats[3] += 1; game.game.soul_level = 400;
    refused(Error::ExternalProgression, "An unexplained level is refused");
    game.game.stats[0] = 0;
    refused(Error::StatLimit, "Invalid attributes are refused");
    game.game.character_id = "other";
    refused(Error::WrongCharacter, "Another character is refused");
    game.context.alive = false;
    refused(Error::UnsafeSwitch, "A dead character is refused");
    game.context.alive = true;
    good(engine.activate(0), "back to the first page");
    game.game.stats[0] -= 1; reload_without_mod(game, engine.state());
    error(engine.quote_offline_changes(changes), Error::ExternalProgression, "A lowered attribute is a respec, not progress");
    Fixture gear("offline-gear-mode", SwapMode::EquipmentOnly);
    error(gear.engine.quote_offline_changes(changes), Error::InvalidState, "Other modes never adopt stats");
}

void profile_folder_migration() {
    namespace fs = std::filesystem;
    const fs::path root = fs::path("tests") / "core-temp" / "migration";
    remove_test_directory(root);
    const auto old_folder = root / "old", data = root / "data" / "nested";
    const auto write = [](const fs::path& path, const std::string& text) {
        fs::create_directories(path.parent_path()); std::ofstream(path, std::ios::binary) << text;
    };
    const auto text = [](const fs::path& path) {
        std::vector<char> bytes; require(runtime::read_file(path, bytes), "readable file"); return std::string(bytes.begin(), bytes.end());
    };
    write(old_folder / "shared-level-profiles" / "a.builds", std::string("one\0two", 7));
    write(old_folder / "shared-level-profiles" / "a.builds.pending", "journal");
    write(old_folder / "BuildSwap.log", "not a profile");
    // An interrupted earlier copy must not survive as a profile.
    write(data / "shared-level-profiles.migrating" / "stale.builds", "half");
    std::string detail;
    require(runtime::migrate_profiles(old_folder, data, detail) && !detail.empty(), "first start copies the profiles");
    require(text(data / "shared-level-profiles" / "a.builds") == std::string("one\0two", 7)
            && text(data / "shared-level-profiles" / "a.builds.pending") == "journal"
            && !fs::exists(data / "shared-level-profiles" / "stale.builds")
            && !fs::exists(data / "shared-level-profiles.migrating") && !fs::exists(data / "equipment-profiles")
            && !fs::exists(data / "BuildSwap.log"), "exact profiles and journals only");
    require(text(old_folder / "shared-level-profiles" / "a.builds") == std::string("one\0two", 7), "the source stays");
    write(data / "shared-level-profiles" / "a.builds", "newer");
    write(old_folder / "shared-level-profiles" / "b.builds", "late");
    require(runtime::migrate_profiles(old_folder, data, detail) && detail.empty(), "later starts copy nothing");
    require(text(data / "shared-level-profiles" / "a.builds") == "newer" && !fs::exists(data / "shared-level-profiles" / "b.builds"),
        "existing data is never merged or replaced");
    require(runtime::migrate_profiles(data, data, detail) && detail.empty(), "the same folder is not migrated");
    require(runtime::migrate_profiles(root / "missing", root / "fresh", detail) && fs::is_directory(root / "fresh"),
        "a new player simply gets the folder");
    write(root / "file", "x");
    require(!runtime::migrate_profiles(old_folder, root / "file" / "data", detail) && !detail.empty(),
        "an unusable folder refuses instead of starting empty");
    remove_test_directory(root);
}

// Souls can change between a switch and its native save (for example on death).
// A strict rule would block every build, and no restart could resolve the journal.
void foreign_souls_do_not_block_a_switch() {
    for (const bool dies : {false, true}) {
        Fixture f("foreign-souls", SwapMode::SharedLevels);
        auto& game = f.game;
        good(f.engine.activate(1), "wear the all-one page");
        game.deferred_save = true;
        const auto native_before = game.game; const auto active_before = f.engine.state().active_index;
        error(f.engine.activate(9), Error::InvalidIndex, "unknown page");
        good(f.engine.activate(0), "switch with a pending native save");
        require(f.engine.pending_native_save(), "The switch waits for its save.");
        const auto id = f.engine.pending_transaction_id();
        auto saved = game.game; saved.souls = dies ? 0 : saved.souls + 1300;
        auto wrong = saved; wrong.stats[0] += 1;
        error(f.engine.confirm_native_save(id, wrong), Error::AdapterFailure, "Other attributes are never accepted");
        wrong = saved; wrong.soul_level += 1;
        error(f.engine.confirm_native_save(id, wrong), Error::AdapterFailure, "Another level is never accepted");
        game.game.souls = saved.souls;
        {
            // Quit before the receipt: DS2 also rebuilds SL from the attributes.
            auto reloaded = game; reload_without_mod(reloaded, f.engine.state());
            const auto image = reloaded.game;
            Engine restarted(reloaded, f.file, SwapMode::SharedLevels);
            error(restarted.load(), Error::RecoveryRequired, "The journal survives a restart");
            const auto applies = reloaded.applies;
            auto other = reloaded; other.game.stats[2] += 1;
            Engine refused(other, f.file, SwapMode::SharedLevels);
            error(refused.load(), Error::RecoveryRequired, "pending");
            error(refused.recover(), Error::RecoveryRequired, "A different character image stays blocked");
            good(restarted.recover(), "souls from play do not block the recovery");
            require(reloaded.game == image && reloaded.applies == applies && restarted.state().active_index == 0
                    && !restarted.recovery_required(), "Recovery settles only the profile; souls are never written.");
            require(active_before == 1 && native_before.character_id == image.character_id, "fixture");
        }
    }
    // DS2 can rebuild SL from the new attributes before the save is serialized.
    {
        Fixture f("derived-level-confirm", SwapMode::SharedLevels);
        good(f.engine.activate(1), "wear the all-one page"); good(f.engine.activate(0), "back");
        f.game.deferred_save = true;
        good(f.engine.activate(1), "switch with a pending save");
        auto rebuilt = f.game; reload_without_mod(rebuilt, f.engine.state());
        require(rebuilt.game.soul_level != f.game.game.soul_level, "The unallocated page has a lower derived level.");
        auto wrong = rebuilt.game; wrong.soul_level += 1;
        if (wrong.soul_level != f.game.game.soul_level)
            error(f.engine.confirm_native_save(f.engine.pending_transaction_id(), wrong), Error::AdapterFailure,
                "Only the exact derived level is accepted");
        const auto ledger = f.engine.state();
        good(f.engine.confirm_native_save(f.engine.pending_transaction_id(), rebuilt.game), "confirm with the derived level");
        f.game.game = rebuilt.game;
        good(f.engine.restore_shared_level_after_load(), "put the shared pricing level back in play");
        require(f.game.game.soul_level == shared_level(ledger) && shared_level(f.engine.state()) == shared_level(ledger)
                && unspent_points(f.engine.state(), 1) == unspent_points(ledger, 1), "No level or point is gained.");
    }
    // A confirmation in the same process accepts the changed souls too.
    Fixture f("foreign-souls-confirm", SwapMode::SharedLevels);
    good(f.engine.activate(1), "wear the second page"); f.game.deferred_save = true;
    good(f.engine.activate(0), "switch back"); auto saved = f.game.game; saved.souls += 7;
    good(f.engine.confirm_native_save(f.engine.pending_transaction_id(), saved), "confirm after a kill");
    require(!f.engine.pending_native_save(), "Builds work again.");
    // A purchase owns its souls: the old exact rule stays.
    Fixture paid("owned-souls", SwapMode::SharedLevels);
    paid.game.deferred_save = true; paid.game.context.at_herald = true;
    AllocationQuote quote; Stats target = paid.engine.state().presets[0].allocated; target[1] += 1;
    good(paid.engine.quote_allocation(0, target, quote), "quote one level");
    require(quote.new_levels == 1 && quote.cost > 0, "The level costs souls.");
    good(paid.engine.allocate_and_buy(quote), "buy one level");
    auto bought = paid.game.game; bought.souls += 1;
    error(paid.engine.confirm_native_save(paid.engine.pending_transaction_id(), bought), Error::AdapterFailure,
        "Souls of a purchase must match exactly");
    bought = paid.game.game; bought.soul_level -= 1;
    error(paid.engine.confirm_native_save(paid.engine.pending_transaction_id(), bought), Error::AdapterFailure,
        "The level of a purchase must match exactly");
    paid.game.game.souls += 1;
    Engine restarted(paid.game, paid.file, SwapMode::SharedLevels);
    error(restarted.load(), Error::RecoveryRequired, "pending purchase");
    error(restarted.recover(), Error::RecoveryRequired, "An ambiguous purchase is never guessed");
}

void level_restore_policy_rules() {
    using Policy = runtime::LevelRestorePolicy;
    {   // The immediate correction: only after the level was right in this load.
        runtime::LevelReassertGate gate;
        require(!gate.allowed("a", 1), "A fresh load uses the journaled restore.");
        gate.level_is_right("a");
        require(gate.allowed("a", 1) && !gate.allowed("b", 1), "Only the character that was right.");
        require(gate.corrected() && !gate.corrected(), "Log once per build change.");
        for (int i = 0; i < 18; ++i) { require(gate.allowed("a", 1), "below the cap"); gate.corrected(); }
        require(!gate.allowed("a", 1) && gate.allowed("a", 2), "A never-ending reset is handed to the policy.");
        gate.unloaded();
        require(!gate.allowed("a", 2), "After a death, a quit or another load it must be right again first.");
    }
    {   // Quick ordinary switching: a reset after every new revision is restored.
        Policy policy; std::uint64_t now = 1000, revision = 10;
        for (int i = 0; i < 12; ++i) {
            ++revision;  // the switch
            require(policy.due(now, "a", revision), "Every switch may be followed by one restore.");
            policy.restored(now, ++revision); now += 600;
        }
        require(!policy.paused(), "Ordinary switching never pauses the restores.");
    }
    {   // The game resets the level again and again without any build change.
        Policy policy; std::uint64_t now = 1000, revision = 10; int restores = 0;
        for (int i = 0; i < 200; ++i, now += 100)
            if (policy.due(now, "a", revision)) { policy.restored(now, ++revision); ++restores; }
        require(restores == 3 && policy.paused(), "Three restores in a row, then a pause instead of a save loop.");
        require(!policy.due(now, "a", revision), "still paused");
        require(policy.due(now, "a", revision + 1), "A new build change ends the pause.");
        Policy waiting; now = 1000; revision = 1;
        for (int i = 0; i < 3; ++i, now += 100) { require(waiting.due(now, "a", revision), "in a row"); waiting.restored(now, ++revision); }
        require(!waiting.due(now + 29000, "a", revision) && waiting.due(now + 31000, "a", revision), "The pause ends by itself.");
    }
    {   // One refused attempt, e.g. while dying, must not block the builds for good.
        Policy policy; std::uint64_t now = 1000; int attempts = 0; std::uint64_t last = 0;
        for (; now < 400000; now += 16)
            if (policy.due(now, "a", 5)) {
                require(!attempts || now - last >= 2000, "Never retry every frame.");
                ++attempts; last = now; policy.failed(now);
            }
        require(attempts == 6, "Spaced retries, then only for a new image.");
        policy.settled();
        require(policy.due(now, "a", 5), "A death or a correct level clears old failures.");
        policy.failed(now);
        require(!policy.due(now + 100, "a", 5) && policy.due(now + 100, "b", 5), "Another character starts afresh.");
    }
}

void missing_item_page_stays_editable() {
    for (const auto mode : {SwapMode::SharedLevels, SwapMode::EquipmentOnly}) {
        Fixture f("missing-item", mode);
        const auto gear = f.equipment();  // slot 3: inventory[0], slot 10: inventory[2]
        good(f.engine.save_preset(1, "Traded", gear), "page with two items");
        Equipment available{}; std::size_t missing = 99;
        good(available_equipment(f.game, f.game.game.character_id, gear, available, missing), "all items owned");
        require(available == gear && missing == 0, "Owned items and empty slots must stay exactly as saved.");
        f.game.inventory.erase(f.game.inventory.begin() + 2);  // the player sold the item in slot 10
        const auto before = f.engine.state(); const auto native = f.game.game;
        error(f.engine.activate(1), Error::MissingItem, "A page with a sold item is refused as a whole");
        error(f.engine.save_preset(1, "Traded", gear), Error::MissingItem, "The old gear cannot be saved again");
        require(f.engine.state().revision == before.revision && f.game.game == native, "Refusals change nothing.");
        good(available_equipment(f.game, f.game.game.character_id, gear, available, missing), "filter the sold item");
        auto expected = gear; expected[10] = {};
        require(missing == 1 && available == expected, "Only the sold item's slot becomes empty.");
        require(f.engine.state().presets[1].equipment == gear, "Filtering alone must not change the profile.");
        error(available_equipment(f.game, "other", gear, available, missing), Error::WrongCharacter,
            "Never filter against another character's inventory");
        require(available == Equipment{} && missing == 0, "A refused filter reports no missing items.");
        good(available_equipment(f.game, f.game.game.character_id, gear, available, missing), "filter again");
        good(f.engine.save_preset(1, "Traded", available), "save the repaired page");
        good(f.engine.activate(1), "a repaired page can be worn");
        require(f.game.game.equipment == expected, "The remaining saved item is worn; the sold slot is empty.");
    }
}

void preset_clear_profile_only() {
    Fixture f("preset-clear", SwapMode::SharedLevels);
    good(f.engine.save_preset(0, "Main", f.equipment()), "gear on the first page");
    good(f.engine.activate(1), "switch away from the page to clear");
    const auto native = f.game.game; const auto before = f.engine.state();
    require(before.presets[0].allocated != Stats{} && before.presets[0].equipment != Equipment{},
        "The first page must hold gear and an allocation before clearing.");
    error(f.engine.clear_preset(1), Error::InvalidState, "Never clear the active build");
    error(f.engine.clear_preset(PresetCount), Error::InvalidIndex, "Reject an unknown page");
    f.game.context.alive = false;
    error(f.engine.clear_preset(0), Error::UnsafeSwitch, "Clear needs a loaded character");
    f.game.context.alive = true; f.game.context.can_switch = false;  // inside the native bonfire menu
    require(f.engine.state().revision == before.revision, "Refused clears must not write a generation.");
    good(f.engine.clear_preset(0), "clear an inactive build");
    const auto& after = f.engine.state();
    require(f.game.game == native && after.revision == before.revision + 1 && !f.engine.pending_native_save(),
        "Clearing must be one profile-only generation without native changes or saves.");
    const auto& cleared = after.presets[0];
    require(cleared.equipment == Equipment{} && cleared.spells == SpellLoadout{}
            && cleared.allocated == before.presets[0].allocated && cleared.name == "Main"
            && cleared.configured == before.presets[0].configured
            && cleared.initial_points == before.presets[0].initial_points
            && unspent_points(after, 0) == unspent_points(before, 0),
        "Clearing removes only gear and spells; name, allocation and balance stay.");
    bool unchanged = after.character_id == before.character_id && after.class_base == before.class_base
        && after.class_level == before.class_level && after.purchased_points == before.purchased_points
        && after.active_index == before.active_index && after.secondary_unit_base == before.secondary_unit_base
        && after.spells_initialized == before.spells_initialized;
    for (std::size_t page = 1; page < PresetCount; ++page) {
        const auto& a = after.presets[page]; const auto& b = before.presets[page];
        unchanged = unchanged && a.name == b.name && a.equipment == b.equipment && a.allocated == b.allocated
            && a.spells == b.spells && a.configured == b.configured && a.initial_points == b.initial_points;
    }
    require(unchanged, "Clearing one page must not touch other pages, balances or the active page.");
    const auto revision = after.revision;
    good(f.engine.clear_preset(0), "clear an already empty page");
    good(f.engine.clear_preset(2), "clear an untouched page");
    require(f.engine.state().revision == revision, "An empty page needs no new generation.");
    Engine reloaded(f.game, f.file, SwapMode::SharedLevels); good(reloaded.load(), "reload cleared profile");
    require(reloaded.state().presets[0].equipment == Equipment{} && reloaded.state().presets[0].spells == SpellLoadout{}
            && reloaded.state().presets[0].allocated == before.presets[0].allocated
            && reloaded.state().presets[0].name == "Main", "A cleared page must persist.");
}

void health_share_across_switches() {
    using native::HealthShare; using native::HealthShareMemory;
    require(HealthShare{1200, 1200}.of(900) == 900 && HealthShare{900, 900}.of(1200) == 1200,
            "Full health stays full in both directions.");
    require(HealthShare{600, 1200}.of(900) == 450, "Half stays half.");
    require(HealthShare{1, 2000}.of(500) == 1, "A living character never drops to 0.");
    require(HealthShare{1300, 1200}.of(900) == 900, "Health above the old maximum counts as full.");
    require(HealthShare{0, 1200}.of(900) == 0 && HealthShare{600, 0}.of(900) == 0, "No share without health and maximum.");
    for (std::int32_t hp = 1; hp <= 1500; ++hp)
        for (const std::int32_t target : {300, 899, 1501, 2400})
            require(std::int64_t(HealthShare{hp, 1500}.of(target)) * 1500 <= std::int64_t(std::max(hp, 1)) * target ||
                    HealthShare{hp, 1500}.of(target) == 1, "A switch never heals: rounding is always down.");
    {   // The main case: Vigor differs between the builds.
        const std::uintptr_t actor = 0x1000; HealthShareMemory memory;
        std::int32_t hp = 1111, maximum = 1500;
        const auto first = memory.current(actor, hp, maximum);
        for (int i = 0; i < 100; ++i) {
            const auto share = memory.current(actor, hp, maximum);
            require(share.hp == first.hp && share.maximum == first.maximum, "The exact share is kept between switches.");
            maximum = maximum == 1500 ? 310 : 1500;
            hp = share.of(maximum); memory.wrote(actor, hp, maximum, share);
        }
        require(maximum == 1500 && hp == 1111, "A hundred switches back and forth lose no health at all.");
        memory.wrote(actor, 222, 310, {1111, 1500});
        require(memory.current(actor, 200, 310).hp == 200, "A hit after the switch starts a new share.");
        require(memory.current(actor, 222, 330).hp == 222, "A changed maximum starts a new share.");
        require(memory.current(actor, 222, 314).hp == 1111, "The game's own nudge of a few points keeps the share.");
        require(memory.current(actor + 8, 222, 310).hp == 222, "Another actor starts a new share.");
        require(memory.current(actor, 222, 310).hp == 1111, "Untouched health reuses the exact share.");
    }
    {   // Replay of the in-game probe: builds 1-4 three times, then build 5. After
        // builds 3 and 4 the game moved the maximum by 4 points by itself.
        const std::uintptr_t actor = 0x2000; HealthShareMemory memory;
        std::int32_t hp = 582, maximum = 1162;
        struct Step { std::int32_t maximum, nudged_to; };
        const Step cycle[] = {{1373, 1373}, {564, 564}, {546, 550}, {556, 552}};
        for (int round = 0; round < 3; ++round)
            for (const auto step : cycle) {
                const auto share = memory.current(actor, hp, maximum);
                hp = share.of(step.maximum); memory.wrote(actor, hp, step.maximum, share);
                maximum = step.nudged_to;
            }
        const auto share = memory.current(actor, hp, maximum);
        hp = share.of(1162);
        require(hp == 582, "Thirteen switches with the game's nudges return exactly 582 of 1162 (the probe saw 574).");
    }
}

void attack_delays_build_switch() {
    using native::PlayerAction; using native::classify_action;
    require(classify_action(2) == PlayerAction::Attacking && classify_action(6) == PlayerAction::Attacking,
            "An attack and its recovery delay a build switch.");
    for (const std::int32_t free : {0, 3, 4, 5})
        require(classify_action(free) == PlayerAction::Free, "Idle, walking and sprinting switch at once.");
    for (const std::int32_t odd : {-1, 1, 7, 255, 0x7fffffff})
        require(classify_action(odd) == PlayerAction::Unknown, "An unknown or unreadable state never delays a switch.");
}
} // namespace

int main() {
    const std::pair<const char*, void(*)()> tests[] = {
        {"spells/separate pages/order/ownership/reload",separate_native_spell_pages},
        {"spells/native receipt/recovery/v6 import",spell_receipts_and_legacy_import},
        {"ordinary native gear/capture/return/draft isolation",ordinary_equipment_capture_and_draft_isolation},
        {"build names/profile-only rename/validation",preset_rename_profile_only},
        {"build clear/profile-only/inactive only",preset_clear_profile_only},
        {"missing item/page stays editable/repair",missing_item_page_stays_editable},
        {"offline progress/exact adoption/balance first",offline_progress_is_adopted_only_when_exact},
        {"offline progress/ambiguous images refused",offline_progress_refuses_ambiguous_images},
        {"profile folder/one-time exact migration",profile_folder_migration},
        {"level restore/switching/fighting game/retries",level_restore_policy_rules},
        {"health share/switch keeps percentage/no drift",health_share_across_switches},
        {"attack/switch waits for the attack to end",attack_delays_build_switch},
        {"foreign souls/switch survives/purchase stays exact",foreign_souls_do_not_block_a_switch},
        {"bootstrap/binding", bootstrap_and_binding}, {"shared economy", shared_economy},
        {"gear/ready", gear_and_ready}, {"allocation/limits", allocation_and_limits},
        {"transaction rollback", transaction_failures}, {"durable recovery", pending_recovery_and_persistence_failure},
        {"corruption/native progression", corruption_and_external_progression},
        {"unsupported/truncated storage", unsupported_and_truncated_files},
        {"number keys/focus/hold", number_key_latching},
        {"number keys/exact build activation", number_key_exact_build_activation},
        {"expanded equipment storage/journal", extended_equipment_storage},
        {"legacy 14-slot migration/journal", legacy_equipment_migration},
        {"native progression/unspent points", native_progression_with_unspent_points},
        {"correlated native save", deferred_save_confirmation},
        {"save request ordering/retry", save_request_order_and_retry},
        {"restart before native save", restart_before_native_save},
        {"restart after native save", restart_after_native_save},
        {"durable ordinary native purchase", durable_native_progression_import},
        {"ordinary import storage failure", native_import_storage_failure},
        {"equipment-only/native progression/isolation", equipment_only_swaps_and_progression},
        {"equipment-only/native save/recovery", equipment_only_native_save_and_recovery},
        {"equipment-only/storage rollback", equipment_only_failure_rollback},
        {"native save/queued versus active", queued_save_does_not_block_equipment},
        {"native menus/block actor mutation", native_menus_block_build_mutation},
        {"native menus/held keys and cleanup", native_menu_keys_do_not_replay_after_close},
        {"initial equipment/first build/persistence", initial_equipment_is_first_build},
        {"shared levels/stat sum initial credit/import", shared_levels_initial_credit_and_import},
        {"shared levels/active allocation/unspent switch", shared_levels_active_allocation_and_unspent_switch},
        {"shared levels/exact quote/one purchase", shared_levels_quotes_and_purchase},
        {"shared levels/native receipt/restart", shared_levels_save_receipts_and_recovery},
        {"shared levels/actual level credit", shared_levels_credit_uses_actual_level},
        {"shared UI/real gear swaps/stat gate closed", shared_ui_retains_real_equipment_swaps},
        {"Herald/shared purchase/free existing points", herald_shared_purchase_and_free_points},
        {"Herald/native price/active build/safety", herald_purchase_quotes_and_safety},
        {"Herald/combined receipt/owned rollback", herald_combined_purchase_receipts_and_rollback},
        {"shared reload/pricing SL/full and unspent credit", shared_reload_restores_only_pricing_level},
        {"shared reload/refuse unowned changes and menus", shared_reload_rejects_unowned_changes},
        {"shared reload/derived pending endpoints", shared_reload_pending_recovery_endpoints},
        {"shared reload/purchase recovery/failed restoration", shared_reload_purchase_recovery_and_failed_restore},
        {"shared empty builds/digits3-5/all28 slots/return", shared_empty_pages_direct_keys_and_return},
        {"shared empty builds/menu guard/rollback/restart", shared_empty_page_failure_and_recovery},
        {"Herald/build level/class base/free paid returned points", herald_level_counts_active_build_allocation},
        {"secondary unit/stats level cap/first build/reload", secondary_unit_stats_levels_caps_and_reload},
        {"secondary unit/v3 upgrade/native save/recovery", legacy_secondary_upgrade_and_save_recovery},
        {"secondary credit/stat sum/v4-v5 migration/recovery", secondary_credit_uses_class_stat_sum},
        {"secondary credit/caps/overallocated refusal", stat_credit_caps_and_overallocated_refusal},
        {"Herald/stat credit above pricing SL/signed ledger", herald_stat_credit_exceeding_pricing_level},
        {"Native statistics/stat budget57/bounds/legacy", native_statistics_stat_budget_boundaries},
        {"Herald/confirm57/native plan/rollback/save receipt", confirm_stat_credit_through_native_plan_and_receipt},
        {"bootstrap/loading identity/class/stable scene", character_bootstrap_waits_for_loaded_data},
        {"bootstrap/failed first attempt/retry/no actor writes", character_bootstrap_retries_failed_initialization}
    };
    std::size_t passed = 0;
    for (const auto& test : tests) {
        try { test.second(); ++passed; std::cout << "PASS " << test.first << '\n'; }
        catch (const std::exception& exception) {
            std::cerr << "FAIL " << test.first << ": " << exception.what() << '\n'; return 1;
        }
    }
    std::cout << "Passed " << passed << " core test groups.\n";
    return 0;
}
