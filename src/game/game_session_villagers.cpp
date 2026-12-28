// Villagers played here: the trades window (MerchantMenu and its MerchantContainer, Villager.notifyTrade / rewardTradeXp), the job site a
// villager without a profession takes, levelling up, and restocking.

#include "falcon/assets/data_packs.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/util/log.hpp"

#include <fstream>
#include <filesystem>
#include <algorithm>
#include <nlohmann/json.hpp>
#include <cmath>
#include <set>

namespace falcon {

// The trade data, read when first wanted; its sets draw from the world's random sequences (seeded by the world's seed).
void GameSession::ensureVillagerTrades() {
    if (villagerTrades_) return;
    villagerTrades_ = std::make_unique<VillagerTrades>(dataRoot_, info_.tradeRebalance ? dataRoot_ / "data" / "minecraft" / "datapacks" / "trade_rebalance" : std::filesystem::path());
    villagerTrades_->exploreMap = [this](ItemStack& s, const nlohmann::json& j) { return exploreMap(s, j); };
    randomSequences_.setWorldSeed(info_.seed);  // (idempotent: the world's seed is set when the world starts too)
    villagerTrades_->sequences = &randomSequences_;
}

namespace {
std::string stripNs(std::string s) { return s.rfind("minecraft:", 0) == 0 ? s.substr(10) : s; }
}  // namespace

void GameSession::setUpVillager(Mob& m, std::string profession, int level, const std::string& variant) {
    if (profession == "none") profession.clear();
    m.profession = profession;
    m.variant = variant.empty() ? "plains" : variant;
    m.villagerLevel = std::clamp(level, 1, 5);
    m.trades.clear();
    if (profession.empty() || profession == "nitwit") return;
    ensureVillagerTrades();
    exploreOrigin_ = {static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z))};  // (the trade's loot origin)
    for (int l = 1; l <= m.villagerLevel; ++l) {
        for (net::TradeOffer& o : villagerTrades_->offers(profession, l, m.variant, rng_)) m.trades.push_back(std::move(o));
    }
}

// StructureTemplate.addEntitiesToWorld for the mobs Falcon has (a village's villagers, cats and animals). They stay (persistent). Each is put
// there once: a chunk made again (Falcon keeps only the edits) does not bring them, or a mineshaft's chest minecart, back (Mobs::placeOnce).
void GameSession::spawnStructureEntity(const NbtTag& nbt, int x, int y, int z) {
    std::string id = stripNs(nbt.getString("id"));
    if (id == "cushion") id = stripNs(nbt.getString("color", "white")) + "_cushion";  // (an abandoned camp's; a species for each colour here)
    if (id == "item_frame") {  // (an End ship's elytra; a ship explored before frames were kept gets its own the next time its chunk is made)
        const auto item = itemRegistry().find(nbt.getString("Item"));
        if (!mobSim_ || !item || !mobSim_->placeOnce(x, y, z)) return;
        frames_.push_back({{x, y, z}, static_cast<int>(nbt.getInt("face")), false, ItemStack(*item, 1), 0, dimension_});
        log::line("item frame: %s at %d %d %d\n", nbt.getString("Item").c_str(), x, y, z);
        return;
    }
    if (!mobSim_ || mobSpecies(id) == nullptr) return;
    if (!mobSim_->placeOnce(x, y, z)) return;
    for (const Mob& other : mobSim_->mobs()) {  // (a world saved before the record was kept: one of its kind still standing there counts)
        if (other.species->id == id && std::abs(other.x - (x + 0.5)) < 2.0 && std::abs(other.y - y) < 2.0 && std::abs(other.z - (z + 0.5)) < 2.0) return;
    }
    // (only its block is kept: a cushion lies on what fills that one, a dirt path's 15/16, or on the block under it)
    double feet = y;
    if ((mobSpecies(id)->traits & kMobCushion) != 0) {
        for (const Aabb& box : collisionShapes().boxes(renderer_.level().block(x, y, z))) feet = std::max(feet, y + box.maxY);
    }
    Mob* m = mobSim_->spawn(id, x + 0.5, feet, z + 0.5, true);
    if (m == nullptr) return;
    m->yaw = m->yawo = randomFloat() * 360.0f - 180.0f;
    if (const std::string table = nbt.getString("LootTable"); !table.empty() && m->cartItems && loot_) {  // (a mineshaft's chest minecart)
        const std::array<int, 3> at = {static_cast<int>(std::floor(m->x)), static_cast<int>(std::floor(m->y)), static_cast<int>(std::floor(m->z))};
        const std::vector<ItemStack> items = loot_->containerLoot(table, m->cartItems->size(), rng_, &at);
        for (int i = 0; i < static_cast<int>(items.size()); ++i) m->cartItems->setItem(i, items[static_cast<std::size_t>(i)]);
    }
    if (const int age = static_cast<int>(nbt.getInt("Age")); age < 0) {
        m->growth = age;
        m->fitSize();
    }
    if (const NbtTag* data = nbt.get("VillagerData")) setUpVillager(*m, stripNs(data->getString("profession")), static_cast<int>(data->getInt("level", 1)), stripNs(data->getString("type")));
}

