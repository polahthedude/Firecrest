// The play packets past movement, blocks and menus: what each says is read here and handed to the RemoteHandler. The layouts are the 26.4.1 codecs'.
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/net/packet_ids.hpp"
#include "falcon/assets/nbt.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <cmath>

namespace falcon::net {

namespace {

void blockPos(Reader& r, int& x, int& y, int& z) {  // BlockPos.asLong: 26 bits of x, 26 of z, 12 of y
    const std::int64_t v = r.i64();
    x = static_cast<int>(v >> 38);
    y = static_cast<int>(v << 52 >> 52);
    z = static_cast<int>(v << 26 >> 38);
}

std::string bare(std::string id) {
    if (id.starts_with("minecraft:")) id.erase(0, 10);
    return id;
}

std::string nameAt(const std::vector<std::string>& names, int id) { return id >= 0 && static_cast<std::size_t>(id) < names.size() ? names[static_cast<std::size_t>(id)] : std::string(); }

bool sane(const Reader& r, int n) { return r.ok && n >= 0 && static_cast<std::size_t>(n) <= r.left(); }  // (a list's length: each entry takes a byte at least)

std::string soundHolder(Reader& r, const std::vector<std::string>& names) {
    const int holder = r.varint();
    if (holder != 0) return nameAt(names, holder - 1);
    std::string name = bare(r.string());  // (written out, with an optional range)
    if (r.boolean()) r.f32();
    return name;
}

NumberFormat numberFormat(Reader& r) {
    NumberFormat f;
    if (!r.boolean()) return f;
    f.kind = r.varint();
    if (f.kind == 2) {
        f.text = readComponent(r);
    } else if (f.kind == 1) {  // a style alone: a component with nothing but it, given a letter so that the run keeps it
        NbtTag style = readNetworkNbt(r);
        if (style.type != NbtTag::Type::Compound) style = NbtTag::compound();
        style.put("text", NbtTag::ofString("0"));
        f.text = componentToStyled(style);
    }
    return f;
}

bool holderSet(Reader& r, std::vector<std::string>& out) {
    const int n = r.varint();
    if (n == 0) {
        out.push_back("#" + bare(r.string()));
        return r.ok;
    }
    if (!sane(r, n - 1)) return false;
    for (int i = 0; i < n - 1; ++i) {
        const int item = r.varint();
        if (r.ok && item > 0 && static_cast<std::size_t>(item) < itemRegistry().size()) out.push_back(itemRegistry().item(static_cast<Item>(item)).name);
    }
    return r.ok;
}

// SlotDisplay: the items one cell of a recipe goes through. `stack` gets the first with its count (the result's).
bool slotDisplay(Reader& r, const ComponentIds& ids, std::vector<std::string>& out, ItemStack* stack, int depth = 0) {
    if (depth > 8) return false;
    std::vector<std::string> ignored;
    const auto keep = [&](ItemStack s) {
        if (s.isEmpty()) return;
        out.push_back(s.type().name);
        if (stack != nullptr && stack->isEmpty()) *stack = std::move(s);
    };
    switch (r.varint()) {
        case 0: return r.ok;
        case 1: out.push_back("coal"); return r.ok;  // (any fuel)
        case 2: return slotDisplay(r, ids, out, stack, depth + 1);
        case 3: {
            const bool ok = slotDisplay(r, ids, out, stack, depth + 1);
            r.varint();
            return ok && r.ok;
        }
        case 4: {
            const int item = r.varint();
            if (r.ok && item > 0 && static_cast<std::size_t>(item) < itemRegistry().size()) keep(ItemStack(static_cast<Item>(item), 1));
            return r.ok;
        }
        case 5: {
            ItemStack s;
            if (!readItemTemplateStack(r, ids, s)) return false;
            keep(std::move(s));
            return true;
        }
        case 6: return holderSet(r, out);
        case 7: return slotDisplay(r, ids, ignored, nullptr, depth + 1) && slotDisplay(r, ids, out, stack, depth + 1);
        case 8: {
            if (!slotDisplay(r, ids, out, stack, depth + 1) || !slotDisplay(r, ids, ignored, nullptr, depth + 1)) return false;
            if (r.varint() == 0) {
                (void)r.string();
                (void)readNetworkNbt(r);
                r.boolean();
            }
            return r.ok;
        }
        case 9: return slotDisplay(r, ids, out, stack, depth + 1) && slotDisplay(r, ids, ignored, nullptr, depth + 1);
        case 10: {
            const int n = r.varint();
            if (!sane(r, n)) return false;
            for (int i = 0; i < n; ++i) {
                if (!slotDisplay(r, ids, out, stack, depth + 1)) return false;
            }
            return true;
        }
        default: return false;
    }
}

}  // namespace

bool readParticle(Reader& r, const std::vector<std::string>& names, const ComponentIds& ids, ParticleSpec& out) {
    out = ParticleSpec();
    out.name = nameAt(names, r.varint());
    switch (particleDataOf(out.name)) {
        case ParticleData::None: break;
        case ParticleData::BlockState:
        case ParticleData::VarInt: out.number = r.varint(); break;
        case ParticleData::Int:
            out.number = r.i32();
            out.rgb = static_cast<std::uint32_t>(out.number) & 0xFFFFFF;
            break;
        case ParticleData::IntFloat:
            out.number = r.i32();
            out.rgb = static_cast<std::uint32_t>(out.number) & 0xFFFFFF;
            out.scale = r.f32();
            break;
        case ParticleData::Float: out.scale = r.f32(); break;
        case ParticleData::TwoIntsFloat:
            out.rgb = static_cast<std::uint32_t>(r.i32()) & 0xFFFFFF;
            out.rgb2 = static_cast<std::uint32_t>(r.i32()) & 0xFFFFFF;
            out.scale = r.f32();
            break;
        case ParticleData::Trail:
            out.tx = r.f64();
            out.ty = r.f64();
            out.tz = r.f64();
            out.rgb = static_cast<std::uint32_t>(r.i32()) & 0xFFFFFF;
            out.number = r.varint();
            break;
        case ParticleData::Item: return readItemTemplateStack(r, ids, out.item);
        case ParticleData::Vibration: {
            const int source = r.varint();
            if (source == 0) {
                int x, y, z;
                blockPos(r, x, y, z);
                out.tx = x + 0.5, out.ty = y + 0.5, out.tz = z + 0.5;
            } else if (source == 1) {
                r.varint();
                r.f32();
            } else {
                return false;
            }
            out.number = r.varint();
            break;
        }
    }
    return r.ok;
}

bool readRecipeDisplay(Reader& r, const ComponentIds& ids, RecipeDisplayInfo& out) {
    out = RecipeDisplayInfo();
    out.kind = r.varint();
    std::vector<std::string> ignored;
    const auto cell = [&] { return slotDisplay(r, ids, out.cells.emplace_back(), nullptr); };
    const auto cells = [&] {
        const int n = r.varint();
        if (!sane(r, n)) return false;
        for (int i = 0; i < n; ++i) {
            if (!cell()) return false;
        }
        return true;
    };
    const auto resultAndStation = [&] { return slotDisplay(r, ids, ignored, &out.result) && slotDisplay(r, ids, ignored, nullptr); };
    switch (out.kind) {
        case 0: return cells() && resultAndStation();
        case 1:
            out.width = r.varint();
            out.height = r.varint();
            return cells() && resultAndStation();
        case 2:
            if (!cell() || !slotDisplay(r, ids, ignored, nullptr) || !resultAndStation()) return false;
            r.varint();
            r.f32();
            return r.ok;
        case 3: return cell() && resultAndStation();
        case 4: return cell() && cell() && cell() && resultAndStation();
        default: return false;
    }
}

void MultiplayerClient::handlePlayExtra(const Packet& p, RemoteHandler& h) {
    Reader r(p.body);
    switch (p.id) {
        case play_in::SetTime: {  // the game time and the world clocks that changed
            const std::int64_t gameTime = r.i64();
            const int n = r.varint();
            if (!sane(r, n)) break;
            std::vector<ClockUpdate> clocks;
            for (int i = 0; i < n; ++i) {
                ClockUpdate c;
                c.clock = nameAt(worldClocks_, r.varint());
                c.ticks = r.varlong();
                c.partial = r.f32();
                c.rate = r.f32();
                clocks.push_back(std::move(c));
            }
            if (r.ok && h.time) h.time(gameTime, clocks);
            break;
        }
        case play_in::UpdateMobEffect: {
            const int id = r.varint();
            const std::string effect = nameAt(names_.effects, r.varint());
            const int amplifier = r.varint(), duration = r.varint(), flags = r.u8();
            if (r.ok && id == selfEntity_ && !effect.empty() && h.effect) h.effect(effect, amplifier, duration, flags);
            break;
        }
        case play_in::RemoveMobEffect: {
            const int id = r.varint();
            const std::string effect = nameAt(names_.effects, r.varint());
            if (r.ok && id == selfEntity_ && !effect.empty() && h.effectGone) h.effectGone(effect);
            break;
        }
        case play_in::SoundEntity: {
            const std::string name = soundHolder(r, soundNames_);
            const int source = r.varint(), id = r.varint();
            const float volume = r.f32(), pitch = r.f32();
            if (r.ok && !name.empty() && h.entitySound) h.entitySound(name, source, id, volume, pitch);
            break;
        }
        case play_in::StopSound: {
            const int flags = r.u8();
            const int source = (flags & 1) != 0 ? r.varint() : -1;
            const std::string name = (flags & 2) != 0 ? bare(r.string()) : std::string();
            if (r.ok && h.stopSound) h.stopSound(source, name);
            break;
        }
        case play_in::LevelParticles: {
            ParticlesPacket s;
            if (!readParticle(r, names_.particles, componentIds_, s.particle)) break;
            s.overrideLimiter = r.boolean();
            if (r.boolean()) s.overrideLimiter = true;  // (always shown)
            s.x = r.f64();
            s.y = r.f64();
            s.z = r.f64();
            for (double& v : s.spread) v = r.f32();
            for (double& v : s.speed) v = r.f32();
            s.count = r.varint();
            s.randomization = r.varint();
            if (r.ok && h.particles) h.particles(s);
            break;
        }
        case play_in::Explode: {
            ExplosionPacket e;
            e.x = r.f64();
            e.y = r.f64();
            e.z = r.f64();
            e.radius = r.f32();
            e.blocks = r.i32();
            const bool whole = r.boolean() ? readParticle(r, names_.particles, componentIds_, e.particle) : r.ok;
            if (whole) {
                if (r.boolean()) e.sound = soundHolder(r, soundNames_);
                const int n = r.varint();
                if (sane(r, n)) {
                    for (int i = 0; i < n; ++i) {
                        ExplosionPacket::BlockParticle b;
                        if (!readParticle(r, names_.particles, componentIds_, b.particle)) break;
                        b.scaling = r.f32();
                        b.speed = r.f32();
                        b.weight = r.varint();
                        e.blockParticles.push_back(std::move(b));
                    }
                }
            }
            if (h.explosion) h.explosion(e);
            break;
        }
        case play_in::BlockEvent: {
            int x, y, z;
            blockPos(r, x, y, z);
            const int b0 = r.u8(), b1 = r.u8();
            const int block = r.varint();
            if (r.ok && h.blockEvent) h.blockEvent(x, y, z, b0, b1, block);
            break;
        }
        case play_in::BlockDestruction: {
            const int id = r.varint();
            int x, y, z;
            blockPos(r, x, y, z);
            const int progress = r.u8();
            if (r.ok && h.blockDestruction) h.blockDestruction(id, x, y, z, progress);
            break;
        }
        case play_in::BossEvent: {
            BossBarPacket b;
            b.id = r.uuid();
            b.op = r.varint();
            if (b.op == 0 || b.op == 3) b.name = readComponent(r);
            if (b.op == 0 || b.op == 2) b.progress = r.f32();
            if (b.op == 0 || b.op == 4) b.color = r.varint(), b.overlay = r.varint();
            if (b.op == 0 || b.op == 5) b.flags = r.u8();
            if (r.ok && h.bossBar) h.bossBar(b);
            break;
        }
        case play_in::SetDisplayObjective: {
            const int slot = r.varint();
            const std::string objective = r.string();
            if (r.ok && h.displayObjective) h.displayObjective(slot, objective);
            break;
        }
        case play_in::SetObjective: {
            ObjectivePacket o;
            o.name = r.string();
            o.method = r.i8();
            if (o.method == 0 || o.method == 2) {
                o.title = readComponent(r);
                o.hearts = r.varint() == 1;
                o.format = numberFormat(r);
            }
            if (r.ok && h.objective) h.objective(o);
            break;
        }
        case play_in::SetScore: {
            ScorePacket s;
            s.owner = r.string();
            s.objective = r.string();
            s.score = r.varint();
            s.hasName = r.boolean();
            if (s.hasName) s.name = readComponent(r);
            s.format = numberFormat(r);
            if (r.ok && h.score) h.score(s);
            break;
        }
        case play_in::ResetScore: {  // one objective's, or all of them
            const std::string owner = r.string();
            const std::string objective = r.boolean() ? r.string() : std::string();
            if (r.ok && h.resetScore) h.resetScore(owner, objective);
            break;
        }
        case play_in::OpenSignEditor: {
            int x, y, z;
            blockPos(r, x, y, z);
            const bool front = r.varint() != 0;
            if (r.ok && h.openSign) h.openSign(x, y, z, front);
            break;
        }
        case play_in::OpenBook: {
            const int hand = r.varint();
            if (r.ok && h.openBook) h.openBook(hand);
            break;
        }
        case play_in::Cooldown: {
            const std::string group = bare(r.string());
            const int ticks = r.varint();
            if (r.ok && h.cooldown) h.cooldown(group, ticks);
            break;
        }
        case play_in::SetEntityLink: {  // who holds the lead of an entity (0: nobody)
            const int id = r.i32(), holder = r.i32();
            if (const auto it = players_.find(id); r.ok && it != players_.end()) it->second.leashHolder = holder;
            break;
        }
        case play_in::InitializeBorder:
        case play_in::SetBorderCenter:
        case play_in::SetBorderLerpSize:
        case play_in::SetBorderSize:
        case play_in::SetBorderWarningDelay:
        case play_in::SetBorderWarningDistance: {  // the world border
            BorderPacket b;
            using Kind = BorderPacket::Kind;
            b.kind = p.id == play_in::InitializeBorder ? Kind::Init : p.id == play_in::SetBorderCenter ? Kind::Center : p.id == play_in::SetBorderLerpSize ? Kind::Lerp : p.id == play_in::SetBorderSize ? Kind::Size : p.id == play_in::SetBorderWarningDelay ? Kind::WarningDelay : Kind::WarningDistance;
            if (b.kind == Kind::Init || b.kind == Kind::Center) b.x = r.f64(), b.z = r.f64();
            if (b.kind == Kind::Init || b.kind == Kind::Lerp) b.from = r.f64(), b.to = r.f64(), b.ticks = r.varlong();
            if (b.kind == Kind::Size) b.to = r.f64();
            if (b.kind == Kind::Init) r.varint();  // (the furthest it can go)
            if (b.kind == Kind::Init || b.kind == Kind::WarningDistance) b.warningBlocks = r.varint();
            if (b.kind == Kind::Init || b.kind == Kind::WarningDelay) b.warningTime = r.varint();
            if (r.ok && h.border) h.border(b);
            break;
        }
        case play_in::MountScreenOpen: {
            const int container = r.varint(), columns = r.varint(), id = r.i32();
            if (r.ok && h.mountScreen) h.mountScreen(container, columns, id);
            break;
        }
        case play_in::MapItemData: {
            MapPacket m;
            m.id = r.varint();
            m.scale = r.u8();
            m.locked = r.boolean();
            if (r.boolean()) {
                const int n = r.varint();
                if (!sane(r, n)) break;
                m.decorations.emplace();
                for (int i = 0; i < n; ++i) {
                    MapPacket::Decoration d;
                    d.type = nameAt(names_.mapDecorations, r.varint());
                    d.x = r.i8();
                    d.y = r.i8();
                    d.rotation = r.i8() & 15;
                    if (r.boolean()) d.name = plainText(readComponent(r));
                    m.decorations->push_back(std::move(d));
                }
            }
            m.width = r.u8();
            if (m.width > 0) {
                m.height = r.u8();
                m.startX = r.u8();
                m.startY = r.u8();
                const int n = r.varint();
                if (!sane(r, n) || n != m.width * m.height) break;
                m.colors.assign(r.here(), r.here() + n);
            }
            if (r.ok && h.map) h.map(m);
            break;
        }
        case play_in::UpdateAdvancements: {
            AdvancementsPacket a;
            a.reset = r.boolean();
            int n = r.varint();
            if (!sane(r, n)) break;
            for (int i = 0; i < n && r.ok; ++i) {
                AdvancementsPacket::Entry e;
                e.id = r.string();
                if (r.boolean()) e.parent = r.string();
                e.display = r.boolean();
                if (e.display) {
                    e.title = readComponent(r);
                    e.description = readComponent(r);
                    if (!readItemTemplateStack(r, componentIds_, e.icon)) return;
                    e.frame = r.varint();
                    const int flags = r.i32();
                    if ((flags & 1) != 0) e.background = r.string();
                    e.toast = (flags & 2) != 0;
                    e.hidden = (flags & 4) != 0;
                }
                const int groups = r.varint();
                if (!sane(r, groups)) return;
                for (int g = 0; g < groups; ++g) {
                    std::vector<std::string>& any = e.requirements.emplace_back();
                    const int k = r.varint();
                    if (!sane(r, k)) return;
                    for (int j = 0; j < k; ++j) any.push_back(r.string());
                }
                r.boolean();  // (telemetry)
                e.x = r.f32();
                e.y = r.f32();
                a.added.push_back(std::move(e));
            }
            n = r.varint();
            if (!sane(r, n)) break;
            for (int i = 0; i < n; ++i) a.removed.push_back(r.string());
            n = r.varint();
            if (!sane(r, n)) break;
            for (int i = 0; i < n && r.ok; ++i) {
                AdvancementsPacket::Progress g;
                g.id = r.string();
                const int k = r.varint();
                if (!sane(r, k)) return;
                for (int j = 0; j < k; ++j) {
                    std::string criterion = r.string();
                    const bool met = r.boolean();
                    if (met) r.i64();
                    g.criteria.emplace_back(std::move(criterion), met);
                }
                a.progress.push_back(std::move(g));
            }
            a.show = r.boolean();
            if (r.ok && h.advancements) h.advancements(a);
            break;
        }
        case play_in::SelectAdvancementsTab: {
            const std::string tab = r.boolean() ? r.string() : std::string();
            if (r.ok && h.advancementsTab) h.advancementsTab(tab);
            break;
        }
        case play_in::AwardStats: {  // each a kind, a number in that kind's registry, and the count
            const int n = r.varint();
            if (!sane(r, n)) break;
            std::vector<StatUpdate> stats;
            for (int i = 0; i < n && r.ok; ++i) {
                const std::string kind = nameAt(names_.statTypes, r.varint());
                const int value = r.varint();
                StatUpdate s;
                s.value = r.varint();
                std::string of;
                if (kind == "custom") of = nameAt(names_.customStats, value);
                else if (kind == "killed" || kind == "killed_by") of = nameAt(names_.entityTypes, value);
                else if (kind == "mined") of = value >= 0 && static_cast<std::size_t>(value) < registry_.blocks().size() ? registry_.type(value).name : std::string();
                else if (value > 0 && static_cast<std::size_t>(value) < itemRegistry().size()) of = itemRegistry().item(static_cast<Item>(value)).name;
                if (of.empty()) continue;
                s.key = kind + "/" + of;
                stats.push_back(std::move(s));
            }
            if (r.ok && h.stats) h.stats(stats);
            break;
        }
        case play_in::RecipeBookAdd: {
            const int n = r.varint();
            if (!sane(r, n)) break;
            std::vector<RecipeBookEntry> entries;
            for (int i = 0; i < n; ++i) {
                RecipeBookEntry e;
                e.id = r.varint();
                if (!readRecipeDisplay(r, componentIds_, e.display)) return;
                e.group = r.varint();
                e.category = r.varint();
                if (r.boolean()) {  // (what the "craftable" filter checks: the cells say the same)
                    const int k = r.varint();
                    if (!sane(r, k)) return;
                    std::vector<std::string> ignored;
                    for (int j = 0; j < k; ++j) {
                        if (!holderSet(r, ignored)) return;
                    }
                }
                e.flags = r.u8();
                entries.push_back(std::move(e));
            }
            const bool replace = r.boolean();
            if (r.ok && h.recipesAdded) h.recipesAdded(entries, replace);
            break;
        }
        case play_in::RecipeBookRemove: {
            const int n = r.varint();
            if (!sane(r, n)) break;
            std::vector<int> ids;
            for (int i = 0; i < n; ++i) ids.push_back(r.varint());
            if (r.ok && h.recipesRemoved) h.recipesRemoved(ids);
            break;
        }
        case play_in::RecipeBookSettings: {  // crafting, furnace, blast furnace, smoker: open, and showing only what can be made
            std::array<std::pair<bool, bool>, 4> books{};
            for (auto& b : books) b.first = r.boolean(), b.second = r.boolean();
            if (r.ok && h.recipeBookSettings) h.recipeBookSettings(books);
            break;
        }
        case play_in::PlaceGhostRecipe: {
            const int container = r.varint();
            RecipeDisplayInfo d;
            if (readRecipeDisplay(r, componentIds_, d) && h.ghostRecipe) h.ghostRecipe(container, d);
            break;
        }
        case play_in::MoveMinecartAlongTrack: {  // where a cart goes over the next three ticks
            const int id = r.varint();
            const int n = r.varint();
            const auto it = players_.find(id);
            if (!sane(r, n) || it == players_.end()) break;
            std::vector<CartStep> steps;
            for (int i = 0; i < n; ++i) {
                CartStep s;
                s.x = r.f64();
                s.y = r.f64();
                s.z = r.f64();
                for (int k = 0; k < 3; ++k) r.f64();  // (its movement)
                s.yaw = static_cast<float>(r.i8()) * 360.0f / 256.0f;
                s.pitch = static_cast<float>(r.i8()) * 360.0f / 256.0f;
                s.weight = r.f32();
                steps.push_back(s);
            }
            if (!r.ok || steps.empty()) break;
            it->second.cartPending.insert(it->second.cartPending.end(), steps.begin(), steps.end());
            it->second.sx = steps.back().x;
            it->second.sy = steps.back().y;
            it->second.sz = steps.back().z;
            break;
        }
        case play_in::SwingAnimation: {  // an arm swing with its own kind and length
            const int id = r.varint(), hand = r.varint();
            r.varint();  // (whack or stab: drawn alike)
            const int duration = r.varint();
            if (const auto it = players_.find(id); r.ok && it != players_.end()) it->second.startSwing(hand == 1, duration);
            break;
        }
        case play_in::UpdateRecipes: {  // what the slots of the stations take, and the stonecutter's recipes in the order of its buttons
            StationRecipesPacket p;
            const int sets = r.varint();
            if (!sane(r, sets)) break;
            for (int i = 0; i < sets && r.ok; ++i) {
                std::vector<std::uint16_t>& items = p.accepts[bare(r.string())];
                const int n = r.varint();
                if (!sane(r, n)) return;
                for (int k = 0; k < n; ++k) items.push_back(static_cast<std::uint16_t>(r.varint()));
            }
            const int cuts = r.varint();
            if (!sane(r, cuts)) break;
            for (int i = 0; i < cuts; ++i) {
                auto& [input, result] = p.cuts.emplace_back();
                std::vector<std::string> ignored;
                if (!holderSet(r, input) || !slotDisplay(r, componentIds_, ignored, &result)) return;
            }
            if (r.ok && h.stationRecipes) h.stationRecipes(p);
            break;
        }
        case play_in::UpdateTags: readTags(r); break;
        case play_in::CookieRequest: answerCookie(r, play_out::CookieResponse); break;
        case play_in::StoreCookie: storeCookie(r); break;
        case play_in::Transfer: readTransfer(r, h); break;
        case play_in::ServerLinks: readLinks(r); break;
        case play_in::ShowDialog: {  // a holder: one of the registry's by its number plus one, or 0 and the dialog itself
            const int holder = r.varint();
            const NbtTag own = holder == 0 ? readNetworkNbt(r) : NbtTag();
            const NbtTag* dialog = holder == 0 ? &own : holder > 0 && static_cast<std::size_t>(holder) <= dialogs_.size() ? &dialogs_[static_cast<std::size_t>(holder) - 1].second : nullptr;
            if (r.ok && dialog != nullptr && h.dialog) h.dialog(*dialog);
            break;
        }
        case play_in::ClearDialog:
            if (h.dialogGone) h.dialogGone();
            break;
        case play_in::AddTransientBlock: {
            const std::int64_t at = r.i64();
            const int x = static_cast<int>(at >> 38), y = static_cast<int>(at << 52 >> 52), z = static_cast<int>(at << 26 >> 38);
            const int state = r.varint();
            if (r.ok && h.transientBlock && state >= 0 && static_cast<std::size_t>(state) < registry_.stateCount()) h.transientBlock(x, y, z, static_cast<Block>(state));
            break;
        }
        case play_in::ChunksBiomes: {  // the biomes of some chunks anew: each its place and its sections' biomes, one after the other
            const int n = r.varint();
            if (!sane(r, n)) break;
            for (int i = 0; i < n && r.ok; ++i) {
                const std::int64_t at = r.i64();
                const int size = r.varint();
                if (!r.ok || size < 0 || static_cast<std::size_t>(size) > r.left()) break;
                Reader cells(r.here(), static_cast<std::size_t>(size));
                r.skip(static_cast<std::size_t>(size));
                auto grid = biomes_ ? decodeBiomes(cells, firstSection_, sectionCount_, *biomes_) : nullptr;
                if (grid && h.chunkBiomes) h.chunkBiomes({static_cast<int>(static_cast<std::uint32_t>(at)), static_cast<int>(at >> 32)}, std::move(grid));
            }
            break;
        }
        case play_in::ResourcePackPop: removeResourcePack(r, h); break;
        case play_in::ResourcePackPush: offerResourcePack(r, h); break;
        default: break;
    }
}

void MultiplayerClient::answerCookie(Reader& r, int packet) {
    const std::string name = r.string();
    if (!r.ok) return;
    Writer w;
    w.string(name);
    const auto kept = cookies_.find(name);
    w.boolean(kept != cookies_.end());
    if (kept != cookies_.end()) {
        w.varint(static_cast<std::int32_t>(kept->second.size()));
        w.raw(kept->second);
    }
    connection_.send(packet, w.data);
}

void MultiplayerClient::storeCookie(Reader& r) {
    const std::string name = r.string();
    const int n = r.varint();
    if (!r.ok || n < 0 || n > 5120 || static_cast<std::size_t>(n) > r.left()) return;  // (ClientboundStoreCookiePacket: 5 KB at most)
    if (cookies_.size() >= 256 && cookies_.count(name) == 0) return;  // ponytail: the game keeps any number of them; this is a server's 1.3 MB on the Wii already
    cookies_[name].assign(r.here(), r.here() + n);
}

void MultiplayerClient::readTransfer(Reader& r, RemoteHandler& h) {
    const std::string host = r.string();
    const int port = r.varint();
    if (!r.ok || host.empty() || port <= 0 || port > 65535) return;
    falcon::log::line("the server sends the player on to %s:%d\n", host.c_str(), port);
    if (h.transfer) h.transfer(host, port);
}

void MultiplayerClient::readLinks(Reader& r) {
    static const char* const kKnown[] = {"report_bug", "community_guidelines", "support", "status", "feedback", "community", "website", "forums", "news", "announcements"};  // (ServerLinks.KnownLinkType)
    const int n = r.varint();
    if (!sane(r, n)) return;
    std::vector<ServerLink> links;
    for (int i = 0; i < n && r.ok; ++i) {
        ServerLink link;
        if (r.boolean()) {
            const int kind = r.varint();
            link.key = std::string("known_server_link.") + kKnown[kind >= 0 && kind < 10 ? kind : 0];
        } else {
            link.label = readNetworkNbt(r);
        }
        link.url = r.string();
        if (link.url.starts_with("https://") || link.url.starts_with("http://")) links.push_back(std::move(link));
    }
    if (r.ok) links_ = std::move(links);
}

const NbtTag* MultiplayerClient::dialog(const std::string& id) const {
    for (const auto& [name, data] : dialogs_) {
        if (name == id) return &data;
    }
    return nullptr;
}

std::vector<std::string> MultiplayerClient::dialogTag(const std::string& tag) const {
    const auto it = dialogTags_.find(tag);
    return it == dialogTags_.end() ? std::vector<std::string>() : it->second;
}

void MultiplayerClient::sendCustomClick(const std::string& id, const NbtTag* payload) {
    if (phase_ != Phase::Configuration && phase_ != Phase::Play) return;
    Bytes tag{0};  // (none: an end tag)
    if (payload != nullptr) {
        tag = serializeNbt(*payload);
        tag.erase(tag.begin() + 1, tag.begin() + 3);  // (on the network the root has no name)
    }
    if (tag.size() > 65536) return;
    Writer w;
    w.string(id);
    w.varint(static_cast<std::int32_t>(tag.size()));
    w.raw(tag);
    connection_.send(phase_ == Phase::Configuration ? static_cast<int>(config_out::CustomClickAction) : static_cast<int>(play_out::CustomClickAction), w.data);
}

// A server's resource pack (in the configuration or in play): what becomes of it is said with answerPack.
void MultiplayerClient::offerResourcePack(Reader& r, RemoteHandler& h) {
    ServerPackOffer offer;
    offer.id = r.uuid();
    offer.url = r.string();
    offer.hash = r.string();
    offer.required = r.boolean();
    if (r.boolean()) offer.prompt = plainText(readComponent(r));
    if (!r.ok) return;
    if (h.resourcePack) h.resourcePack(offer);
    else answerPack(offer.id, PackAnswer::Declined);
}

void MultiplayerClient::removeResourcePack(Reader& r, RemoteHandler& h) {
    std::optional<Uuid> id;
    if (r.boolean()) id = r.uuid();
    if (r.ok && h.resourcePackGone) h.resourcePackGone(id);
}

void MultiplayerClient::answerPack(const Uuid& id, PackAnswer answer) {
    if (phase_ != Phase::Configuration && phase_ != Phase::Play) return;
    Writer w;
    w.uuid(id);
    w.varint(static_cast<int>(answer));
    connection_.send(phase_ == Phase::Configuration ? 6 : 50, w.data);
}

// TagNetworkSerialization: every registry's tags, each a name and the numbers in it. The items' are kept (what a recipe's cell takes), and the banner
// patterns' in the server's own order (a loom's buttons are numbered by it).
void MultiplayerClient::readTags(Reader& r) {
    const int registries = r.varint();
    if (!sane(r, registries)) return;
    for (int i = 0; i < registries && r.ok; ++i) {
        const std::string registry = r.string();
        const bool items = registry == "minecraft:item", patterns = registry == "minecraft:banner_pattern";
        const int tags = r.varint();
        if (!sane(r, tags)) return;
        for (int t = 0; t < tags && r.ok; ++t) {
            const std::string name = r.string();
            const int n = r.varint();
            if (!sane(r, n)) return;
            std::vector<std::uint16_t> ids;
            std::vector<std::string>* shown = registry == "minecraft:dialog" ? &dialogTags_[name] : nullptr;
            if (shown != nullptr) shown->clear();
            for (int k = 0; k < n; ++k) {
                const int id = r.varint();
                if (shown != nullptr && id >= 0 && static_cast<std::size_t>(id) < dialogs_.size()) shown->push_back(dialogs_[static_cast<std::size_t>(id)].first);
                if (items && id > 0 && static_cast<std::size_t>(id) < itemRegistry().size()) ids.push_back(static_cast<std::uint16_t>(id));
                if (patterns && id >= 0 && static_cast<std::size_t>(id) < componentIds_.bannerPatterns.size()) ids.push_back(static_cast<std::uint16_t>(id));
            }
            if (patterns && r.ok) {
                std::vector<std::string>& names = patternTags_[bare(name)];
                names.clear();
                for (const std::uint16_t id : ids) names.push_back(bare(componentIds_.bannerPatterns[id]));
            }
            std::sort(ids.begin(), ids.end());
            if (items && r.ok) itemTags_[name] = std::move(ids);
        }
    }
}

void MultiplayerClient::acceptCodeOfConduct() {
    if (phase_ == Phase::Configuration) connection_.send(config_out::AcceptCodeOfConduct, {});
}

void MultiplayerClient::sendSignUpdate(int x, int y, int z, bool front, const std::array<std::string, 4>& lines) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.i64(((static_cast<std::int64_t>(x) & 0x3FFFFFF) << 38) | ((static_cast<std::int64_t>(z) & 0x3FFFFFF) << 12) | (static_cast<std::int64_t>(y) & 0xFFF));
    for (const std::string& line : lines) w.string(line);
    w.varint(front ? 1 : 0);
    connection_.send(play_out::SignUpdate, w.data);
}

