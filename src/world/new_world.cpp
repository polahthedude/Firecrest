#include "falcon/assets/data_packs.hpp"
#include "falcon/world/new_world.hpp"
#include "falcon/world/flat_settings.hpp"
#include "falcon/worldgen/json_tree.hpp"

#include "falcon/util/text_util.hpp"
#include "falcon/world/level_summary.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <limits>

namespace falcon {
namespace {

namespace fs = std::filesystem;

// FileUtil.findAvailableName's own limit on a file name.
constexpr std::size_t kMaxNameLength = 255;

bool isIllegalFileChar(char32_t c) {
    // SharedConstants.ILLEGAL_FILE_CHARACTERS, plus the other control characters (Windows refuses
    // them in a file name; the game would fall back to the name "World" for such a world).
    switch (c) {
        case U'/': case U'\\': case U'`': case U'?': case U'*': case U'<': case U'>': case U'|': case U'"': case U':':
            return true;
        default:
            return c < 0x20;
    }
}

// Names Windows reserves for devices (the game's "not portable" check): COM, CON, PRN, AUX, NUL,
// CLOCK$, COM1-9 and LPT1-9, in any case.
bool isReservedName(const std::string& name) {
    std::string upper = name;
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (upper == "COM" || upper == "CLOCK$" || upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") {
        return true;
    }
    return upper.size() == 4 && (upper.rfind("COM", 0) == 0 || upper.rfind("LPT", 0) == 0) && upper[3] >= '1' && upper[3] <= '9';
}

// FileUtil.findAvailableName(saves, name, ""). Nullopt where the game would throw (and fall back to
// the name "World").
std::optional<std::string> findAvailableName(const fs::path& savesDir, const std::string& name) {
    std::u32string safe;
    for (const char32_t c : decodeUtf8(name)) {
        safe.push_back(isIllegalFileChar(c) || c == U'.' ? U'_' : c);  // "." too: no extension tricks
    }
    std::string base = encodeUtf8(safe);
    if (isReservedName(base)) base = "_" + base + "_";

    // "World (3)" carries on counting from 3.
    int count = 0;
    if (!base.empty() && base.back() == ')') {
        const std::size_t open = base.rfind('(');
        if (open != std::string::npos && open >= 1 && base[open - 1] == ' ') {
            const std::string digits = base.substr(open + 1, base.size() - open - 2);
            if (!std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                // not a counter: part of the name
            } else if (digits.empty() || digits.size() > 9) {
                return std::nullopt;  // Integer.parseInt fails
            } else {
                count = std::stoi(digits);
                base.resize(open - 1);
            }
        }
    }
    std::u32string units = [&] {
        std::u32string u;
        for (const char32_t c : decodeUtf8(base)) u.push_back(c);
        return u;
    }();
    if (units.size() > kMaxNameLength) base = encodeUtf8(units.substr(0, kMaxNameLength));

    std::error_code ec;
    for (int tries = 0; tries < 100000; ++tries, ++count) {
        const std::string candidate = count == 0 ? base : base + " (" + std::to_string(count) + ")";
        if (!fs::exists(fs::symlink_status(savesDir / pathFromUtf8(candidate), ec))) return candidate;
    }
    return std::nullopt;
}

bool writeFile(const fs::path& file, const std::vector<unsigned char>& bytes) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    return static_cast<bool>(out);
}

const char* difficultyName(NewWorldDifficulty d) {
    switch (d) {
        case NewWorldDifficulty::Peaceful: return "peaceful";
        case NewWorldDifficulty::Easy: return "easy";
        case NewWorldDifficulty::Normal: return "normal";
        case NewWorldDifficulty::Hard: return "hard";
    }
    return "normal";
}

const char* typeName(NewWorldType t) {
    switch (t) {
        case NewWorldType::Default: return "minecraft:normal";
        case NewWorldType::Superflat: return "minecraft:flat";
        case NewWorldType::LargeBiomes: return "minecraft:large_biomes";
        case NewWorldType::Amplified: return "minecraft:amplified";
        case NewWorldType::SingleBiome: return "minecraft:single_biome_surface";
    }
    return "minecraft:normal";
}

const char* const kOwnTypes[] = {"minecraft:normal", "minecraft:flat", "minecraft:large_biomes", "minecraft:amplified", "minecraft:single_biome_surface"};

std::string fullId(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }

// The Overworld's generator of a packs' file: a world preset's, or a dimension's own.
std::optional<worldgen::JsonValue> overworldGeneratorOf(const datapacks::Set& packs, const std::string& ns, const std::string& file, bool preset) {
    const auto text = packs.read(ns, file);
    worldgen::JsonValue js;
    std::string error;
    if (!text || !worldgen::parseJson(*text, js, error)) return std::nullopt;
    const worldgen::JsonValue* at = &js;
    if (preset) {
        for (const char* key : {"dimensions", "minecraft:overworld"}) {
            if (at != nullptr) at = at->find(key);
        }
    }
    at = at ? at->find("generator") : nullptr;
    return at ? std::optional<worldgen::JsonValue>(*at) : std::nullopt;
}

// The layers of a generator that is a flat one.
std::optional<std::string> flatLayersOf(const worldgen::JsonValue& generator) {
    const worldgen::JsonValue* type = generator.find("type");
    const worldgen::JsonValue* rules = generator.find("settings");
    const worldgen::JsonValue* layers = rules ? rules->find("layers") : nullptr;
    if (!type || type->text != "minecraft:flat" || !layers) return std::nullopt;
    FlatSettings flat;
    flat.layers.clear();
    for (const worldgen::JsonValue& layer : layers->items) {
        const worldgen::JsonValue* block = layer.find("block");
        const worldgen::JsonValue* height = layer.find("height");
        int high = 1;
        if (height != nullptr) (void)height->toInt(high);
        if (block != nullptr) flat.layers.push_back({fullId(block->text), high});
    }
    if (const worldgen::JsonValue* biome = rules->find("biome")) flat.biome = fullId(biome->text);
    return flat.text();
}

// A file copied a piece at a time (fs::copy_file fails on the 3DS and leaves an empty file: it asks the card for permissions it does not have).
bool copyOneFile(const fs::path& from, const fs::path& to) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) return false;
    std::vector<char> piece(16 * 1024);
    while (in) {
        in.read(piece.data(), static_cast<std::streamsize>(piece.size()));
        out.write(piece.data(), in.gcount());
    }
    out.flush();
    return in.eof() && static_cast<bool>(out);
}

}  // namespace