void GameSession::openTrades(int mobId) {
    Mob* v = mobSim_ ? mobSim_->find(mobId) : nullptr;
    if (v == nullptr) return;
    closeTrades();
    tradingWith_ = mobId;
    v->trading = true;
    selectedTrade_ = tradeOffer_ = -1;
    for (int i = 0; i < 3; ++i) tradeSlots_.item(i) = ItemStack();
    tradeSlots_.onChanged = [this] { updateTradeResult(); };
    const bool villager = std::string_view(v->species->id) == "villager";
    addStat("custom/talked_to_villager");
    openLocalMenu(RemoteMenuKind::Merchant, 0, &tradeSlots_, false,
                  services_.language.get(villager ? "entity.minecraft.villager." + v->profession : "entity.minecraft." + std::string(v->species->id)), StorageKind::None, nullptr);
    if (villager) villagerSpecialPrices(v->trades, gossipReputation(v->gossip), effects_.level("hero_of_the_village"));  // (Villager.startTrading)
    RemoteMenu& menu = *remoteMenu_;
    menu.offers = v->trades;
    menu.traderLevel = v->villagerLevel;
    menu.traderXp = v->villagerXp;
    menu.showProgress = villager;  // (a wandering trader has no levels)
    menu.onSelectTrade = [this](int index) { selectTrade(index); };
    menu.onOutputTaken = [this] { takeTrade(); };
    menu.onRemoved = [this, base = std::move(menu.onRemoved)] {
        closeTrades();
        if (base) base();
    };
    v->vx = v->vz = 0.0;
    v->moveSpeed = 0.0f;
}

// MerchantMenu.tryMoveItems: what is in the payment slots goes back, then what the chosen offer costs comes from the inventory.
void GameSession::selectTrade(int index) {
    Mob* v = mobSim_ ? mobSim_->find(tradingWith_) : nullptr;
    if (v == nullptr || index < 0 || index >= static_cast<int>(v->trades.size())) return;
    selectedTrade_ = index;
    const net::TradeOffer& o = v->trades[static_cast<std::size_t>(index)];
    for (int s = 0; s < 2; ++s) {
        ItemStack back = tradeSlots_.item(s);
        if (back.isEmpty()) continue;
        tradeSlots_.item(s) = ItemStack();
        if (!inventory_.add(back) || !back.isEmpty()) tradeSlots_.item(s) = back;
    }
    for (int s = 0; s < 2; ++s) {
        const ItemStack& cost = s == 0 ? o.costA : o.costB;
        ItemStack& slot = tradeSlots_.item(s);
        if (cost.isEmpty() || (!slot.isEmpty() && slot.item != cost.item)) continue;
        for (int i = 0; i < 36; ++i) {
            ItemStack& have = inventory_.item(i);
            if (have.isEmpty() || have.item != cost.item || !have.components.empty()) continue;
            if (slot.isEmpty()) slot = ItemStack(cost.item, 0);
            const int moved = std::min(have.count, slot.maxStackSize() - slot.count);
            slot.grow(moved);
            have.shrink(moved);
            if (have.isEmpty()) have = ItemStack();
            if (slot.count >= slot.maxStackSize()) break;
        }
        if (slot.count <= 0) slot = ItemStack();
    }
    updateTradeResult();
}

void GameSession::updateTradeResult() {
    Mob* v = mobSim_ ? mobSim_->find(tradingWith_) : nullptr;
    if (v == nullptr) return;
    tradeOffer_ = merchantOfferFor(v->trades, tradeSlots_.item(0), tradeSlots_.item(1), selectedTrade_);
    const bool ok = tradeOffer_ >= 0 && !v->trades[static_cast<std::size_t>(tradeOffer_)].outOfStock;
    tradeSlots_.item(2) = ok ? v->trades[static_cast<std::size_t>(tradeOffer_)].result : ItemStack();  // (not setChanged: no loop)
    if (tradeSlots_.item(0).isEmpty() && tradeSlots_.item(1).isEmpty()) return;
    if (v->ambientTimer <= 20 - 120) return;  // (AbstractVillager.notifyTradeUpdated: a yes or a no to what is paid, a second apart at least)
    v->ambientTimer = -120;
    mobSim_->say(*v, tradeSlots_.item(2).isEmpty() ? "no" : "yes");
}

