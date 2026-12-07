#include "build_system.hpp"

#include <algorithm>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace ds2build {
namespace {
constexpr std::size_t MaxFileBytes = 131072;
constexpr std::uint32_t FormatVersion = 2;
constexpr unsigned char Magic[8] = {'D','S','2','B','L','D',1,0};
Result validate_for_mode(const State&, SwapMode);
enum class FileKind : std::uint32_t { State = 1, Journal = 2, EquipmentState = 3, EquipmentJournal = 4,
    SharedState = 5, SharedJournal = 6 };
FileKind state_kind(SwapMode mode) { return mode == SwapMode::SharedLevels ? FileKind::SharedState : mode == SwapMode::EquipmentOnly ? FileKind::EquipmentState : FileKind::State; }
FileKind journal_kind(SwapMode mode) { return mode == SwapMode::SharedLevels ? FileKind::SharedJournal : mode == SwapMode::EquipmentOnly ? FileKind::EquipmentJournal : FileKind::Journal; }
bool same_progression(const GameSnapshot& a, const GameSnapshot& b) {
    return a.stats == b.stats && a.soul_level == b.soul_level && a.souls == b.souls;
}
// Only a purchase moves souls. A build switch, a level restore or an adoption
// journals the same souls on both sides and does not own them: a kill, a
// recovered bloodstain or a death may change them before the native save starts
// or before a restart. Attributes, level, gear and spells stay exact.
GameSnapshot without_foreign_souls(GameSnapshot actual, const GameSnapshot& expected,
                                   const GameSnapshot& before, const GameSnapshot& after, SwapMode mode) {
    if (mode == SwapMode::SharedLevels && before.souls == after.souls) actual.souls = expected.souls;
    return actual;
}
bool same_transaction_domain(const GameSnapshot& a, const GameSnapshot& b, SwapMode mode) {
    return mode == SwapMode::EquipmentOnly ? a.character_id == b.character_id && a.equipment == b.equipment : a == b;
}
bool rebuilt_shared_level(const State& state, std::uint32_t& level) {
    if (state.active_index >= PresetCount) return false;
    const auto allocated = allocated_points(state.presets[state.active_index]);
    if (allocated < 0) return false;
    const auto derived = native_stat_level({state.class_base,state.class_level},effective_stats(state,state.active_index));
    if (derived > 838) return false;
    level = static_cast<std::uint32_t>(derived); return true;
}
bool same_reloaded_transaction_domain(const GameSnapshot& actual, const GameSnapshot& expected,
                                      const State& state, SwapMode mode) {
    auto comparable=actual;
    // v3..v6 journals did not own attunement. Their exact original stat/gear
    // domains remain recoverable without treating new spell fields as zero.
    if(mode==SwapMode::SharedLevels && !state.spells_initialized && expected.spells==SpellLoadout{})
        comparable.spells={};
    if (same_transaction_domain(comparable, expected, mode)) return true;
    if (mode != SwapMode::SharedLevels) return false;
    std::uint32_t derived = 0;
    if (!rebuilt_shared_level(state, derived) || expected.character_id != state.character_id ||
        expected.stats != effective_stats(state, state.active_index) ||
        (expected.soul_level != shared_level(state) && expected.soul_level != derived)) return false;
    // Reload may rebuild SL only. Souls, every attribute and all 28 equipment
    // identities must still match the journal endpoint exactly. No actor write.
    auto reloaded = expected; reloaded.soul_level = derived;
    return comparable == reloaded;
}

struct Writer {
    std::vector<unsigned char> bytes;
    std::uint32_t version = FormatVersion;
    void integer(std::uint64_t value, unsigned count) {
        for (unsigned i = 0; i < count; ++i) bytes.push_back(static_cast<unsigned char>(value >> (i * 8)));
    }
    void string(const std::string& value) {
        integer(value.size(), 4);
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
};

struct Reader {
    const std::vector<unsigned char>& bytes;
    std::size_t offset = 0;
    bool valid = true;
    std::uint32_t version = FormatVersion;
    std::uint64_t integer(unsigned count) {
        if (!valid || count > 8 || count > bytes.size() - std::min(offset, bytes.size())) {
            valid = false; return 0;
        }
        std::uint64_t value = 0;
        for (unsigned i = 0; i < count; ++i) value |= static_cast<std::uint64_t>(bytes[offset++]) << (i * 8);
        return value;
    }
    std::string string(std::size_t max_length) {
        auto length = integer(4);
        if (!valid || length > max_length || length > bytes.size() - std::min(offset, bytes.size())) {
            valid = false; return {};
        }
        std::string value(bytes.begin() + offset, bytes.begin() + offset + static_cast<std::size_t>(length));
        offset += static_cast<std::size_t>(length);
        if (value.find('\0') != std::string::npos) valid = false;
        return value;
    }
};

std::uint32_t checksum(const std::vector<unsigned char>& bytes) {
    std::uint32_t crc = 0xffffffffu;
    for (auto byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

void write_stats(Writer& writer, const Stats& value) {
    for (auto stat : value) writer.integer(static_cast<std::uint32_t>(stat), 4);
}
Stats read_stats(Reader& reader) {
    Stats result{};
    for (auto& stat : result) stat = static_cast<std::int32_t>(reader.integer(4));
    return result;
}
void write_equipment(Writer& writer, const Equipment& value) {
    for (const auto& item : value) {
        writer.integer(item.instance_id, 8); writer.integer(item.item_id, 4);
        writer.integer(item.upgrade, 2); writer.integer(item.infusion, 2);
    }
}
Equipment read_equipment(Reader& reader) {
    Equipment result{};
    const auto slots = reader.version == 1 ? GearSlotCount : EquipmentCount;
    for (std::size_t i = 0; i < slots; ++i) {
        auto& item = result[i];
        item.instance_id = reader.integer(8); item.item_id = static_cast<std::uint32_t>(reader.integer(4));
        item.upgrade = static_cast<std::uint16_t>(reader.integer(2));
        item.infusion = static_cast<std::uint16_t>(reader.integer(2));
    }
    return result;
}
void write_spells(Writer& writer, const SpellLoadout& spells) {
    for (const auto& spell : spells) {
        writer.integer(spell.instance_id, 8); writer.integer(spell.item_id, 4);
    }
}
SpellLoadout read_spells(Reader& reader) {
    SpellLoadout spells{};
    for (auto& spell : spells) {
        spell.instance_id = reader.integer(8);
        spell.item_id = static_cast<std::uint32_t>(reader.integer(4));
    }
    return spells;
}
Result validate_spells(const SpellLoadout& spells) {
    bool empty_seen = false;
    for (std::size_t i = 0; i < spells.size(); ++i) {
        const auto& spell = spells[i];
        if (spell.empty()) { empty_seen = true; continue; }
        if (empty_seen || !spell.item_id || !spell.instance_id || spell.instance_id > 3840 ||
            spell.upgrade || spell.infusion)
            return Result::failure(Error::InvalidItem, "Invalid or noncontiguous spell binding.");
        for (std::size_t j = 0; j < i; ++j)
            if (spells[j].instance_id == spell.instance_id)
                return Result::failure(Error::InvalidItem, "One scroll cannot occupy two spell slots.");
    }
    return Result::success();
}
void write_state(Writer& writer, const State& state) {
    writer.string(state.character_id); write_stats(writer, state.class_base);
    writer.integer(state.class_level, 4); writer.integer(state.purchased_points, 4);
    writer.integer(state.active_index, 4); writer.integer(state.revision, 8);
    if (writer.version >= 4) writer.integer(state.secondary_unit_base ? 1 : 0, 1);
    if (writer.version >= 7) writer.integer(state.spells_initialized ? 1 : 0, 1);
    for (const auto& preset : state.presets) {
        writer.string(preset.name); write_equipment(writer, preset.equipment);
        write_stats(writer, preset.allocated); writer.integer(preset.configured ? 1 : 0, 1);
        if (writer.version >= 3) writer.integer(preset.initial_points, 4);
        if (writer.version >= 7) write_spells(writer, preset.spells);
    }
}
State read_state(Reader& reader) {
    State state;
    state.character_id = reader.string(256); state.class_base = read_stats(reader);
    state.class_level = static_cast<std::uint32_t>(reader.integer(4));
    state.purchased_points = static_cast<std::uint32_t>(reader.integer(4));
    state.active_index = static_cast<std::uint32_t>(reader.integer(4)); state.revision = reader.integer(8);
    if (reader.version >= 4) {
        const auto policy = reader.integer(1);
        if (policy > 1) reader.valid = false;
        state.secondary_unit_base = policy == 1;
    }
    if (reader.version >= 7) {
        const auto policy = reader.integer(1);
        if (policy > 1) reader.valid = false;
        state.spells_initialized = policy == 1;
    }
    for (auto& preset : state.presets) {
        preset.name = reader.string(96); preset.equipment = read_equipment(reader);
        preset.allocated = read_stats(reader);
        auto configured = reader.integer(1);
        if (configured > 1) reader.valid = false;
        preset.configured = configured == 1;
        if (reader.version >= 3) preset.initial_points = static_cast<std::uint32_t>(reader.integer(4));
        if (reader.version >= 7) preset.spells = read_spells(reader);
    }
    return state;
}
void write_snapshot(Writer& writer, const GameSnapshot& game) {
    writer.string(game.character_id); writer.integer(game.souls, 8);
    write_stats(writer, game.stats); write_equipment(writer, game.equipment);
    writer.integer(game.soul_level, 4);
    if (writer.version >= 7) write_spells(writer, game.spells);
}
GameSnapshot read_snapshot(Reader& reader) {
    GameSnapshot game;
    game.character_id = reader.string(256); game.souls = reader.integer(8);
    game.stats = read_stats(reader); game.equipment = read_equipment(reader);
    game.soul_level = static_cast<std::uint32_t>(reader.integer(4));
    if (reader.version >= 7) game.spells = read_spells(reader);
    return game;
}
struct Journal {
    State before;
    State after;
    GameSnapshot game_before;
    GameSnapshot game_after;
};

std::filesystem::path pending_path(const std::filesystem::path& file) {
    auto result = file; result += ".pending"; return result;
}

Result remove_file(const std::filesystem::path& file) {
    std::error_code error;
    std::filesystem::remove(file, error);
    if (error) return Result::failure(Error::PersistenceFailure, "Cannot remove transaction journal: " + error.message());
    return Result::success();
}

Result atomic_write(const std::filesystem::path& path, FileKind kind, const Writer& payload) {
    Writer file;
    file.bytes.insert(file.bytes.end(), std::begin(Magic), std::end(Magic));
    file.integer(payload.version, 4); file.integer(static_cast<std::uint32_t>(kind), 4);
    file.integer(payload.bytes.size(), 4); file.integer(checksum(payload.bytes), 4);
    file.bytes.insert(file.bytes.end(), payload.bytes.begin(), payload.bytes.end());
    auto temporary = path; temporary += ".new";
#ifdef _WIN32
    HANDLE handle = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return Result::failure(Error::PersistenceFailure, "Cannot create transaction file.");
    DWORD written = 0;
    bool success = WriteFile(handle, file.bytes.data(), static_cast<DWORD>(file.bytes.size()), &written, nullptr)
        && written == file.bytes.size() && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (!success) return Result::failure(Error::PersistenceFailure, "Cannot flush transaction file.");
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return Result::failure(Error::PersistenceFailure, "Cannot atomically replace transaction file.");
#else
    int descriptor = ::open(temporary.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (descriptor < 0) return Result::failure(Error::PersistenceFailure, "Cannot create transaction file.");
    std::size_t offset = 0;
    while (offset < file.bytes.size()) {
        auto written = ::write(descriptor, file.bytes.data() + offset, file.bytes.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { ::close(descriptor); return Result::failure(Error::PersistenceFailure, "Cannot write transaction file."); }
        offset += static_cast<std::size_t>(written);
    }
    bool success = ::fsync(descriptor) == 0;
    ::close(descriptor);
    if (!success || ::rename(temporary.c_str(), path.c_str()) != 0)
        return Result::failure(Error::PersistenceFailure, "Cannot atomically replace transaction file.");
    auto parent = path.parent_path();
    if (parent.empty()) parent = ".";
    descriptor = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY);
    if (descriptor < 0) return Result::failure(Error::PersistenceFailure, "Cannot open storage directory for flush.");
    success = ::fsync(descriptor) == 0; ::close(descriptor);
    if (!success) return Result::failure(Error::PersistenceFailure, "Cannot flush storage directory.");
#endif
    return Result::success();
}

Result read_payload(const std::filesystem::path& path, FileKind expected, std::vector<unsigned char>& payload,
                    std::uint32_t& version) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream) return Result::failure(Error::PersistenceFailure, "Cannot read saved build file.");
    auto length = stream.tellg();
    if (length < 24 || length > static_cast<std::streamoff>(MaxFileBytes))
        return Result::failure(Error::CorruptFile, "Invalid saved file length.");
    std::vector<unsigned char> bytes(static_cast<std::size_t>(length));
    stream.seekg(0); stream.read(reinterpret_cast<char*>(bytes.data()), length);
    if (!stream || !std::equal(std::begin(Magic), std::end(Magic), bytes.begin()))
        return Result::failure(Error::CorruptFile, "Invalid saved file header.");
    Reader reader{bytes}; reader.offset = 8;
    version = static_cast<std::uint32_t>(reader.integer(4));
    const bool shared = expected == FileKind::SharedState || expected == FileKind::SharedJournal;
    if (shared ? (version < 3 || version > 7) : version < 1 || version > FormatVersion)
        return Result::failure(Error::VersionMismatch, "Unsupported saved file version.");
    if (reader.integer(4) != static_cast<std::uint32_t>(expected))
        return Result::failure(Error::CorruptFile, "Unexpected saved file type.");
    auto payload_length = reader.integer(4); auto expected_crc = reader.integer(4);
    if (payload_length != bytes.size() - 24)
        return Result::failure(Error::CorruptFile, "Saved file length mismatch.");
    payload.assign(bytes.begin() + 24, bytes.end());
    if (checksum(payload) != expected_crc)
        return Result::failure(Error::CorruptFile, "Saved file checksum mismatch.");
    return Result::success();
}

Result save_state_file(const std::filesystem::path& path, const State& state, SwapMode mode) {
    auto valid = validate_for_mode(state, mode); if (!valid) return valid;
    Writer writer; writer.version = mode == SwapMode::SharedLevels ? 7 : FormatVersion; write_state(writer, state);
    return atomic_write(path, state_kind(mode), writer);
}
Result save_journal(const std::filesystem::path& path, const Journal& journal, SwapMode mode) {
    Writer writer; writer.version = mode == SwapMode::SharedLevels ? 7 : FormatVersion;
    write_state(writer, journal.before); write_state(writer, journal.after);
    write_snapshot(writer, journal.game_before); write_snapshot(writer, journal.game_after);
    return atomic_write(path, journal_kind(mode), writer);
}
Result load_journal(const std::filesystem::path& path, Journal& journal, SwapMode mode) {
    std::vector<unsigned char> bytes;
    std::uint32_t version = 0;
    auto result = read_payload(path, journal_kind(mode), bytes, version); if (!result) return result;
    Reader reader{bytes}; reader.version = version;
    journal.before = read_state(reader); journal.after = read_state(reader);
    journal.game_before = read_snapshot(reader); journal.game_after = read_snapshot(reader);
    if (!reader.valid || reader.offset != bytes.size() || !validate_for_mode(journal.before, mode) || !validate_for_mode(journal.after, mode)
        || !validate_spells(journal.game_before.spells) || !validate_spells(journal.game_after.spells)
        || journal.before.revision == std::numeric_limits<std::uint64_t>::max()
        || journal.after.revision != journal.before.revision + 1
        || journal.before.character_id != journal.after.character_id
        || journal.before.class_base != journal.after.class_base
        || journal.before.class_level != journal.after.class_level
        || (journal.before.secondary_unit_base && !journal.after.secondary_unit_base)
        || journal.game_before.character_id != journal.before.character_id
        || journal.game_after.character_id != journal.before.character_id
        || (mode == SwapMode::EquipmentOnly ? !same_progression(journal.game_before, journal.game_after)
            : (journal.game_after.soul_level != shared_level(journal.after)
                || journal.game_after.stats != effective_stats(journal.after, journal.after.active_index))))
        return Result::failure(Error::CorruptFile, "Invalid transaction journal.");
    return Result::success();
}

Result validate_equipment(const Equipment& equipment) {
    for (std::size_t i = 0; i < equipment.size(); ++i) {
        const auto& item = equipment[i];
        if (item.empty()) continue;
        if (!item.instance_id || !item.item_id)
            return Result::failure(Error::InvalidItem, "An equipped item lacks an inventory instance identity.");
        for (std::size_t previous = 0; previous < i; ++previous)
            if (!equipment[previous].empty() && equipment[previous].instance_id == item.instance_id)
                return Result::failure(Error::InvalidItem, "One inventory instance cannot occupy two equipment slots.");
    }
    return Result::success();
}
std::int32_t capacity(const State& state) {
    std::int32_t result = 0;
    for (auto value : state.class_base) result += StatCap - value;
    return result;
}
Result validate_for_mode(const State& state, SwapMode mode) {
    auto result = validate(state); if (!result) return result;
    if (state.secondary_unit_base && mode != SwapMode::SharedLevels)
        return Result::failure(Error::CorruptFile,"Unit secondary baselines require shared-level mode.");
    for (std::size_t page = 0; page < PresetCount; ++page) {
        const auto expected = mode == SwapMode::SharedLevels && page != 0 ? state.class_level : 0;
        const auto credit = state.presets[page].initial_points;
        // Legacy profiles and journal before-images retain level-based credit.
        const bool corrected = state.secondary_unit_base && page != 0 && credit == expected - 1;
        const bool stat_credit = state.secondary_unit_base && mode == SwapMode::SharedLevels && page != 0 &&
            credit == secondary_initial_points(state);
        if ((credit != expected && !corrected && !stat_credit) ||
            (page > 1 && credit != state.presets[1].initial_points))
            return Result::failure(Error::CorruptFile, "Initial point credit does not match this profile mode.");
    }
    if (mode == SwapMode::SharedLevels && shared_level(state) > 838)
        return Result::failure(Error::StatLimit, "Shared native soul level exceeds 838.");
    return Result::success();
}
bool file_exists(const std::filesystem::path& path) {
    std::error_code error;
    // A failure to inspect the file must not be mistaken for an absent journal.
    bool present = std::filesystem::exists(path, error);
    return present || static_cast<bool>(error);
}
} // namespace

bool ItemIdentity::empty() const { return instance_id == 0 && item_id == 0 && upgrade == 0 && infusion == 0; }
bool operator==(const ItemIdentity& a, const ItemIdentity& b) {
    return a.instance_id == b.instance_id && a.item_id == b.item_id && a.upgrade == b.upgrade && a.infusion == b.infusion;
}
bool operator!=(const ItemIdentity& a, const ItemIdentity& b) { return !(a == b); }
bool operator==(const GameSnapshot& a, const GameSnapshot& b) {
    return a.character_id == b.character_id && a.souls == b.souls && a.stats == b.stats
        && a.equipment == b.equipment && a.soul_level == b.soul_level && a.spells == b.spells;
}
bool operator!=(const GameSnapshot& a, const GameSnapshot& b) { return !(a == b); }
Result Result::failure(Error error, std::string detail) { return {error, std::move(detail)}; }
std::uint32_t shared_level(const State& state) { return state.class_level + state.purchased_points; }
std::int32_t allocated_points(const Preset& preset) {
    std::int64_t sum = 0;
    for (auto value : preset.allocated) sum += value;
    if (sum > std::numeric_limits<std::int32_t>::max()) return std::numeric_limits<std::int32_t>::max();
    if (sum < std::numeric_limits<std::int32_t>::min()) return std::numeric_limits<std::int32_t>::min();
    return static_cast<std::int32_t>(sum);
}
std::int32_t unspent_points(const State& state, std::size_t index) {
    if (index >= PresetCount) return -1;
    return static_cast<std::int32_t>(state.purchased_points + state.presets[index].initial_points) - allocated_points(state.presets[index]);
}
Stats preset_base_stats(const State& state, std::size_t index) {
    if (state.secondary_unit_base && index>0 && index<PresetCount) {
        Stats result; result.fill(1); return result;
    }
    return state.class_base;
}
std::uint32_t preset_base_level(const State& state, std::size_t index) {
    return state.secondary_unit_base && index>0 && index<PresetCount ? 1 : state.class_level;
}
bool secondary_baselines_current(const State& state) {
    if (!state.secondary_unit_base || !state.class_level) return false;
    for (std::size_t page=1;page<PresetCount;++page)
        if (state.presets[page].initial_points != secondary_initial_points(state)) return false;
    return true;
}
std::uint32_t secondary_initial_points(const State& state) {
    std::uint32_t points = 0;
    for (const auto stat : state.class_base) {
        if (stat < 1 || stat > StatCap) return 0;
        points += static_cast<std::uint32_t>(stat - 1);
    }
    return points;
}
std::int64_t native_stat_level(const ClassBase& base, const Stats& stats) {
    std::int64_t level=base.level;
    for(std::size_t i=0;i<StatCount;++i)level+=static_cast<std::int64_t>(stats[i])-base.stats[i];
    return std::max<std::int64_t>(1,level);
}
Stats effective_stats(const State& state, std::size_t index) {
    Stats result{};
    if (index >= PresetCount) return result;
    const auto base=preset_base_stats(state,index);
    for (std::size_t stat = 0; stat < StatCount; ++stat) result[stat] = base[stat] + state.presets[index].allocated[stat];
    return result;
}
bool ready(const State& state, std::size_t index, SwapMode mode) {
    return index < PresetCount && (state.presets[index].configured || mode == SwapMode::SharedLevels) &&
        (mode != SwapMode::FullBuild || unspent_points(state, index) == 0);
}
Result validate(const State& state) {
    if (state.character_id.empty() || state.character_id.size() > 256 || state.character_id.find('\0') != std::string::npos
        || state.active_index >= PresetCount || !state.class_level)
        return Result::failure(Error::InvalidState, "Invalid character binding or active preset.");
    for (auto value : state.class_base)
        if (value < 1 || value > StatCap) return Result::failure(Error::StatLimit, "Class base is outside 1..99.");
    if (state.purchased_points > static_cast<std::uint32_t>(capacity(state))
        || state.class_level > std::numeric_limits<std::uint32_t>::max() - state.purchased_points)
        return Result::failure(Error::StatLimit, "Shared point pool exceeds stat capacity.");
    for (std::size_t page=0;page<PresetCount;++page) {
        const auto& preset=state.presets[page];
        const auto base=preset_base_stats(state,page);
        if (preset.initial_points > StatCount * (StatCap - 1) || state.purchased_points >
            static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) - preset.initial_points)
            return Result::failure(Error::StatLimit, "Initial point credit exceeds supported limits.");
        if (preset.name.empty() || preset.name.size() > 96 || preset.name.find('\0') != std::string::npos)
            return Result::failure(Error::InvalidState, "Preset name must contain 1..96 bytes without NUL.");
        for (std::size_t stat = 0; stat < StatCount; ++stat)
            if (preset.allocated[stat] < 0 || preset.allocated[stat] > StatCap - base[stat])
                return Result::failure(Error::StatLimit, "An allocation exceeds a class base or the 99 stat cap.");
        if (allocated_points(preset) > static_cast<std::int32_t>(state.purchased_points + preset.initial_points))
            return Result::failure(Error::UnspentPoints, "An allocation exceeds the purchased point pool.");
        auto valid = validate_equipment(preset.equipment); if (!valid) return valid;
        valid = validate_spells(preset.spells); if (!valid) return valid;
        if (!state.spells_initialized && preset.spells != SpellLoadout{})
            return Result::failure(Error::InvalidState, "Uninitialized spell pages cannot contain bindings.");
    }
    return Result::success();
}
Result read_state_file(const std::filesystem::path& path, State& state, SwapMode mode) {
    std::vector<unsigned char> bytes;
    std::uint32_t version = 0;
    auto result = read_payload(path, state_kind(mode), bytes, version); if (!result) return result;
    Reader reader{bytes}; reader.version = version; State candidate = read_state(reader);
    if (!reader.valid || reader.offset != bytes.size()) return Result::failure(Error::CorruptFile, "Malformed saved build data.");
    result = validate_for_mode(candidate, mode);
    if (!result) return Result::failure(Error::CorruptFile, result.detail);
    state = std::move(candidate); return Result::success();
}

Engine::Engine(GameAdapter& adapter, std::filesystem::path storage_file, SwapMode mode)
    : adapter_(adapter), storage_file_(std::move(storage_file)), mode_(mode) {}

Result Engine::initialize(const ClassBase& trusted_base, const std::filesystem::path& equipment_source) {
    if (initialized_ || file_exists(storage_file_) || file_exists(pending_path(storage_file_)))
        return Result::failure(Error::InvalidState, "Existing character data must be loaded, never overwritten.");
    GameSnapshot game; Context context;
    auto result = adapter_.read(game, context); if (!result) return result;
    // Gear pages need no class-stat ledger. Record an inert initial baseline;
    // future ordinary level-ups/respecs are read from the actor at each swap.
    ClassBase base = trusted_base;
    if (mode_ == SwapMode::EquipmentOnly) { base.stats = game.stats; base.level = game.soul_level; }
    if (!base.level) return Result::failure(Error::InvalidState, "A trusted starting class level is required.");
    std::uint32_t maximum_points = 0;
    for (auto value : base.stats) {
        if (value < 1 || value > StatCap)
            return Result::failure(Error::StatLimit, "Class base is outside 1..99.");
        maximum_points += static_cast<std::uint32_t>(StatCap - value);
    }
    for (auto value : game.stats)
        if (value < 1 || value > StatCap)
            return Result::failure(Error::StatLimit, "Current native stats are outside 1..99.");
    if (!context.alive || game.soul_level < base.level || game.soul_level - base.level > maximum_points)
        return Result::failure(Error::InvalidState, "Cannot initialize this character state.");
    State next;
    next.character_id = game.character_id; next.class_base = base.stats; next.class_level = base.level;
    next.purchased_points = game.soul_level - base.level;
    for (std::size_t index = 0; index < PresetCount; ++index) {
        auto& preset = next.presets[index]; preset.name = "Build " + std::to_string(index + 1);
        for (std::size_t stat = 0; stat < StatCount; ++stat) preset.allocated[stat] = game.stats[stat] - base.stats[stat];
        if (allocated_points(preset) != static_cast<std::int32_t>(next.purchased_points))
            return Result::failure(Error::InvalidState, "Current stats and soul level do not match the trusted starting class.");
    }
    // Capture exactly what this character wore on first initialization. This
    // is a profile-only snapshot; loading/editing existing pages never reseeds it.
    next.presets[0].equipment = game.equipment;
    next.presets[0].configured = true;
    if (mode_ == SwapMode::SharedLevels) {
        next.presets[0].spells = game.spells;
        next.spells_initialized = true;
    }
    if (mode_ == SwapMode::SharedLevels) {
        next.secondary_unit_base = true;
        // First page keeps the original actor allocation. Every other page
        // starts at nine ones/level1. Replacing the original class stats grants
        // their sum minus nine; purchased levels add one point independently.
        for (std::size_t page = 1; page < PresetCount; ++page) {
            next.presets[page].allocated = {};
            next.presets[page].initial_points = secondary_initial_points(next);
        }
    }
    if (!equipment_source.empty()) {
        if (mode_ != SwapMode::SharedLevels)
            return Result::failure(Error::InvalidState, "Only shared-level initialization may copy gear pages.");
        if (file_exists(pending_path(equipment_source)))
            return Result::failure(Error::RecoveryRequired, "Resolve the equipment journal before importing pages.");
        State gear; result = read_state_file(equipment_source, gear, SwapMode::EquipmentOnly); if (!result) return result;
        if (gear.character_id != game.character_id)
            return Result::failure(Error::WrongCharacter, "Equipment pages belong to another character.");
        if (gear.active_index != 0 || gear.presets[0].equipment != game.equipment)
            return Result::failure(Error::InvalidState, "Activate the original Build1 before shared-level initialization.");
        for (std::size_t page = 0; page < PresetCount; ++page) {
            next.presets[page].name = gear.presets[page].name;
            next.presets[page].equipment = gear.presets[page].equipment;
            next.presets[page].configured = gear.presets[page].configured;
        }
    }
    result = validate(next); if (!result) return result;
    result = save_state_file(storage_file_, next, mode_); if (!result) return result;
    state_ = std::move(next); initialized_ = true; return Result::success();
}

Result Engine::load() {
    State loaded;
    auto result = read_state_file(storage_file_, loaded, mode_); if (!result) return result;
    GameSnapshot game; Context context;
    result = adapter_.read(game, context); if (!result) return result;
    if (game.character_id != loaded.character_id)
        return Result::failure(Error::WrongCharacter, "This build file belongs to another character.");
    state_ = std::move(loaded); initialized_ = true;
    pending_native_save_ = false;
    recovery_required_ = file_exists(pending_path(storage_file_));
    if (recovery_required_) return Result::failure(Error::RecoveryRequired, "An interrupted transaction requires recovery.");
    if (mode_ != SwapMode::EquipmentOnly &&
        (game.soul_level != shared_level(state_) || game.stats != effective_stats(state_, state_.active_index)))
        return Result::failure(Error::ExternalProgression, "Native progression differs from saved builds; reconcile it explicitly.");
    return Result::success();
}

Result Engine::recover() {
    if (!initialized_) return Result::failure(Error::NotInitialized, "Load character data before recovery.");
    if (pending_native_save_)
        return Result::failure(Error::SavePending, "An active native save must be confirmed instead of recovered from current memory.");
    auto path = pending_path(storage_file_);
    if (!file_exists(path)) { recovery_required_ = false; return Result::success(); }
    recovery_required_ = true;
    Journal journal; auto result = load_journal(path, journal, mode_); if (!result) return result;
    GameSnapshot game; Context context;
    result = adapter_.read(game, context); if (!result) return result;
    if (game.character_id != state_.character_id || journal.before.character_id != state_.character_id)
        return Result::failure(Error::WrongCharacter, "Transaction belongs to another character.");
    if (state_.revision != journal.before.revision && state_.revision != journal.after.revision)
        return Result::failure(Error::RecoveryRequired, "Transaction generation is inconsistent with the saved file.");
    // When only persistent preset data changed, before==after; durable intent is
    // sufficient to finish that update without touching the native game.
    // Gear journals own equipment only. Ordinary native progression after a
    // swap does not authorize restoring or refunding its old stats/souls.
    const auto against_after = without_foreign_souls(game, journal.game_after, journal.game_before, journal.game_after, mode_);
    const auto against_before = without_foreign_souls(game, journal.game_before, journal.game_before, journal.game_after, mode_);
    if (same_reloaded_transaction_domain(against_after, journal.game_after, journal.after, mode_)) {
        result = save_state_file(storage_file_, journal.after, mode_); if (!result) return result;
        state_ = journal.after;
    } else if (same_reloaded_transaction_domain(against_before, journal.game_before, journal.before, mode_)) {
        // After a restart the native autosave can still contain the preimage
        // even though the separate preset file already committed the after-
        // image. Restore only our own profile; never refund or modify the game.
        result = save_state_file(storage_file_, journal.before, mode_); if (!result) return result;
        state_ = journal.before;
    } else {
        return Result::failure(Error::RecoveryRequired, "Current game state matches neither side of the transaction. No changes made.");
    }
    result = remove_file(path); if (!result) return result;
    recovery_required_ = false; return Result::success();
}

Result Engine::restore_shared_level_after_load() {
    if (mode_ != SwapMode::SharedLevels)
        return Result::failure(Error::InvalidState, "Only shared-level profiles have a separate pricing level.");
    if (!initialized_) return Result::failure(Error::NotInitialized, "Load character data first.");
    if (pending_native_save_) return Result::failure(Error::SavePending, "Wait for the pending native save.");
    if (recovery_required_ || file_exists(pending_path(storage_file_)))
        return Result::failure(Error::RecoveryRequired, "Resolve the pending transaction before restoring shared SL.");
    GameSnapshot before; Context context;
    auto result = adapter_.read(before, context); if (!result) return result;
    if (before.character_id != state_.character_id)
        return Result::failure(Error::WrongCharacter, "The active character changed.");
    const auto& active = state_.presets[state_.active_index];
    if (!active.configured || before.stats != effective_stats(state_, state_.active_index) ||
        before.equipment != active.equipment)
        return Result::failure(Error::ExternalProgression, "Reloaded attributes or equipment differ from the active shared build.");
    if (before.soul_level == shared_level(state_)) return Result::success();
    std::uint32_t derived = 0;
    if (!rebuilt_shared_level(state_, derived) || before.soul_level != derived)
        return Result::failure(Error::ExternalProgression, "Native level is not the active build's exact derived reload level.");
    if (!context.alive || !context.can_switch)
        return Result::failure(Error::UnsafeSwitch, "Close native menus and wait for gameplay before restoring shared SL.");
    auto after = before; after.soul_level = shared_level(state_);
    // Same ledger, same actor stats/souls/gear. Only runtime pricing SL changes;
    // transact owns rollback, exact readback and the correlated save receipt.
    return transact(state_, before, after);
}

Result Engine::plan_offline_changes(State& next, GameSnapshot& game, Context& context,
                                    OfflineChanges& changes) const {
    changes = {};
    if (mode_ != SwapMode::SharedLevels)
        return Result::failure(Error::InvalidState, "Only shared-level profiles take over play without the mod.");
    if (!initialized_) return Result::failure(Error::NotInitialized, "Load character data first.");
    if (pending_native_save_) return Result::failure(Error::SavePending, "Wait for the pending native save.");
    if (recovery_required_ || file_exists(pending_path(storage_file_)))
        return Result::failure(Error::RecoveryRequired, "Resolve the pending transaction first.");
    auto result = adapter_.read(game, context); if (!result) return result;
    if (game.character_id != state_.character_id) return Result::failure(Error::WrongCharacter, "The active character changed.");
    if (!context.alive) return Result::failure(Error::UnsafeSwitch, "The character must be alive.");
    const auto active = state_.active_index;
    if (!state_.presets[active].configured || !state_.spells_initialized || !secondary_baselines_current(state_))
        return Result::failure(Error::InvalidState, "The active page is not a current shared build.");
    const auto expected = effective_stats(state_, active);
    const auto base = preset_base_stats(state_, active);
    const bool gear_changed = game.equipment != state_.presets[active].equipment || game.spells != state_.presets[active].spells;
    std::uint32_t raised = 0;
    for (std::size_t stat = 0; stat < StatCount; ++stat) {
        if (game.stats[stat] < 1 || game.stats[stat] > StatCap)
            return Result::failure(Error::StatLimit, "Native stats are outside 1..99.");
        if (game.stats[stat] < expected[stat])
            return Result::failure(Error::ExternalProgression, "An attribute is lower than in the active build: a respec, another build or an older save.");
        raised += static_cast<std::uint32_t>(game.stats[stat] - expected[stat]);
    }
    // With the shared level intact, different gear is the ordinary capture's job.
    if (!raised && (!gear_changed || game.soul_level == shared_level(state_)))
        return Result::failure(Error::InvalidState, "There is nothing from play without the mod to take over.");
    // A never-levelled character under a used profile is a recreated one with the
    // same slot, class and name. It must not inherit the old shared levels.
    if (raised && game.stats == state_.class_base)
        return Result::failure(Error::ExternalProgression, "The character has its untouched starting attributes: a recreated character or another save.");
    const auto derived = native_stat_level({state_.class_base, state_.class_level}, game.stats);
    if (derived > 838 || game.soul_level != static_cast<std::uint32_t>(derived))
        return Result::failure(Error::ExternalProgression, "Native level is not exactly derived from the attributes; reload the character first.");
    for (std::size_t page = 0; page < PresetCount; ++page)
        if (page != active && game.stats == effective_stats(state_, page) &&
            (raised || (game.equipment == state_.presets[page].equipment && game.spells == state_.presets[page].spells)))
            return Result::failure(Error::ExternalProgression, "The character matches another saved build; this may be an older save.");
    result = validate_equipment(game.equipment); if (!result) return result;
    result = validate_spells(game.spells); if (!result) return result;
    next = state_;
    auto& preset = next.presets[active];
    for (std::size_t stat = 0; stat < StatCount; ++stat) preset.allocated[stat] = game.stats[stat] - base[stat];
    preset.equipment = game.equipment; preset.spells = game.spells;
    const auto level = std::max(shared_level(state_), static_cast<std::uint32_t>(derived));
    next.purchased_points = level - state_.class_level;
    result = validate_for_mode(next, mode_); if (!result) return result;
    changes = {state_.revision, active, raised, level - shared_level(state_), gear_changed, game};
    return Result::success();
}

Result Engine::quote_offline_changes(OfflineChanges& changes) const {
    State next; GameSnapshot game; Context context;
    return plan_offline_changes(next, game, context, changes);
}

Result Engine::adopt_offline_changes(const OfflineChanges& confirmed) {
    State next; GameSnapshot before; Context context; OfflineChanges current;
    auto result = plan_offline_changes(next, before, context, current); if (!result) return result;
    if (confirmed.revision != current.revision || confirmed.preset != current.preset || confirmed.observed != before)
        return Result::failure(Error::StaleQuote, "The character changed after the confirmation.");
    if (!context.can_switch)
        return Result::failure(Error::UnsafeSwitch, "Close native menus before taking over play without the mod.");
    auto after = before; after.soul_level = shared_level(next);
    return transact(std::move(next), before, after);
}

Result Engine::read_checked(GameSnapshot& game, Context& context) const {
    if (!initialized_) return Result::failure(Error::NotInitialized, "Initialize or load character data first.");
    if (pending_native_save_)
        return Result::failure(Error::SavePending, "Wait for the pending native save before another build mutation.");
    if (recovery_required_ || file_exists(pending_path(storage_file_)))
        return Result::failure(Error::RecoveryRequired, "Resolve the pending transaction before further changes.");
    auto result = adapter_.read(game, context); if (!result) return result;
    if (game.character_id != state_.character_id)
        return Result::failure(Error::WrongCharacter, "The active character changed.");
    if (mode_ != SwapMode::EquipmentOnly &&
        (game.soul_level != shared_level(state_) || game.stats != effective_stats(state_, state_.active_index)))
        return Result::failure(Error::ExternalProgression, "Native progression differs; saved values will not overwrite it.");
    return Result::success();
}

Result Engine::transact(State next, const GameSnapshot& before, const GameSnapshot& after,
                        bool native_already_applied) {
    if (mode_ == SwapMode::EquipmentOnly && (!same_progression(before, after) || native_already_applied))
        return Result::failure(Error::InvalidState, "Equipment-only transactions cannot change native progression.");
    if (state_.revision == std::numeric_limits<std::uint64_t>::max())
        return Result::failure(Error::InvalidState, "Transaction generation overflow.");
    next.revision = state_.revision + 1;
    auto result = validate(next); if (!result) return result;
    State disk_state;
    result = read_state_file(storage_file_, disk_state, mode_); if (!result) return result;
    if (disk_state.revision != state_.revision || disk_state.character_id != state_.character_id)
        return Result::failure(Error::InvalidState, "Saved data changed in another session. Reload it first.");
    Journal journal{state_, next, before, after}; auto path = pending_path(storage_file_);
    result = save_journal(path, journal, mode_); if (!result) return result;
    recovery_required_ = true;
    // A completed ordinary native purchase must never be replayed or refunded.
    // Its original caller already performed the mutation before this import.
    if (!native_already_applied) result = adapter_.apply(before, after, next.revision);
    if (result) {
        GameSnapshot observed; Context context;
        result = adapter_.read(observed, context);
        if (result && observed != after)
            result = Result::failure(Error::AdapterFailure, "Game transaction did not produce the requested snapshot.");
    }
    if (result) result = save_state_file(storage_file_, next, mode_);
    if (!result) {
        if (native_already_applied)
            return Result::failure(Error::RecoveryRequired, "Native progression was preserved, but its profile import failed; journal retained.");
        auto rolled_back = adapter_.rollback(before, after, next.revision);
        if (!rolled_back)
            return Result::failure(Error::RecoveryRequired, "Transaction failed and rollback was incomplete; journal retained.");
        GameSnapshot restored; Context context;
        auto verified = adapter_.read(restored, context);
        if (!verified || restored != before)
            return Result::failure(Error::RecoveryRequired, "Rollback snapshot could not be verified; journal retained.");
        // An I/O error can occur after the atomic rename (for example while
        // flushing directory metadata). Restore the old durable state as well.
        auto restored_file = save_state_file(storage_file_, state_, mode_);
        if (!restored_file)
            return Result::failure(Error::RecoveryRequired, "Native state was rolled back, but saved data could not be restored; journal retained.");
        auto removed = remove_file(path);
        if (!removed) return Result::failure(Error::RecoveryRequired, removed.detail);
        recovery_required_ = false; return result;
    }
    state_ = std::move(next);
    if (adapter_.requires_save_confirmation() && before != after) {
        pending_native_save_ = true;
        recovery_required_ = false;
        result = adapter_.begin_native_save(state_.revision, after);
        if (!result)
            return Result::failure(Error::SavePending, "Profile and native mutation are committed; native save request failed and its journal remains pending.");
        return {Error::None, "Committed profile; waiting for correlated native save confirmation."};
    }
    auto removed = remove_file(path);
    if (!removed) return Result::failure(Error::RecoveryRequired, "Committed successfully, but journal cleanup needs recovery.");
    recovery_required_ = false; return Result::success();
}

Result Engine::confirm_native_save(std::uint64_t transaction_id,
                                   const GameSnapshot& confirmed_saved_snapshot) {
    if (!initialized_) return Result::failure(Error::NotInitialized, "Load character data first.");
    if (!pending_native_save_)
        return Result::failure(Error::InvalidState, "No native save acknowledgement is pending.");
    Journal journal;
    auto result = load_journal(pending_path(storage_file_), journal, mode_); if (!result) return result;
    if (transaction_id != state_.revision || transaction_id != journal.after.revision
        || journal.after.character_id != state_.character_id)
        return Result::failure(Error::InvalidState, "Native save receipt belongs to another transaction.");
    // A switch may be serialized after DS2 itself rebuilt SL from the new
    // attributes (it does so on every load anyway). Recovery already accepts
    // exactly that derived level; a purchase keeps the exact price and level.
    const auto comparable = without_foreign_souls(confirmed_saved_snapshot, journal.game_after,
        journal.game_before, journal.game_after, mode_);
    const bool purchase = journal.game_before.souls != journal.game_after.souls;
    if (!same_transaction_domain(comparable, journal.game_after, mode_) &&
        (purchase || !same_reloaded_transaction_domain(comparable, journal.game_after, journal.after, mode_)))
        return Result::failure(Error::AdapterFailure, "Native save receipt does not confirm the expected after-image.");
    State disk_state;
    result = read_state_file(storage_file_, disk_state, mode_); if (!result) return result;
    if (disk_state.revision != journal.after.revision || disk_state.character_id != state_.character_id)
        return Result::failure(Error::RecoveryRequired, "Saved profile changed before native save confirmation.");
    result = remove_file(pending_path(storage_file_)); if (!result) return result;
    pending_native_save_ = false;
    recovery_required_ = false;
    return Result::success();
}

Result Engine::retry_native_save_request() {
    if (!initialized_) return Result::failure(Error::NotInitialized, "Load character data first.");
    if (!pending_native_save_)
        return Result::failure(Error::InvalidState, "No native save request is pending.");
    Journal journal;
    auto result = load_journal(pending_path(storage_file_), journal, mode_); if (!result) return result;
    if (journal.after.revision != state_.revision || journal.after.character_id != state_.character_id)
        return Result::failure(Error::RecoveryRequired, "Pending save journal does not match the committed profile.");
    return adapter_.begin_native_save(state_.revision, journal.game_after);
}

Result Engine::save_preset(std::size_t index, const std::string& name, const Equipment& equipment) {
    if (index >= PresetCount) return Result::failure(Error::InvalidIndex, "Preset index is outside 0..4.");
    GameSnapshot game; Context context; auto result = read_checked(game, context); if (!result) return result;
    if (!context.alive || !context.at_bonfire) return Result::failure(Error::NotAtBonfire, "Edit equipment at a bonfire.");
    result = validate_equipment(equipment); if (!result) return result;
    for (std::size_t slot = 0; slot < EquipmentCount; ++slot)
        if (!equipment[slot].empty() && !adapter_.has_item(equipment[slot], slot))
            return Result::failure(Error::MissingItem, "An item is unavailable or incompatible with this slot.");
    State next = state_; auto& preset = next.presets[index];
    preset.name = name; preset.equipment = equipment; preset.configured = true;
    return transact(std::move(next), game, game);
}

Result available_equipment(const GameAdapter& adapter, const std::string& character_id,
                           const Equipment& saved, Equipment& available, std::size_t& missing) {
    available = {}; missing = 0;
    GameSnapshot game; Context context; auto result = adapter.read(game, context); if (!result) return result;
    if (game.character_id != character_id)
        return Result::failure(Error::WrongCharacter, "The active character changed.");
    for (std::size_t slot = 0; slot < EquipmentCount; ++slot) {
        if (saved[slot].empty()) continue;
        if (adapter.has_item(saved[slot], slot)) available[slot] = saved[slot];
        else ++missing;
    }
    return Result::success();
}

Result validate_preset_name(const std::string& name) {
    const auto invalid=[]{return Result::failure(Error::InvalidState,"A build name must be 1..96 bytes of UTF-8 text without control characters or edge spaces.");};
    if (name.empty() || name.size() > 96 || name.front() == ' ' || name.back() == ' ') return invalid();
    for (std::size_t i = 0; i < name.size();) {
        const auto lead = static_cast<unsigned char>(name[i]);
        std::size_t length = lead < 0x80 ? 1 : (lead & 0xe0) == 0xc0 ? 2 : (lead & 0xf0) == 0xe0 ? 3 : (lead & 0xf8) == 0xf0 ? 4 : 0;
        if (!length || i + length > name.size()) return invalid();
        std::uint32_t code = length == 1 ? lead : lead & (0x7f >> length);
        for (std::size_t k = 1; k < length; ++k) {
            const auto next = static_cast<unsigned char>(name[i + k]);
            if ((next & 0xc0) != 0x80) return invalid();
            code = (code << 6) | (next & 0x3f);
        }
        // Reject overlong forms, surrogates, out-of-range and control code points.
        static constexpr std::uint32_t minimum[]{0, 0, 0x80, 0x800, 0x10000};
        if (code < minimum[length] || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)
            || code < 0x20 || (code >= 0x7f && code < 0xa0) || code == 0x2028 || code == 0x2029)
            return invalid();
        i += length;
    }
    return Result::success();
}