void MultiplayerClient::sendEditBook(int slot, const std::vector<std::string>& pages, const std::string* title) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(slot);
    w.varint(static_cast<std::int32_t>(pages.size()));
    for (const std::string& page : pages) w.string(page);
    w.boolean(title != nullptr);
    if (title != nullptr) w.string(*title);
    connection_.send(play_out::EditBook, w.data);
}

void MultiplayerClient::sendPlaceRecipe(int container, int recipe, bool all) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(container);
    w.varint(recipe);
    w.boolean(all);
    connection_.send(play_out::PlaceRecipe, w.data);
}

void MultiplayerClient::sendRecipeSeen(int recipe) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(recipe);
    connection_.send(play_out::RecipeBookSeenRecipe, w.data);
}

void MultiplayerClient::sendRecipeBookSettings(int book, bool open, bool filtering) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(book);
    w.boolean(open);
    w.boolean(filtering);
    connection_.send(play_out::RecipeBookChangeSettings, w.data);
}

void MultiplayerClient::sendRequestStats() {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(1);
    connection_.send(play_out::ClientCommand, w.data);
}

void MultiplayerClient::sendCrafterSlot(int container, int slot, bool enabled) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(slot);
    w.varint(container);
    w.boolean(enabled);
    connection_.send(play_out::ContainerSlotStateChanged, w.data);
}