// MerchantResultSlot.onTake: the payment goes, the offer is used once, and Villager.rewardTradeXp.
void GameSession::takeTrade() {
    Mob* v = mobSim_ ? mobSim_->find(tradingWith_) : nullptr;
    if (v == nullptr || tradeOffer_ < 0 || tradeOffer_ >= static_cast<int>(v->trades.size())) return;
    net::TradeOffer& o = v->trades[static_cast<std::size_t>(tradeOffer_)];
    ItemStack& a = tradeSlots_.item(0);
    ItemStack& b = tradeSlots_.item(1);
    const bool inOrder = merchantSatisfied(o, a, b);
    (inOrder ? a : b).shrink(merchantCostA(o).count);
    advancementEvent("villager_trade");
    addStat("custom/traded_with_villager");
    if (!o.costB.isEmpty()) (inOrder ? b : a).shrink(o.costB.count);
    for (ItemStack* s : {&a, &b}) {
        if (s->count <= 0) *s = ItemStack();
    }
    ++o.uses;
    o.outOfStock = o.uses >= o.maxUses;
    int xp = 3 + static_cast<int>(rng_() % 4u);
    if (std::string_view(v->species->id) == "villager") {
        gossipAdd(v->gossip, kGossipTrading, 2);  // (Villager.notifyTrade: the TRADE reputation event)
        v->villagerXp += o.xp;
        if (v->villagerLevel < 5 && v->villagerXp >= VillagerTrades::xpToLevelUp(v->villagerLevel)) xp += 5;  // (it will level up)
    }
    orbs_.award(v->x, v->y + 0.5, v->z, xp);
    const std::array<double, 3> at = {v->x, v->eyeY(), v->z};
    v->ambientTimer = -120;  // (AbstractVillager.notifyTrade: quiet for a while; only a trade taken with one click is said yes to, MerchantMenu.playTradeSound)
    if (remoteMenu_ && remoteMenu_->quickTaking)
        playWorldSound(std::string_view(v->species->id) == "villager" ? "entity.villager.yes" : "entity.wandering_trader.yes", SoundSource::Neutral, 1.0f, 1.0f, &at);
    if (remoteMenu_ && remoteMenu_->kind() == RemoteMenuKind::Merchant) {
        remoteMenu_->offers = v->trades;
        remoteMenu_->traderXp = v->villagerXp;
    }
    updateTradeResult();
}

// MerchantMenu.removed: the payment goes back to the player. Villager.increaseMerchantCareer once the player has stopped trading (ponytail:
// at once, not 40 ticks later): the next level's offers.
void GameSession::closeTrades() {
    if (tradingWith_ == 0) return;
    for (int s = 0; s < 2; ++s) {
        ItemStack back = tradeSlots_.item(s);
        tradeSlots_.item(s) = ItemStack();
        if (!back.isEmpty() && (!inventory_.add(back) || !back.isEmpty())) dropFromPlayer(back, false);
    }
    tradeSlots_.item(2) = ItemStack();
    tradeSlots_.onChanged = nullptr;
    if (Mob* v = mobSim_ ? mobSim_->find(tradingWith_) : nullptr) {
        v->trading = false;
        for (net::TradeOffer& o : v->trades) o.specialPriceDiff = 0;  // (Villager.resetSpecialPrices)
        while (v->villagerLevel < 5 && v->villagerXp >= VillagerTrades::xpToLevelUp(v->villagerLevel)) {
            ++v->villagerLevel;
            exploreOrigin_ = {static_cast<int>(std::floor(v->x)), static_cast<int>(std::floor(v->y)), static_cast<int>(std::floor(v->z))};
            ensureVillagerTrades();
            for (net::TradeOffer& o : villagerTrades_->offers(v->profession, v->villagerLevel, v->variant, rng_)) v->trades.push_back(std::move(o));
            const std::array<double, 3> at = {v->x, v->eyeY(), v->z};
            playWorldSound("entity.villager.celebrate", SoundSource::Neutral, 1.0f, 1.0f, &at);
        }
    }
    tradingWith_ = 0;
}

// Villager.playWorkSound, shouldRestock and restock: at its site a villager whose offers were used fills them up again, twice a day at most and
// two minutes apart.
void GameSession::villagerWorks(Mob& m) {
    if (!m.profession.empty()) {
        const std::array<double, 3> at = {m.x, m.eyeY(), m.z};
        playWorldSound("entity.villager.work_" + m.profession, SoundSource::Neutral, 1.0f, 1.0f, &at);
    }
    if (m.lastRestock > 0 && (gameTime_ > m.lastRestock + 12000 || (dayTime_ - (gameTime_ - m.lastRestock)) / 24000 < dayTime_ / 24000)) m.restocksToday = 0;
    if (m.restocksToday > 0 && (m.restocksToday >= 2 || gameTime_ <= m.lastRestock + 2400)) return;
    if (std::none_of(m.trades.begin(), m.trades.end(), [](const net::TradeOffer& o) { return o.uses > 0; })) return;
    for (net::TradeOffer& o : m.trades) restockOffer(o);
    m.lastRestock = gameTime_;
    ++m.restocksToday;
}