bool default_preset_name(const std::string& name, std::size_t index) {
    const auto number = std::to_string(index + 1);
    return name == "Build " + number || name == "\xD0\x9D\xD0\xB0\xD0\xB1\xD0\xBE\xD1\x80 " + number;
}

Result Engine::rename_preset(std::size_t index, const std::string& name) {
    if (index >= PresetCount) return Result::failure(Error::InvalidIndex, "Preset index is outside 0..4.");
    auto result = validate_preset_name(name); if (!result) return result;
    GameSnapshot game; Context context; result = read_checked(game, context); if (!result) return result;
    if (!context.alive) return Result::failure(Error::UnsafeSwitch, "Rename builds only while the character is loaded.");
    if (state_.presets[index].name == name) return Result::success();
    State next = state_; next.presets[index].name = name;
    // Profile-only: the native actor, gear, spells and save stay unchanged.
    return transact(std::move(next), game, game);
}

Result Engine::clear_preset(std::size_t index) {
    if (index >= PresetCount) return Result::failure(Error::InvalidIndex, "Preset index is outside 0..4.");
    GameSnapshot game; Context context; auto result = read_checked(game, context); if (!result) return result;
    if (!context.alive) return Result::failure(Error::UnsafeSwitch, "Clear builds only while the character is loaded.");
    if (index == state_.active_index)
        return Result::failure(Error::InvalidState, "Switch to another build before clearing this one.");
    const auto& current = state_.presets[index];
    if (current.equipment == Equipment{} && current.spells == SpellLoadout{}) return Result::success();
    State next = state_; auto& preset = next.presets[index];
    preset.equipment = {}; preset.spells = {};  // gear and spells only; the stat allocation stays
    // Profile-only: the actor wears another page, so nothing native changes.
    return transact(std::move(next), game, game);
}