void MultiplayerClient::sendOpenMountInventory() {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(selfEntity_);
    w.varint(5);  // OPEN_INVENTORY
    w.varint(0);
    connection_.send(play_out::PlayerCommand, w.data);
}

void MultiplayerClient::sendAdvancementsTab(const std::string& tab) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(tab.empty() ? 1 : 0);  // (1: the screen is closed)
    if (!tab.empty()) w.string(tab);
    connection_.send(play_out::SeenAdvancements, w.data);
}

// ---------------------------------------------------------------------------------------------------------------
// How the server's moves are walked

void RemotePlayer::startSwing(bool offHand, int duration) {
    swingDuration = std::max(1, duration);
    if (swinging && swingTicks >= 0 && swingTicks < swingDuration / 2) return;  // (one before its middle goes on)
    swingTicks = -1;
    swinging = true;
    swingOffHand = offHand;
}

// A move the server walked in steps (or in one, which takes the usual three ticks): put behind what is still to be walked.
void RemotePlayer::addMoves(const std::vector<MoveStep>& steps) {
    if (path.empty()) pathDone = 0.0;
    path.insert(path.end(), steps.begin(), steps.end());
    lerpSteps = 0;
    for (const MoveStep& s : steps) pathLeft += s.ticks;
}

bool RemotePlayer::walkPath() {
    if (path.empty()) return false;
    // A tick of the walk; more of it while more than one update's worth waits, so that the entity does not fall behind.
    double tick = std::min(std::max(1.0, pathLeft / 3.0), pathLeft);
    pathLeft -= tick;
    const auto wrap = [](float d) { return d - 360.0f * std::floor((d + 180.0f) / 360.0f); };
    while (!path.empty()) {
        const MoveStep& s = path.front();
        const double left = s.ticks - pathDone;
        const double part = left <= tick ? 1.0 : tick / left;
        x += (s.x - x) * part;
        y += (s.y - y) * part;
        z += (s.z - z) * part;
        yaw += wrap(s.yaw - yaw) * static_cast<float>(part);
        pitch += (s.pitch - pitch) * static_cast<float>(part);
        if (part < 1.0) {
            pathDone += tick;
            return true;
        }
        tick -= left;
        pathDone = 0.0;
        path.erase(path.begin());
        if (tick <= 1.0e-6) return true;
    }
    pathLeft = 0.0;
    return true;
}