// The job site (AcquirePoi / ValidateNearbyPoi, simplified: a look around every five seconds).
void GameSession::tickVillagers() {
    if (!mobSim_) return;
    tickWanderingTrader();
    tickCats();
    tickPhantoms();
    tickInhabited();
    tickPatrols();
    tickSiege();
    tickRaid();
    ++villagerTicks_;
    const bool look = villagerTicks_ % 100 == 0;
    if (!look) return;
    const Level& level = renderer_.level();
    std::set<std::array<int, 3>> taken;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.jobSite) taken.insert(*m.jobSite);
        if (m.jobCandidate) taken.insert(*m.jobCandidate);
    }
    for (Mob& m : mobSim_->mobs()) {
        if (m.dead() || m.species->id != std::string("villager")) continue;
        // Its bed (AcquirePoi HOME: one no other villager has) and the bell (MEETING_POINT); a bed broken is forgotten (ValidateNearbyPoi).
        const int vx = static_cast<int>(std::floor(m.x)), vy = static_cast<int>(std::floor(m.y)), vz = static_cast<int>(std::floor(m.z));
        if (m.home && level.isLoaded((*m.home)[0], (*m.home)[2]) && !registry_->type(level.block((*m.home)[0], (*m.home)[1], (*m.home)[2])).name.ends_with("_bed")) {
            m.home.reset();
            m.sleeping = false;
        }
        if (!m.home) m.home = freeVillagerBed(vx, vy, vz);
        if (m.meetingPoint && level.isLoaded((*m.meetingPoint)[0], (*m.meetingPoint)[2]) && registry_->type(level.block((*m.meetingPoint)[0], (*m.meetingPoint)[1], (*m.meetingPoint)[2])).name != "bell") m.meetingPoint.reset();
        if (!m.meetingPoint) m.meetingPoint = nearestVillageBlock(vx, vy, vz, [this](int, int, int, Block b) { return registry_->type(b).name == "bell"; });
        if (!m.profession.empty() && m.profession != "nitwit" && m.trades.empty()) setUpVillager(m, m.profession, m.villagerLevel, m.variant);  // (a cured zombie villager's first offers)
        if (m.id == tradingWith_ || m.growth < 0 || m.profession == "nitwit") continue;
        if (m.jobSite) {
            const auto& p = *m.jobSite;
            if (!level.isLoaded(p[0], p[2])) continue;
            if (VillagerTrades::professionOfJobSite(registry_->type(level.block(p[0], p[1], p[2])).name) == m.profession) continue;
            m.jobSite.reset();  // the site is gone: one that never traded loses its profession too
            taken.erase(p);
            if (m.villagerXp == 0 && m.villagerLevel == 1) {
                m.profession.clear();
                m.trades.clear();
            }
        }
        // AcquirePoi (POTENTIAL_JOB_SITE) and AssignProfessionFromJobSite: a free site is only claimed once it has walked within 2 of it;
        // one it has not reached in a minute (or that is gone or taken) is let go.
        if (!m.jobSite && m.jobCandidate) {
            const auto p = *m.jobCandidate;
            const std::string profession = level.isLoaded(p[0], p[2]) ? VillagerTrades::professionOfJobSite(registry_->type(level.block(p[0], p[1], p[2])).name) : std::string();
            m.jobCandidateTicks += 100;
            const double ex = p[0] + 0.5 - m.x, ey = p[1] + 0.5 - m.y, ez = p[2] + 0.5 - m.z;
            if (profession.empty() || (!m.profession.empty() && profession != m.profession) || m.jobCandidateTicks > 1200) {
                m.jobCandidate.reset();
            } else if (ex * ex + ey * ey + ez * ez <= 2.5 * 2.5) {
                m.jobSite = p;
                m.jobCandidate.reset();
                if (m.profession.empty()) setUpVillager(m, profession, 1, m.variant);
                const std::array<double, 3> at = {p[0] + 0.5, p[1] + 0.5, p[2] + 0.5};
                playWorldSound("entity.villager.work_" + profession, SoundSource::Neutral, 1.0f, 1.0f, &at);
            }
            continue;
        }
        const int bx = static_cast<int>(std::floor(m.x)), by = static_cast<int>(std::floor(m.y)), bz = static_cast<int>(std::floor(m.z));
        for (int dy = -4; dy <= 4 && !m.jobSite && !m.jobCandidate; ++dy) {
            for (int dz = -8; dz <= 8 && !m.jobSite && !m.jobCandidate; ++dz) {
                for (int dx = -8; dx <= 8 && !m.jobSite && !m.jobCandidate; ++dx) {
                    const std::array<int, 3> p = {bx + dx, by + dy, bz + dz};
                    if (!level.isLoaded(p[0], p[2]) || taken.count(p) != 0) continue;
                    const std::string profession = VillagerTrades::professionOfJobSite(registry_->type(level.block(p[0], p[1], p[2])).name);
                    if (profession.empty() || (!m.profession.empty() && profession != m.profession)) continue;
                    m.jobCandidate = p;  // (walked to first: claimed above once it is there)
                    m.jobCandidateTicks = 0;
                    taken.insert(p);
                }
            }
        }
    }
}

bool GameSession::isPoiBlock(Block b) const {
    const std::string& name = registry_->type(b).name;
    return name.ends_with("_bed") || name == "bell" || !VillagerTrades::professionOfJobSite(name).empty();
}