Result Engine::buy_level() {
    return buy_level_impl(nullptr);
}
Result Engine::quote_level(LevelQuote& quote) const {
    quote = {};
    if (mode_ == SwapMode::EquipmentOnly)
        return Result::failure(Error::InvalidState, "Level purchases are disabled in equipment-only mode.");
    GameSnapshot game; Context context; auto result = read_checked(game, context); if (!result) return result;
    if (!context.alive || !context.at_bonfire)
        return Result::failure(Error::NotAtBonfire, "Buy shared levels at a bonfire.");
    if (mode_ == SwapMode::SharedLevels && shared_level(state_) >= 838)
        return Result::failure(Error::StatLimit, "Native soul level cap reached.");
    if (state_.purchased_points >= static_cast<std::uint32_t>(capacity(state_)))
        return Result::failure(Error::StatLimit, "Every stat point has already been purchased.");
    std::uint64_t cost = 0; result = adapter_.level_cost(shared_level(state_), cost);
    if (!result || !cost) return Result::failure(Error::CostUnavailable, "Exact native level price is unavailable.");
    quote = {state_.character_id, state_.revision, shared_level(state_), cost};
    return Result::success();
}
Result Engine::buy_level(const LevelQuote& quote) {
    return buy_level_impl(&quote);
}
Result Engine::buy_level_impl(const LevelQuote* quote) {
    if (mode_ == SwapMode::EquipmentOnly)
        return Result::failure(Error::InvalidState, "Level purchases are disabled in equipment-only mode.");
    GameSnapshot before; Context context; auto result = read_checked(before, context); if (!result) return result;
    if (!context.alive || !context.at_bonfire) return Result::failure(Error::NotAtBonfire, "Buy shared levels at a bonfire.");
    if (quote && (quote->character_id != state_.character_id || quote->revision != state_.revision ||
        quote->soul_level != shared_level(state_) || !quote->cost))
        return Result::failure(Error::StaleQuote, "The displayed purchase belongs to an older character state.");
    if (mode_ == SwapMode::SharedLevels) {
        if (shared_level(state_) >= 838) return Result::failure(Error::StatLimit, "Native soul level cap reached.");
    }
    if (state_.purchased_points >= static_cast<std::uint32_t>(capacity(state_)))
        return Result::failure(Error::StatLimit, "Every stat point has already been purchased.");
    std::uint64_t cost = 0;
    result = adapter_.level_cost(shared_level(state_), cost);
    if (!result || cost == 0) return Result::failure(Error::CostUnavailable, "Exact native level price is unavailable.");
    if (quote && quote->cost != cost)
        return Result::failure(Error::StaleQuote, "Native level price changed; request a fresh quote.");
    if (before.souls < cost) return Result::failure(Error::InsufficientSouls, "Not enough souls for one native level.");
    State next = state_; ++next.purchased_points;
    GameSnapshot after = before; after.souls -= cost; after.soul_level = shared_level(next);
    return transact(std::move(next), before, after);
}