std::vector<std::string> worldTypeIds(const std::vector<fs::path>& packs) {
    std::vector<std::string> ids(std::begin(kOwnTypes), std::end(kOwnTypes));
    if (packs.empty()) return ids;
    for (const auto& [tag, texts] : datapacks::Set(packs).files("tags/worldgen/world_preset", ".json")) {
        if (tag != "minecraft:normal") continue;
        for (const std::string& text : texts) {
            worldgen::JsonValue js;
            std::string error;
            if (!worldgen::parseJson(text, js, error)) continue;
            const worldgen::JsonValue* values = js.find("values");
            if (values == nullptr) continue;
            for (const worldgen::JsonValue& value : values->items) {  // (ponytail: a "#tag" inside it is not followed)
                const std::string id = value.isString() ? value.text : std::string();
                if (!id.empty() && id[0] != '#' && std::find(ids.begin(), ids.end(), fullId(id)) == ids.end()) ids.push_back(fullId(id));
            }
        }
    }
    return ids;
}

int worldTypeIndex(const NewWorldSettings& settings, const std::vector<std::string>& ids) {
    if (settings.preset.empty()) return static_cast<int>(settings.type);
    const auto found = std::find(ids.begin(), ids.end(), settings.preset);
    return found == ids.end() ? 0 : static_cast<int>(found - ids.begin());
}