const std::vector<std::array<int, 3>>* GameSession::poisInChunk(int cx, int cz) const {
    if (const auto it = poiIndex_.find({cx, cz}); it != poiIndex_.end()) return &it->second;
    const Chunk* chunk = renderer_.level().chunk(ChunkPos{cx, cz});
    if (chunk == nullptr) return nullptr;
    std::vector<std::array<int, 3>> found;
    for (int s = 0; s < kSectionCount; ++s) {
        const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
        if (!section) continue;
        if (section->isUniform()) {
            if (!isPoiBlock(section->uniform)) continue;
        } else if (!section->palette.empty()) {
            bool any = false;
            for (const Block b : section->palette) any = any || isPoiBlock(b);
            if (!any) continue;
        }
        for (int i = 0; i < kSectionVolume; ++i) {
            if (isPoiBlock(section->atIndex(i))) found.push_back({cx * 16 + (i & 15), kMinY + s * 16 + (i >> 8), cz * 16 + ((i >> 4) & 15)});
        }
    }
    return &(poiIndex_[{cx, cz}] = std::move(found));
}

// PoiManager.findClosest: the nearest point of interest within 48 blocks (a sphere) that `wanted` takes, from the chunks' lists.
std::optional<std::array<int, 3>> GameSession::nearestVillageBlock(int x, int y, int z, const std::function<bool(int, int, int, Block)>& wanted) const {
    const Level& level = renderer_.level();
    std::optional<std::array<int, 3>> best;
    long long bestD = 48LL * 48LL + 1;
    for (int cz = chunkOf(z - 48); cz <= chunkOf(z + 48); ++cz) {
        for (int cx = chunkOf(x - 48); cx <= chunkOf(x + 48); ++cx) {
            const std::vector<std::array<int, 3>>* list = poisInChunk(cx, cz);
            if (list == nullptr) continue;
            for (const auto& p : *list) {
                const long long d = static_cast<long long>(p[0] - x) * (p[0] - x) + static_cast<long long>(p[1] - y) * (p[1] - y) + static_cast<long long>(p[2] - z) * (p[2] - z);
                if (d >= bestD) continue;
                if (wanted(p[0], p[1], p[2], level.block(p[0], p[1], p[2]))) bestD = d, best = p;
            }
        }
    }
    return best;
}

std::optional<std::array<int, 3>> GameSession::freeVillagerBed(int x, int y, int z) const {
    std::set<std::array<int, 3>> claimed;
    for (const Mob& m : mobSim_->mobs()) {
        if (m.home && !m.dead()) claimed.insert(*m.home);
    }
    return nearestVillageBlock(x, y, z, [&](int bx, int by, int bz, Block b) {
        return registry_->type(b).name.ends_with("_bed") && registry_->get(b, "part") == "head" && registry_->get(b, "occupied") != "true" && claimed.count({bx, by, bz}) == 0;
    });
}

// WanderingTrader.updateTrades: two of the buying set, five common and two uncommon.
void GameSession::stockWanderingTrader(Mob& t) {
    ensureVillagerTrades();
    for (const char* set : {"wandering_trader/buying", "wandering_trader/common", "wandering_trader/uncommon"}) {
        for (net::TradeOffer& o : villagerTrades_->fromSet(set, "plains", rng_)) t.trades.push_back(std::move(o));
    }
}