Result Engine::replace_allocation(std::size_t index, const Stats& allocation) {
    if (mode_ == SwapMode::EquipmentOnly)
        return Result::failure(Error::InvalidState, "Stat allocations are disabled in equipment-only mode.");
    if (index >= PresetCount) return Result::failure(Error::InvalidIndex, "Preset index is outside 0..4.");
    GameSnapshot before; Context context; auto result = read_checked(before, context); if (!result) return result;
    if (!context.alive || !context.at_herald) return Result::failure(Error::NotAtHerald, "Allocate or redistribute points at the Herald.");
    if (mode_ == SwapMode::SharedLevels && index != state_.active_index)
        return Result::failure(Error::InactivePreset, "Switch to this build before allocating its points at the Herald.");
    State next = state_; next.presets[index].allocated = allocation;
    result = validate(next); if (!result) return result;
    GameSnapshot after = before;
    if (index == next.active_index) after.stats = effective_stats(next, index);
    return transact(std::move(next), before, after);
}

Result quote_shared_allocation(const GameAdapter& adapter,const State& state,std::size_t index,
        const Stats& allocation,AllocationQuote& quote) {
    quote={};auto result=validate_for_mode(state,SwapMode::SharedLevels);if(!result)return result;
    if(index>=PresetCount)return Result::failure(Error::InvalidIndex,"Preset index is outside0..4.");
    if(index!=state.active_index)
        return Result::failure(Error::InactivePreset,"Switch to this build before allocating or buying its points.");
    std::uint32_t spent=0;
    for(std::size_t stat=0;stat<StatCount;++stat) {
        if(allocation[stat]<0 || allocation[stat]>StatCap-preset_base_stats(state,index)[stat])
            return Result::failure(Error::StatLimit,"Target allocation exceeds native stat limits.");
        spent+=static_cast<std::uint32_t>(allocation[stat]);
    }
    const auto budget=state.purchased_points+state.presets[index].initial_points;
    const auto levels=spent>budget ? spent-budget : 0;
    if(shared_level(state)>838 || levels>838-shared_level(state))
        return Result::failure(Error::StatLimit,"Combined purchase exceeds native soul level838.");
    State next=state;next.purchased_points+=levels;next.presets[index].allocated=allocation;
    result=validate_for_mode(next,SwapMode::SharedLevels);if(!result)return result;
    std::uint64_t cost=0;
    for(std::uint32_t offset=0;offset<levels;++offset) {
        std::uint64_t price=0;result=adapter.level_cost(shared_level(state)+offset,price);
        if(!result || !price || price>std::numeric_limits<std::uint64_t>::max()-cost)
            return Result::failure(Error::CostUnavailable,"Exact native Herald purchase price is unavailable.");
        cost+=price;
    }
    quote={state.character_id,state.revision,index,allocation,levels,cost};return Result::success();
}