void chooseWorldType(NewWorldSettings& settings, const std::vector<std::string>& ids, int index) {
    const bool own = index >= 0 && index < static_cast<int>(std::size(kOwnTypes));
    settings.type = own ? static_cast<NewWorldType>(index) : NewWorldType::Default;
    settings.preset = own || index < 0 || index >= static_cast<int>(ids.size()) ? std::string() : ids[static_cast<std::size_t>(index)];
}

std::string worldTypeKey(const std::string& id) {
    std::string key = "generator." + fullId(id);
    std::replace(key.begin(), key.end(), ':', '.');
    std::replace(key.begin(), key.end(), '/', '.');
    return key;
}

std::string worldTypeFallback(const std::string& id) {
    std::string name = id.substr(id.find(':') + 1);
    bool start = true;
    for (char& c : name) {
        if (c == '_' || c == '/') c = ' ';
        else if (start) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        start = c == ' ';
    }
    return name;
}

NewWorldSettings withPackPreset(NewWorldSettings settings) {
    if (settings.dataPacks.empty()) return settings;
    const datapacks::Set packs(settings.dataPacks);
    const bool superflat = settings.preset.empty() && settings.type == NewWorldType::Superflat;
    // A pack's own Overworld (dimension/overworld.json) stands over whatever world type was chosen (WorldDimensions.bake).
    std::optional<worldgen::JsonValue> generator = overworldGeneratorOf(packs, "minecraft", "dimension/overworld.json", false);
    const bool forced = generator.has_value();
    if (!forced && ((superflat && settings.flat.empty()) || !settings.preset.empty())) {
        const std::string id = superflat ? "minecraft:flat" : settings.preset;
        generator = overworldGeneratorOf(packs, id.substr(0, id.find(':')), "worldgen/world_preset/" + id.substr(id.find(':') + 1) + ".json", true);
    }
    if (!generator) return settings;
    if (const auto flat = flatLayersOf(*generator)) {
        settings.type = NewWorldType::Superflat;
        settings.flat = *flat;
        settings.preset.clear();
    } else if (forced && superflat) {
        settings.type = NewWorldType::Default;
        settings.flat.clear();
    }
    return settings;
}

std::string findAvailableWorldFolder(const fs::path& savesDir, const std::string& worldName, const std::string& defaultName) {
    std::string base = javaTrim(worldName);
    if (base.empty()) base = defaultName;
    if (auto found = findAvailableName(savesDir, base)) return *found;
    if (auto fallback = findAvailableName(savesDir, "World")) return *fallback;
    return "World";
}

std::int64_t parseWorldSeed(const std::string& text, std::mt19937_64& rng) {
    const std::string trimmed = javaTrim(text);
    if (trimmed.empty()) return static_cast<std::int64_t>(rng());

    // Long.parseLong: an optional sign and decimal digits that fit in 64 bits.
    std::size_t i = 0;
    bool negative = false;
    if (trimmed[0] == '-' || trimmed[0] == '+') {
        negative = trimmed[0] == '-';
        i = 1;
    }
    bool valid = i < trimmed.size();
    std::uint64_t magnitude = 0;
    const std::uint64_t limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + (negative ? 1u : 0u);
    for (; valid && i < trimmed.size(); ++i) {
        const char c = trimmed[i];
        if (c < '0' || c > '9') {
            valid = false;
        } else if (magnitude > (limit - static_cast<std::uint64_t>(c - '0')) / 10) {
            valid = false;
        } else {
            magnitude = magnitude * 10 + static_cast<std::uint64_t>(c - '0');
        }
    }
    if (valid) return static_cast<std::int64_t>(negative ? 0 - magnitude : magnitude);
    return javaStringHash(trimmed);  // (long) String.hashCode()
}