// WanderingTraderSpawner (the Overworld): every minute the wait shrinks by a minute; when it is over (20 minutes) a try with the chance
// (25 %, 50 %, 75 %, back to 25 % after a trader came), and a trader with two llamas on the ground within 48 blocks of the player, who
// leaves after 48000 ticks. ponytail: no village bell or point of interest is looked for.
// PhantomSpawner (the Overworld): every one to two minutes, at night (the sky darkened by 5 or more), a player under the open sky at or
// above sea level, if the place is hard enough (local difficulty over a roll of 0..3) and they have not rested for long (a roll of the
// ticks since the last rest past 72000, three days), gets 1 to difficulty + 1 phantoms 20 to 34 blocks over them.
// The rest timer is reset by lying down in a bed (game_session_sleep.cpp) and by dying.
void GameSession::tickPhantoms() {
    if (!dead_ && info_.gameType != 3) ++ticksSinceRest_;
    if (dimension_ != 0 || --phantomTimer_ > 0) return;
    phantomTimer_ += (60 + static_cast<int>(rng_() % 60u)) * 20;
    if (dead_ || info_.gameType == 3 || difficulty_ <= 0 || !gameRuleOn("spawn_phantoms") || !gameRuleOn("spawn_monsters")) return;
    const float dark = (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
    if (dark < 5.0f) return;
    const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
    if (py < 63 || renderer_.surfaceHeight(px, pz) > py) return;
    if (!(mobSim_->effectiveDifficulty(player_.x, player_.z) > randomFloat() * 3.0f)) return;
    if (static_cast<int>(rng_() % static_cast<unsigned>(std::max(1, ticksSinceRest_))) < 72000) return;
    const int y = py + 20 + static_cast<int>(rng_() % 15u);
    const int x = px - 10 + static_cast<int>(rng_() % 21u), z = pz - 10 + static_cast<int>(rng_() % 21u);
    if (!registry_->isAir(renderer_.level().block(x, y, z))) return;
    const int count = 1 + static_cast<int>(rng_() % static_cast<unsigned>(difficulty_ + 1));
    for (int i = 0; i < count; ++i) (void)mobSim_->spawn("phantom", x + 0.5, y, z + 0.5);
}

void GameSession::tickWanderingTrader() {
    if (dimension_ != 0 || --traderTickDelay_ > 0) return;
    traderTickDelay_ = 1200;
    traderSpawnDelay_ -= 1200;
    if (traderSpawnDelay_ > 0) return;
    traderSpawnDelay_ = 24000;
    if (!gameRuleOn("spawn_wandering_traders") || dead_) return;
    const int chance = traderSpawnChance_;
    traderSpawnChance_ = std::clamp(traderSpawnChance_ + 25, 25, 75);
    if (static_cast<int>(rng_() % 100u) > chance) return;
    if (std::any_of(mobSim_->mobs().begin(), mobSim_->mobs().end(), [](const Mob& m) { return !m.dead() && std::string_view(m.species->id) == "wandering_trader"; })) return;
    for (int attempt = 0; attempt < 10; ++attempt) {
        const int x = static_cast<int>(std::floor(player_.x)) + static_cast<int>(rng_() % 97u) - 48;
        const int z = static_cast<int>(std::floor(player_.z)) + static_cast<int>(rng_() % 97u) - 48;
        if (!renderer_.level().isLoaded(x, z)) continue;
        const int y = renderer_.surfaceHeight(x, z);
        const std::string& ground = registry_->type(renderer_.level().block(x, y, z)).name;
        if (ground == "water" || ground == "lava" || !registry_->isAir(renderer_.level().block(x, y + 1, z))) continue;
        Mob* t = mobSim_->spawn("wandering_trader", x + 0.5, y + 1.0, z + 0.5, true);
        if (t == nullptr) return;
        t->despawnDelay = 48000;
        stockWanderingTrader(*t);
        for (int i = 0; i < 2; ++i) {
            const int traderId = t->id;  // (WanderingTraderSpawner.tryToSpawnLlamaFor: two trader llamas, led by the trader)
            if (Mob* llama = mobSim_->spawn("trader_llama", x + 0.5 + (i == 0 ? 1.5 : -1.5), y + 1.0, z + 0.5, true)) {
                llama->despawnDelay = 47999;
                llama->leash = 3;
                llama->leashHolder = traderId;
            }
            t = mobSim_->find(traderId);  // (the list may have moved)
            if (t == nullptr) return;
        }
        traderSpawnChance_ = 25;
        return;
    }
}

// CatSpawner: once a minute a place 8 to 31 blocks off across, at the player's height, with ground to stand on: a cat if five beds or more
// within 48 have their villager and fewer than five cats are about, or in a swamp hut with no cat within 16 (a black one: the variants' rule).
void GameSession::tickCats() {
    if (dimension_ != 0 || dead_ || --catTimer_ > 0) return;
    catTimer_ = 1200;
    if (!gameRuleOn("spawn_mobs")) return;
    const auto off = [this] { return (8 + static_cast<int>(rng_() % 24u)) * (rng_() % 2u == 0 ? -1 : 1); };
    const int x = static_cast<int>(std::floor(player_.x)) + off(), y = static_cast<int>(std::floor(player_.y)), z = static_cast<int>(std::floor(player_.z)) + off();
    const Level& level = renderer_.level();
    if (!level.isLoaded(x, z) || !registry_->state(level.block(x, y - 1, z)).has(kStateFullCollision)) return;
    for (const int up : {0, 1}) {
        const auto s = registry_->state(level.block(x, y + up, z));
        if (s.has(kStateFullCollision) || s.has(kStateLiquid)) return;
    }
    const auto cats = [&](double r) {
        return std::count_if(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&](const Mob& m) {
            return !m.dead() && std::string_view(m.species->id) == "cat" && std::abs(m.x - x) <= r && std::abs(m.y - y) <= 8.0 && std::abs(m.z - z) <= r;
        });
    };
    const auto homes = std::count_if(mobSim_->mobs().begin(), mobSim_->mobs().end(), [&](const Mob& m) {
        return !m.dead() && m.home && std::hypot((*m.home)[0] - x, (*m.home)[1] - y, (*m.home)[2] - z) <= 48.0;
    });
    bool spawns = homes > 4 && cats(48.0) < 5;
    if (homes == 0 && cats(16.0) == 0) {
        if (const WorldPipeline* pipeline = dims_[0].pipeline.get()) {
            const auto near = pipeline->structuresSoonAt(x, y, z).value_or(std::vector<std::pair<std::string, bool>>{});
            for (const auto& [name, inPiece] : near) spawns = spawns || name.find("swamp_hut") != std::string::npos;
        }
    }
    if (spawns && mobSim_->spawn("cat", x + 0.5, y, z + 0.5) != nullptr) log::line("cat: a stray at %d %d %d\n", x, y, z);
}