Result Engine::prepare_allocation_purchase(std::size_t index, const Stats& allocation,
        State& next, GameSnapshot& before, std::uint32_t& levels, std::uint64_t& cost) const {
    levels=0;cost=0;
    if(mode_!=SwapMode::SharedLevels)
        return Result::failure(Error::InvalidState,"Combined Herald purchases require the shared-level mode.");
    Context context;auto result=read_checked(before,context);if(!result)return result;
    if(!context.alive || !context.at_herald)
        return Result::failure(Error::NotAtHerald,"Buy and allocate active build levels at the Herald.");
    AllocationQuote quote;result=quote_shared_allocation(adapter_,state_,index,allocation,quote);if(!result)return result;
    levels=quote.new_levels;cost=quote.cost;
    next=state_;next.purchased_points+=levels;next.presets[index].allocated=allocation;
    return Result::success();
}

Result Engine::quote_allocation(std::size_t index,const Stats& allocation,AllocationQuote& quote) const {
    quote={};State next;GameSnapshot before;std::uint32_t levels=0;std::uint64_t cost=0;
    auto result=prepare_allocation_purchase(index,allocation,next,before,levels,cost);if(!result)return result;
    quote={state_.character_id,state_.revision,index,allocation,levels,cost};
    return Result::success();
}