namespace {
NbtTag currentVersionTag() {
    NbtTag version = NbtTag::compound();
    version.put("Id", NbtTag::ofInteger(NbtTag::Type::Int, kCurrentDataVersion))
        .put("Name", NbtTag::ofString(kCurrentVersionName))
        .put("Series", NbtTag::ofString(kCurrentSeries))
        .put("Snapshot", NbtTag::ofBool(false));
    return version;
}
}  // namespace

NbtTag buildLevelDat(const NewWorldSettings& settings, std::int64_t seed, std::int64_t nowMillis) {
    using Type = NbtTag::Type;
    NbtTag difficulty = NbtTag::compound();
    difficulty.put("difficulty", NbtTag::ofString(difficultyName(settings.effectiveDifficulty())))
        .put("hardcore", NbtTag::ofBool(settings.hardcore()))
        .put("locked", NbtTag::ofBool(false));

    NbtTag generation = NbtTag::compound();
    generation.put("seed", NbtTag::ofInteger(Type::Long, seed))
        .put("generate_features", NbtTag::ofBool(settings.generateStructures))
        .put("bonus_chest", NbtTag::ofBool(settings.effectiveBonusChest()));

    // This client's own note of what the player chose.
    NbtTag falconNote = NbtTag::compound();
    falconNote.put("world_type", NbtTag::ofString(settings.preset.empty() ? std::string(typeName(settings.type)) : settings.preset)).put("types", NbtTag::ofBool(true)).put("neighbours", NbtTag::ofBool(true));
    if (settings.type == NewWorldType::Superflat && !settings.flat.empty()) falconNote.put("flat", NbtTag::ofString(settings.flat));
    if (settings.type == NewWorldType::SingleBiome) falconNote.put("biome", NbtTag::ofString(settings.singleBiome));
    if (settings.tradeRebalance) falconNote.put("trade_rebalance", NbtTag::ofBool(true));
    if (!settings.gameRules.empty()) {
        NbtTag rules = NbtTag::compound();
        for (const auto& [rule, value] : settings.gameRules) rules.put(rule, NbtTag::ofString(value));
        falconNote.put("game_rules", std::move(rules));
    }

    NbtTag data = NbtTag::compound();
    data.put("version", NbtTag::ofInteger(Type::Int, 19133))
        .put("DataVersion", NbtTag::ofInteger(Type::Int, kCurrentDataVersion))
        .put("LevelName", NbtTag::ofString(javaTrim(settings.name)))
        .put("GameType", NbtTag::ofInteger(Type::Int, settings.mode == NewWorldMode::Creative ? 1 : 0))
        .put("allowCommands", NbtTag::ofBool(settings.effectiveAllowCommands()))
        .put("LastPlayed", NbtTag::ofInteger(Type::Long, nowMillis))
        .put("difficulty_settings", std::move(difficulty))
        .put("Version", currentVersionTag())
        .put("WorldGenSettings", std::move(generation))
        .put("Falcon", std::move(falconNote));

    NbtTag root = NbtTag::compound();
    root.put("Data", std::move(data));
    return root;
}

namespace {
bool copyFolder(const fs::path& from, const fs::path& to);
}