const std::vector<GameSession::MobVariant>& GameSession::mobVariants(const std::string& kind) {
    if (const auto it = mobVariants_.find(kind); it != mobVariants_.end()) return it->second;
    std::vector<MobVariant> out;
    const std::filesystem::path dir = dataRoot_ / "data" / "minecraft" / (kind + "_variant");
    std::error_code ec;
    for (const std::filesystem::path& file : datapacks::list(dir)) {
        std::istringstream in = datapacks::open(file);
        const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
        if (!j.is_object()) continue;
        const auto asset = [](const std::string& id) { return id.rfind("minecraft:entity/", 0) == 0 ? id.substr(17) : id; };
        MobVariant v;
        v.name = datapacks::idOf(dir, file);
        if (v.name.rfind("minecraft:", 0) == 0) v.name.erase(0, 10);
        if (j.contains("assets") && j["assets"].is_object()) {
            v.wild = asset(j["assets"].value("wild", std::string()));
            v.tame = asset(j["assets"].value("tame", std::string()));
            v.angry = asset(j["assets"].value("angry", std::string()));
        } else {
            v.wild = asset(j.value("asset_id", std::string()));
        }
        v.conditions = j.value("spawn_conditions", nlohmann::json::array());
        out.push_back(std::move(v));
    }
    std::sort(out.begin(), out.end(), [](const MobVariant& a, const MobVariant& b) { return a.name < b.name; });
    return mobVariants_.emplace(kind, std::move(out)).first->second;
}

// SulfurCubeArchetype: the game's files, then those of the world's data packs (one of the same id takes the game's place).
std::vector<CubeKind> GameSession::readCubeKinds() {
    const std::filesystem::path dir = dataRoot_ / "data" / "minecraft" / "sulfur_cube_archetype";
    std::map<std::string, std::filesystem::path> files;
    for (const std::filesystem::path& file : datapacks::list(dir)) files[datapacks::idOf(dir, file)] = file;
    const auto read = [](const std::filesystem::path& file) {
        std::istringstream in = datapacks::open(file);
        return nlohmann::json::parse(in, nullptr, false);
    };
    const auto bare = [](const std::string& id) { return id.starts_with("minecraft:") ? id.substr(10) : id; };
    std::vector<CubeKind> out;
    for (const auto& [id, file] : files) {
        const nlohmann::json j = read(file);
        if (!j.is_object()) continue;
        CubeKind kind;
        const std::function<void(const nlohmann::json&, int)> add = [&](const nlohmann::json& items, int depth) {
            if (items.is_array()) {
                for (const nlohmann::json& i : items) add(i, depth);
            } else if (items.is_object()) {
                add(items.value("id", nlohmann::json()), depth);
            } else if (items.is_string()) {
                const std::string name = items.get<std::string>();
                if (!name.starts_with('#')) return kind.items.push_back(bare(name));
                const std::string tag = bare(name.substr(1));
                kind.items.push_back("#" + tag);
                // (the game's own item tags are looked up by name; one a data pack adds or changes is read here)
                if (depth < 8 && datapacks::active()) {
                    const std::filesystem::path own = dataRoot_ / "data" / "minecraft" / "tags" / "item" / (tag + ".json");
                    if (const nlohmann::json t = read(own); t.is_object()) add(t.value("values", nlohmann::json()), depth + 1);
                }
            }
        };
        add(j.value("items", nlohmann::json()), 0);
        for (const nlohmann::json& a : j.value("attribute_modifiers", nlohmann::json::array())) {
            const std::string attribute = bare(a.value("attribute", std::string()));
            const float amount = a.value("amount", 0.0f);
            if (attribute == "knockback_resistance") kind.resistance += amount;
            else if (attribute == "bounciness") kind.bounce += amount;
            else if (attribute == "friction_modifier") kind.friction += amount;
            else if (attribute == "air_drag_modifier") kind.drag += amount;
        }
        kind.floats = j.value("buoyant", false);
        if (const nlohmann::json k = j.value("knockback_modifiers", nlohmann::json()); k.is_object()) kind.across = k.value("horizontal_power", kind.across), kind.up = k.value("vertical_power", kind.up);
        if (const nlohmann::json s = j.value("sound_settings", nlohmann::json()); s.is_object()) {
            const auto event = [&](const char* key) {  // (a sound event by its id, or written out)
                const nlohmann::json e = s.value(key, nlohmann::json());
                return bare(e.is_string() ? e.get<std::string>() : e.is_object() ? e.value("sound_id", std::string()) : std::string());
            };
            kind.hit = event("hit_sound"), kind.push = event("push_sound");
            kind.quiet = s.value("push_sound_cooldown", 0.0f), kind.least = s.value("push_sound_impulse_threshold", 0.0f);
        }
        if (const nlohmann::json e = j.value("explosion", nlohmann::json()); e.is_object()) kind.blast = e.value("power", 0.0f), kind.fuse = e.value("fuse", 120);
        if (const nlohmann::json c = j.value("contact_damage", nlohmann::json()); c.is_object()) kind.burns = c.value("amount", 0.0f);
        // ponytail: of the enchantment effects a kind may have where it stands, only the game's own one, the ice
        kind.freezes = j.contains("location_based_effects") && j["location_based_effects"].dump().find("frosted_ice") != std::string::npos;
        out.push_back(std::move(kind));
    }
    return out;
}