Result Engine::allocate_and_buy(const AllocationQuote& quote) {
    if(quote.character_id!=state_.character_id || quote.revision!=state_.revision)
        return Result::failure(Error::StaleQuote,"Herald confirmation belongs to an older character state.");
    State next;GameSnapshot before;std::uint32_t levels=0;std::uint64_t cost=0;
    auto result=prepare_allocation_purchase(quote.preset,quote.allocation,next,before,levels,cost);if(!result)return result;
    if(quote.new_levels!=levels || quote.cost!=cost)
        return Result::failure(Error::StaleQuote,"Herald level count or native price changed; refresh the quote.");
    if(before.souls<cost)return Result::failure(Error::InsufficientSouls,"Not enough souls for the newly purchased levels.");
    GameSnapshot after=before;after.stats=effective_stats(next,quote.preset);
    after.soul_level=shared_level(next);after.souls-=cost;
    return transact(std::move(next),before,after);
}

Result Engine::upgrade_secondary_baselines() {
    if(mode_!=SwapMode::SharedLevels)return Result::failure(Error::InvalidState,"Only shared profiles support unit secondary baselines.");
    if(secondary_baselines_current(state_))return Result::success();
    GameSnapshot before;Context context;auto result=read_checked(before,context);if(!result)return result;
    if(!context.alive || !context.can_switch)return Result::failure(Error::UnsafeSwitch,"Upgrade build baselines only in safe gameplay.");
    State next=state_;next.secondary_unit_base=true;
    for(std::size_t page=1;page<PresetCount;++page) {
        next.presets[page].initial_points=secondary_initial_points(next);
        if(unspent_points(next,page)<0)
            return Result::failure(Error::UnspentPoints,"Return allocated points on the over-budget secondary build before updating its starting credit.");
    }
    GameSnapshot after=before;after.stats=effective_stats(next,next.active_index);
    // Preserve every manually allocated point, shared purchase and item. The
    // old class bonuses are removed only on legacy non-unit pages. All nine
    // existing unit stats are excluded from the original class-stat credit.
    return transact(std::move(next),before,after);
}