// A cart on rails: the places the server sent for three ticks, each with its share (weight) of them. The next lot is taken when these are used up.
bool RemotePlayer::walkTrack() {
    if (cartTick >= 3 || cartSteps.empty()) {
        if (cartPending.empty()) {
            cartSteps.clear();
            return false;
        }
        cartSteps.clear();
        cartSteps.push_back({x, y, z, yaw, pitch, 0.0f});  // (from where it is)
        cartSteps.insert(cartSteps.end(), cartPending.begin(), cartPending.end());
        cartPending.clear();
        cartTick = 0;
    }
    ++cartTick;
    float total = 0.0f;
    for (const CartStep& s : cartSteps) total += s.weight;
    float at = total * static_cast<float>(cartTick) / 3.0f;
    std::size_t i = 1;
    while (i + 1 < cartSteps.size() && at > cartSteps[i].weight) at -= cartSteps[i++].weight;
    const CartStep &a = cartSteps[i - 1], &b = cartSteps[i];
    const float t = b.weight > 0.0f ? std::clamp(at / b.weight, 0.0f, 1.0f) : 1.0f;
    const auto wrap = [](float d) { return d - 360.0f * std::floor((d + 180.0f) / 360.0f); };
    x = a.x + (b.x - a.x) * t;
    y = a.y + (b.y - a.y) * t;
    z = a.z + (b.z - a.z) * t;
    yaw = a.yaw + wrap(b.yaw - a.yaw) * t;
    pitch = a.pitch + wrap(b.pitch - a.pitch) * t;
    if (total <= 0.0f) cartTick = 3;
    return true;
}

}  // namespace falcon::net