bool GameSession::biomeInTag(const std::string& biome, const std::string& tag, int depth, const std::string& registry) {
    if (depth > 8) return false;
    const std::string cached = registry + "/" + tag;
    auto it = biomeTags_.find(cached);
    if (it == biomeTags_.end()) {
        std::vector<std::string> values;
        const std::string bare = tag.rfind("minecraft:", 0) == 0 ? tag.substr(10) : tag;
        if (bare.find_first_of("\\.") == std::string::npos) {
            if (std::istringstream in = datapacks::open(datapacks::in(dataRoot_ / "data" / "minecraft" / "tags" / "worldgen" / registry, bare)); in) {
                const nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
                if (j.is_object() && j.contains("values")) {
                    for (const auto& v : j["values"]) values.push_back(v.is_string() ? v.get<std::string>() : v.value("id", std::string()));
                }
            }
        }
        it = biomeTags_.emplace(cached, std::move(values)).first;
    }
    for (const std::string& v : it->second) {
        if (v.rfind('#', 0) == 0 ? biomeInTag(biome, v.substr(1), depth + 1, registry) : v == biome) return true;
    }
    return false;
}

// VariantUtils.selectVariantToSpawn / SpawnContext: the variants whose condition holds there (none: always), the highest priority, one of the ties.
std::string GameSession::pickMobVariant(const std::string& kind, int x, int y, int z) {
    if (kind == "fox") {  // (Fox.finalizeSpawn: snow in #spawns_snow_foxes, red elsewhere)
        return biomeInTag(std::string(biomeNameAt(x, y, z)), "minecraft:spawns_snow_foxes") ? "snow" : "red";
    }
    const auto& all = mobVariants(kind);
    if (all.empty()) return {};
    const std::string biome(biomeNameAt(x, y, z));
    const long long day = static_cast<long long>(dayTime_ / 24000);
    static constexpr float kMoon[8] = {1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};
    const float moon = kMoon[static_cast<std::size_t>(((day % 8) + 8) % 8)];
    std::optional<std::vector<std::pair<std::string, bool>>> structures;  // (asked once, and only if a variant wants one)
    const auto holds = [&](const nlohmann::json& c) {
        const std::string type = c.value("type", std::string());
        if (type == "minecraft:biome") {
            const auto& b = c["biomes"];
            if (b.is_string()) return b.get<std::string>().rfind('#', 0) == 0 ? biomeInTag(biome, b.get<std::string>().substr(1)) : b.get<std::string>() == biome;
            if (b.is_array()) return std::any_of(b.begin(), b.end(), [&](const nlohmann::json& e) { return e.is_string() && e.get<std::string>() == biome; });
            return false;
        }
        if (type == "minecraft:moon_brightness") {
            const auto& r = c["range"];
            return moon >= r.value("min", -1.0f) && moon <= r.value("max", 2.0f);
        }
        if (type == "minecraft:structure") {
            if (!structures) {
                const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
                structures = pipeline ? pipeline->structuresSoonAt(x, y, z).value_or(std::vector<std::pair<std::string, bool>>{}) : std::vector<std::pair<std::string, bool>>{};
            }
            const auto full = [](std::string id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; };
            const auto wanted = c.value("structures", nlohmann::json());
            const auto is = [&](const nlohmann::json& w, const std::string& name, bool inPiece) {
                if (!w.is_string()) return false;
                const std::string s = w.get<std::string>();
                // (cats: a swamp hut within the chunk's reach will do, as before; a pack's variant wants to be inside a piece)
                if (name.find("swamp_hut") == std::string::npos && !inPiece) return false;
                return s.starts_with('#') ? biomeInTag(full(name), s.substr(1), 0, "structure") : full(name) == full(s);
            };
            for (const auto& [name, inPiece] : *structures) {
                if (wanted.is_array() ? std::any_of(wanted.begin(), wanted.end(), [&](const nlohmann::json& w) { return is(w, name, inPiece); }) : is(wanted, name, inPiece)) return true;
            }
            return false;
        }
        return false;
    };
    int best = -1;
    std::vector<const MobVariant*> picks;
    for (const MobVariant& v : all) {
        int priority = -1;
        if (!v.conditions.is_array() || v.conditions.empty()) priority = 0;
        else {
            for (const auto& c : v.conditions) {
                if (!c.contains("condition") || holds(c["condition"])) priority = std::max(priority, c.value("priority", 0));
            }
        }
        if (priority < 0) continue;
        if (priority > best) best = priority, picks.clear();
        if (priority == best) picks.push_back(&v);
    }
    if (picks.empty()) return {};
    return picks[static_cast<std::size_t>(std::uniform_int_distribution<std::size_t>(0, picks.size() - 1)(rng_))]->name;
}

}  // namespace falcon