Result Engine::activate(std::size_t index) {
    if (index >= PresetCount) return Result::failure(Error::InvalidIndex, "Preset index is outside 0..4.");
    GameSnapshot before; Context context; auto result = read_checked(before, context); if (!result) return result;
    if (!context.alive || !context.can_switch) return Result::failure(Error::UnsafeSwitch, "Cannot switch builds in the current character state.");
    if (!state_.presets[index].configured && mode_ != SwapMode::SharedLevels)
        return Result::failure(Error::PresetNotConfigured, "Save the equipment page at a bonfire first.");
    if (mode_ == SwapMode::FullBuild && unspent_points(state_, index) != 0)
        return Result::failure(Error::UnspentPoints, "Spend all points in this build before activation.");
    const auto& equipment = state_.presets[index].equipment;
    for (std::size_t slot = 0; slot < EquipmentCount; ++slot)
        if (!equipment[slot].empty() && !adapter_.has_item(equipment[slot], slot))
            return Result::failure(Error::MissingItem, "A saved inventory instance is no longer available.");
    State next = state_; next.active_index = static_cast<std::uint32_t>(index);
    if (mode_ == SwapMode::SharedLevels) {
        result = validate_spells(before.spells); if (!result) return result;
        next.presets[state_.active_index].spells = before.spells;
        next.spells_initialized = true;
        for (const auto& spell : next.presets[index].spells)
            if (!spell.empty() && !adapter_.has_spell(spell))
                return Result::failure(Error::MissingItem, "A saved spell scroll is no longer available.");
    }
    // An untouched shared page is a valid empty loadout. Selecting it keeps
    // its own equipment (including empty slots), never copies the worn gear,
    // and records the first selection in the same durable activation.
    if (mode_ == SwapMode::SharedLevels) next.presets[index].configured = true;
    GameSnapshot after = before; after.equipment = equipment;
    if (mode_ == SwapMode::SharedLevels) after.spells = next.presets[index].spells;
    if (mode_ != SwapMode::EquipmentOnly) after.stats = effective_stats(next, index);
    return transact(std::move(next), before, after);
}