bool createWorldFolder(const fs::path& savesDir, const std::string& folder, const NewWorldSettings& settings,
                       std::int64_t seed, std::int64_t nowMillis, std::string& error) {
    std::error_code ec;
    fs::create_directories(savesDir, ec);
    if (ec || !fs::is_directory(savesDir)) {
        error = "could not create the saves folder " + utf8FromPath(savesDir);
        return false;
    }
    const fs::path dir = savesDir / pathFromUtf8(folder);
    if (!fs::create_directory(dir, ec) || ec) {
        error = ec ? "could not create the world folder: " + ec.message() : "the world folder already exists";
        return false;  // an existing folder is never touched
    }

    const auto fail = [&](const char* what) {
        error = std::string("could not write ") + what;
        std::error_code ignored;
        fs::remove_all(dir, ignored);  // only the folder created just above
        return false;
    };
    const std::vector<unsigned char> levelDat = gzipStored(serializeNbt(buildLevelDat(withPackPreset(settings), seed, nowMillis)));
    if (!writeFile(dir / "level.dat", levelDat)) return fail("level.dat");
    // session.lock holds writeUTF("☃") (the snowman), as the game writes it.
    for (const fs::path& pack : settings.dataPacks) {
        const fs::path to = dir / "datapacks" / pack.filename();
        std::error_code at;
        if (fs::is_regular_file(pack, at)) {  // (a .zip is copied as it is)
            fs::create_directories(to.parent_path(), ec);
            if (ec || !copyOneFile(pack, to)) return fail("a data pack");
            continue;
        }
        fs::create_directories(to, ec);
        if (ec || !copyFolder(pack, to)) return fail("a data pack");
    }
    if (!writeFile(dir / "session.lock", {0x00, 0x03, 0xE2, 0x98, 0x83})) return fail("session.lock");
    return true;
}

namespace {

std::optional<std::vector<unsigned char>> readWhole(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    return std::vector<unsigned char>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool copyFolder(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path target = to / it->path().filename();
        std::error_code entry;
        if (it->is_symlink(entry)) continue;  // (not followed: it may lead anywhere)
        if (it->is_directory(entry)) {
            if (!fs::create_directory(target, entry) || entry || !copyFolder(it->path(), target)) return false;
        } else if (!copyOneFile(it->path(), target)) {
            return false;
        }
    }
    return !ec;
}

// Puts `root` in level.dat's place; the file as it was stays as level.dat_old.
bool replaceLevelDat(const fs::path& worldDir, const NbtTag& root) {
    const fs::path level = worldDir / "level.dat", fresh = worldDir / "level.dat_new", old = worldDir / "level.dat_old";
    std::error_code ec;
    if (!writeFile(fresh, gzipStored(serializeNbt(root)))) {
        fs::remove(fresh, ec);
        return false;
    }
    fs::remove(old, ec);  // (a FAT card renames onto nothing)
    fs::rename(level, old, ec);
    if (ec) return false;
    fs::rename(fresh, level, ec);
    if (ec) {
        std::error_code back;
        fs::rename(old, level, back);
        return false;
    }
    return true;
}

}  // namespace

bool renameWorld(const fs::path& worldDir, const std::string& name) {
    const auto bytes = readWhole(worldDir / "level.dat");
    if (!bytes) return false;
    auto root = parseNbt(*bytes);
    if (!root) return false;
    bool named = false;
    for (auto& [key, value] : root->fields) {
        if (key != "Data" || value.type != NbtTag::Type::Compound) continue;
        value.put("LevelName", NbtTag::ofString(javaTrim(name)));
        named = true;
    }
    return named && replaceLevelDat(worldDir, *root);
}

bool copyWorld(const fs::path& savesDir, const std::string& folder) {
    const fs::path from = savesDir / pathFromUtf8(folder);
    std::string name = folder;
    if (const auto bytes = readWhole(from / "level.dat")) {
        const auto root = parseNbt(*bytes);
        const NbtTag* data = root ? root->get("Data") : nullptr;
        if (data != nullptr && data->type == NbtTag::Type::Compound && !data->getString("LevelName").empty()) name = data->getString("LevelName");
    }
    name += " (Copy)";
    const fs::path to = savesDir / pathFromUtf8(findAvailableWorldFolder(savesDir, name, name));
    std::error_code ec;
    if (!fs::create_directory(to, ec) || ec) return false;
    if (copyFolder(from, to) && renameWorld(to, name)) return true;
    fs::remove_all(to, ec);  // (only the folder made just above)
    return false;
}

bool noteWorldPlayed(const fs::path& worldDir, const PlayedWorld& played) {
    const auto bytes = readWhole(worldDir / "level.dat");
    if (!bytes) return false;
    auto root = parseNbt(*bytes);
    if (!root) return false;
    bool found = false;
    for (auto& [key, value] : root->fields) {
        if (key != "Data" || value.type != NbtTag::Type::Compound) continue;
        for (auto& [name, own] : value.fields) {
            if (name != "Falcon" || own.type != NbtTag::Type::Compound) continue;
            if (own.get("made_as") == nullptr) own.put("made_as", NbtTag::ofInteger(NbtTag::Type::Int, value.getInt("GameType", 0)));
            NbtTag rules = NbtTag::compound();
            for (const auto& [rule, setting] : played.gameRules) rules.put(rule, NbtTag::ofString(setting));
            own.put("game_rules", std::move(rules));
        }
        value.put("LastPlayed", NbtTag::ofInteger(NbtTag::Type::Long, played.atMillis));
        value.put("GameType", NbtTag::ofInteger(NbtTag::Type::Int, std::clamp(played.gameType, 0, 3)));
        value.put("allowCommands", NbtTag::ofBool(played.allowCommands));
        for (auto& [name, setting] : value.fields)
            if (name == "difficulty_settings" && setting.type == NbtTag::Type::Compound) setting.put("difficulty", NbtTag::ofString(difficultyName(static_cast<NewWorldDifficulty>(std::clamp(played.difficulty, 0, 3)))));
        found = true;
    }
    return found && replaceLevelDat(worldDir, *root);
}