Result Engine::capture_active_spells() {
    if (mode_ != SwapMode::SharedLevels)
        return Result::failure(Error::InvalidState, "Spell pages require shared-level mode.");
    GameSnapshot game; Context context;
    auto result = read_checked(game, context); if (!result) return result;
    if (!context.alive || !context.can_switch)
        return Result::failure(Error::UnsafeSwitch, "Close native menus before capturing spells.");
    result = validate_spells(game.spells); if (!result) return result;
    for (const auto& spell : game.spells)
        if (!spell.empty() && !adapter_.has_spell(spell))
            return Result::failure(Error::MissingItem, "Attuned scroll identity is unavailable.");
    if (state_.spells_initialized && state_.presets[state_.active_index].spells == game.spells)
        return Result::success();
    State next = state_; next.spells_initialized = true;
    next.presets[next.active_index].spells = game.spells;
    return transact(std::move(next), game, game);
}

Result Engine::capture_active_equipment() {
    if (mode_ != SwapMode::SharedLevels)
        return Result::failure(Error::InvalidState, "Native gear capture requires shared-level mode.");
    GameSnapshot game; Context context;
    auto result=read_checked(game,context);if(!result)return result;
    if(!context.alive || !context.can_switch)
        return Result::failure(Error::UnsafeSwitch,"Close native menus before capturing equipment.");
    result=validate_equipment(game.equipment);if(!result)return result;
    for(std::size_t slot=0;slot<EquipmentCount;++slot)
        if(!game.equipment[slot].empty() && !adapter_.has_item(game.equipment[slot],slot))
            return Result::failure(Error::MissingItem,"Native worn item is unavailable.");
    if(state_.presets[state_.active_index].equipment==game.equipment)return Result::success();
    State next=state_;auto& preset=next.presets[next.active_index];
    preset.equipment=game.equipment;preset.configured=true;
    return transact(std::move(next),game,game);
}

Result Engine::reconcile_native_progression() {
    return reconcile_native_progression_impl(nullptr);
}

Result Engine::reconcile_native_progression(const GameSnapshot& before_native_purchase) {
    return reconcile_native_progression_impl(&before_native_purchase);
}

Result Engine::reconcile_native_progression_impl(const GameSnapshot* before_native_purchase) {
    if (mode_ == SwapMode::SharedLevels)
        return Result::failure(Error::InvalidState, "Shared levels are purchased only from the bonfire build menu.");
    if (mode_ == SwapMode::EquipmentOnly)
        return Result::failure(Error::InvalidState, "Equipment-only profiles do not import stat progression.");
    if (!initialized_) return Result::failure(Error::NotInitialized, "Load character data first.");
    if (pending_native_save_)
        return Result::failure(Error::SavePending, "Confirm the pending native save before importing other progression.");
    if (recovery_required_ || file_exists(pending_path(storage_file_)))
        return Result::failure(Error::RecoveryRequired, "Resolve the pending transaction first.");
    GameSnapshot game; Context context; auto result = adapter_.read(game, context); if (!result) return result;
    if (game.character_id != state_.character_id) return Result::failure(Error::WrongCharacter, "The active character changed.");
    if (game.soul_level <= shared_level(state_))
        return Result::failure(Error::ExternalProgression, "Only a higher completed native soul level can be imported.");
    for (auto value : game.stats)
        if (value < 1 || value > StatCap)
            return Result::failure(Error::StatLimit, "Native stats are outside 1..99.");
    State next = state_;
    next.purchased_points = game.soul_level - state_.class_level;
    auto& active = next.presets[next.active_index];
    const auto expected_stats = effective_stats(state_, state_.active_index);
    std::uint32_t native_stat_increase = 0;
    for (std::size_t stat = 0; stat < StatCount; ++stat) {
        if (game.stats[stat] < expected_stats[stat])
            return Result::failure(Error::ExternalProgression, "Native change includes a respec; automatic import refused.");
        native_stat_increase += static_cast<std::uint32_t>(game.stats[stat] - expected_stats[stat]);
        active.allocated[stat] = game.stats[stat] - preset_base_stats(state_,state_.active_index)[stat];
    }
    // Shared levels already bought at the bonfire may still be unallocated.
    // A vanilla level-up spends only its newly acquired points; preserve the
    // existing unspent balance rather than requiring a complete allocation.
    if (native_stat_increase != game.soul_level - shared_level(state_))
        return Result::failure(Error::ExternalProgression, "Native stat increase does not match the additional soul levels.");
    result = validate(next); if (!result) return result;
    if (!before_native_purchase) {
        if (adapter_.requires_save_confirmation())
            return Result::failure(Error::ExternalProgression, "Native purchase preimage is required for durable progression import.");
        return transact(std::move(next), game, game, true);
    }
    const auto& before = *before_native_purchase;
    if (before.character_id != state_.character_id || before.soul_level != shared_level(state_)
        || before.stats != expected_stats || before.equipment != game.equipment)
        return Result::failure(Error::ExternalProgression, "Native purchase preimage does not match the tracked character state.");
    std::uint64_t total_cost = 0;
    for (std::uint32_t level = before.soul_level; level < game.soul_level; ++level) {
        std::uint64_t cost = 0;
        result = adapter_.level_cost(level, cost);
        if (!result || !cost || cost > before.souls || total_cost > before.souls - cost)
            return Result::failure(Error::CostUnavailable, "Native purchase price cannot be verified against its captured preimage.");
        total_cost += cost;
    }
    if (game.souls != before.souls - total_cost)
        return Result::failure(Error::ExternalProgression, "Native soul debit does not match the exact native level price.");
    return transact(std::move(next), before, game, true);
}

} // namespace ds2build