bool updateWorldVersion(const fs::path& worldDir) {
    const auto bytes = readWhole(worldDir / "level.dat");
    if (!bytes) return false;
    auto root = parseNbt(*bytes);
    if (!root) return false;
    NbtTag* data = nullptr;
    for (auto& [key, value] : root->fields) {
        if (key == "Data" && value.type == NbtTag::Type::Compound) data = &value;
    }
    if (data == nullptr) return false;
    if (data->getInt("DataVersion", 0) >= kCurrentDataVersion) return true;

    std::error_code ec;
    const fs::path kept = worldDir / (std::string("before ") + kCurrentVersionName);
    fs::create_directory(kept, ec);
    std::vector<fs::path> files;
    for (fs::directory_iterator it(worldDir, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = utf8FromPath(it->path().filename());
        if (name == "level.dat" || (name.starts_with("falcon_save") && name.ends_with(".dat"))) files.push_back(it->path());
    }
    if (ec) return false;
    for (const fs::path& file : files) {
        const fs::path to = kept / file.filename();
        if (fs::exists(to, ec)) continue;
        if (!copyOneFile(file, to)) {
            fs::remove(to, ec);  // (half a copy must not pass for one next time)
            return false;
        }
    }
    data->put("DataVersion", NbtTag::ofInteger(NbtTag::Type::Int, kCurrentDataVersion));
    data->put("Version", currentVersionTag());
    return replaceLevelDat(worldDir, *root);
}

namespace {

// A zip file written a piece at a time, its entries stored as they are: a world's files are compressed already.
// ponytail: no zip64, so a world of 4 GB or 65535 files does not fit (add() says false).
class ZipWriter {
public:
    explicit ZipWriter(const fs::path& file) : out_(file, std::ios::binary | std::ios::trunc) {}
    bool add(const fs::path& from, const std::string& name) {
        std::ifstream in(from, std::ios::binary);
        if (!in || !out_ || count_ == 0xFFFF) return false;
        const std::uint64_t at = at_;
        header(false, name, 0, 0, 0);
        std::uint32_t crc = 0;
        std::uint64_t size = 0;
        std::vector<unsigned char> piece;
        while (in) {
            piece.resize(16 * 1024);
            in.read(reinterpret_cast<char*>(piece.data()), static_cast<std::streamsize>(piece.size()));
            piece.resize(static_cast<std::size_t>(in.gcount()));
            crc = crc32(piece, crc), size += piece.size();
            out_.write(reinterpret_cast<const char*>(piece.data()), in.gcount());
        }
        at_ += size;
        if (!in.eof() || at_ > 0xFFFFFFFFull) return false;
        out_.seekp(static_cast<std::streamoff>(at) + 14);  // (the crc and the sizes, known only now)
        put(crc, 4), put(size, 4), put(size, 4);
        out_.seekp(static_cast<std::streamoff>(at_));
        std::string keep;
        std::swap(keep, buffer_), header(true, name, crc, size, at), directory_ += buffer_, buffer_ = std::move(keep);
        ++count_;
        return static_cast<bool>(out_);
    }
    bool finish() {
        const std::uint64_t size = directory_.size();
        if (at_ + size > 0xFFFFFFFFull) return false;
        out_.write(directory_.data(), static_cast<std::streamsize>(size));
        put(0x06054B50u, 4), put(0, 4), put(count_, 2), put(count_, 2), put(size, 4), put(at_, 4), put(0, 2);
        out_.close();
        return static_cast<bool>(out_);
    }

private:
    static void add(std::string& to, std::uint64_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) to.push_back(static_cast<char>(v >> (8 * i) & 0xFF));
    }
    void put(std::uint64_t v, int bytes) {
        std::string s;
        add(s, v, bytes);
        out_.write(s.data(), bytes);
    }
    // An entry's header: before its bytes, or in the directory at the end (into buffer_).
    void header(bool central, const std::string& name, std::uint32_t crc, std::uint64_t size, std::uint64_t at) {
        std::string h;
        add(h, central ? 0x02014B50u : 0x04034B50u, 4);
        if (central) add(h, 20, 2);
        add(h, 20, 2), add(h, 0x0800, 2), add(h, 0, 2);     // version, "names are UTF-8", stored
        add(h, 0, 2), add(h, 0x21, 2);                      // the time: 1980-01-01, zip's zero
        add(h, crc, 4), add(h, size, 4), add(h, size, 4), add(h, name.size(), 2), add(h, 0, 2);
        if (central) add(h, 0, 2), add(h, 0, 2), add(h, 0, 2), add(h, 0, 4), add(h, at, 4);
        h += name;
        if (central) {
            buffer_ = std::move(h);
        } else {
            out_.write(h.data(), static_cast<std::streamsize>(h.size()));
            at_ += h.size();
        }
    }
    std::ofstream out_;
    std::string directory_, buffer_;
    std::uint64_t at_ = 0;
    unsigned count_ = 0;
};

bool zipFolder(ZipWriter& zip, const fs::path& from, const std::string& prefix) {
    std::error_code ec;
    for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code entry;
        if (it->is_symlink(entry)) continue;  // (not followed: it may lead anywhere)
        const std::string name = prefix + utf8FromPath(it->path().filename());
        if (it->is_directory(entry)) {
            if (!zipFolder(zip, it->path(), name + "/")) return false;
        } else if (it->path().filename() != "session.lock" && !zip.add(it->path(), name)) {
            return false;
        }
    }
    return !ec;
}

}  // namespace

std::optional<std::string> backupWorld(const fs::path& worldDir, const fs::path& backupsDir, const std::string& stamp) {
    std::error_code ec;
    if (!fs::is_directory(worldDir, ec)) return std::nullopt;
    fs::create_directories(backupsDir, ec);
    if (!fs::is_directory(backupsDir, ec)) return std::nullopt;
    const std::string folder = utf8FromPath(worldDir.filename());
    std::string name = stamp + "_" + folder + ".zip";
    for (int i = 1; fs::exists(backupsDir / pathFromUtf8(name), ec); ++i) name = stamp + "_" + folder + "-" + std::to_string(i) + ".zip";
    const fs::path to = backupsDir / pathFromUtf8(name);
    bool good = false;
    {
        ZipWriter zip(to);
        good = zipFolder(zip, worldDir, folder + "/") && zip.finish();
    }
    if (!good) {
        fs::remove(to, ec);  // only the file made just above
        return std::nullopt;
    }
    return name;
}

std::optional<NewWorldSettings> readWorldSettings(const fs::path& worldDir) {
    const auto bytes = readWhole(worldDir / "level.dat");
    if (!bytes) return std::nullopt;
    const auto root = parseNbt(*bytes);
    const NbtTag* data = root ? root->get("Data") : nullptr;
    if (data == nullptr || data->type != NbtTag::Type::Compound) return std::nullopt;

    NewWorldSettings s;
    s.name = data->getString("LevelName");
    if (s.name.empty()) s.name = utf8FromPath(worldDir.filename());
    if (data->getInt("GameType", 0) == 1) s.mode = NewWorldMode::Creative;
    s.difficulty = static_cast<NewWorldDifficulty>(std::clamp<std::int64_t>(data->getInt("Difficulty", 2), 0, 3));
    if (const NbtTag* difficulty = data->get("difficulty_settings")) {
        if (difficulty->getBool("hardcore")) s.mode = NewWorldMode::Hardcore;
        const std::string name = difficulty->getString("difficulty");
        for (int i = 0; i < 4; ++i) {
            if (name == difficultyName(static_cast<NewWorldDifficulty>(i))) s.difficulty = static_cast<NewWorldDifficulty>(i);
        }
    }
    s.allowCommands = data->get("allowCommands") != nullptr ? data->getBool("allowCommands") : s.mode == NewWorldMode::Creative;

    std::int64_t seed = data->getInt("RandomSeed", 0);
    if (const NbtTag* generation = data->get("WorldGenSettings")) {
        seed = generation->getInt("seed", seed);
        s.generateStructures = generation->getBool("generate_features", true);
        s.bonusChest = generation->getBool("bonus_chest");
    }
    s.seedText = std::to_string(seed);

    const NbtTag* own = data->get("Falcon");
    if (own == nullptr) own = data->get("ApexClient");
    if (own != nullptr) {
        const std::string type = own->getString("world_type");
        for (int i = 0; i < 5; ++i) {
            if (type == typeName(static_cast<NewWorldType>(i))) s.type = static_cast<NewWorldType>(i);
        }
        if (!type.empty() && std::find(std::begin(kOwnTypes), std::end(kOwnTypes), type) == std::end(kOwnTypes)) s.preset = type;  // (a data pack's)
        s.flat = own->getString("flat");
        s.singleBiome = own->getString("biome", "minecraft:plains");
        s.tradeRebalance = own->getBool("trade_rebalance");
        if (const NbtTag* made = own->get("made_as"); made != nullptr && s.mode != NewWorldMode::Hardcore) s.mode = own->getInt("made_as", 0) == 1 ? NewWorldMode::Creative : NewWorldMode::Survival;
        if (const NbtTag* rules = own->get("game_rules")) {
            for (const auto& [rule, value] : rules->fields) s.gameRules[rule] = value.text;
        }
    }
    // The rules as they are now, once it has been played: level.dat has had them since 0.22.0, the save of an older one is read whole for them.
    if (const auto save = own != nullptr && own->get("made_as") != nullptr ? std::nullopt : readWhole(worldDir / "falcon_save.dat")) {
        const auto played = parseNbt(*save);
        if (const NbtTag* rules = played ? played->get("gameRules") : nullptr) {
            for (const auto& [rule, value] : rules->fields) s.gameRules[rule] = value.text;
        }
    }
    std::error_code ec;
    for (const fs::path& pack : datapacks::discover(worldDir / "datapacks")) s.dataPacks.push_back(pack);
    return s;
}

}  // namespace falcon
