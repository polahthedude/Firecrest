// Splitscreen: the second player of a world played here, on the Wii: + on the second Remote joins.
//
// GameSession's members are one player's. What belongs to a player (seatOf) is there twice: the player who is being ticked, clicks or is drawn sits
// in the members, the other one waits in other_. While a Seated lives the asked-for one sits there, so all the code that says player_, inventory_ or
// vitals_ works for either. With one player nothing is ever swapped.
//
// ponytail: portals, statistics and advancements know the first player only; the second goes through dimensions with the first and comes back from
// death beside them. What comes by itself round one player (spawners, vaults, sculk, trial chambers) looks at the first.
#include "falcon/game/game_session.hpp"

#include "falcon/util/log.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <tuple>

namespace falcon {

namespace {
NbtTag real(double value) {
    NbtTag t;
    t.type = NbtTag::Type::Float, t.real = value;
    return t;
}
template <class... T>
std::tuple<T...> copyOf(const std::tuple<T&...>& refs) { return refs; }
template <class Refs, class Values, std::size_t... I>
void swapAll(Refs refs, Values& values, std::index_sequence<I...>) {
    using std::swap;
    (swap(std::get<I>(refs), std::get<I>(values)), ...);
}
}  // namespace

struct GameSession::SeatOf {
    // (these three first: otherPlayer, otherDead and otherMount read them)
    static auto refs(GameSession& s) {
        return std::tuple_cat(
            std::tie(s.player_, s.dead_, s.mount_, s.inventory_, s.equipment_, s.highlight_, s.vitals_, s.effects_, s.absorption_, s.enderChest_, s.hand_.motion(), s.tagView_),
            // fighting and using
            std::tie(s.shieldTicks_, s.shieldOffhand_, s.pearlCooldown_, s.windCooldown_, s.hornCooldown_, s.shieldCooldown_, s.attackItem_, s.sinceAttack_, s.hook_, s.tridentTicks_,
                     s.riptideTicks_, s.spearStabbed_, s.spearCharge_, s.tridentOffhand_, s.crossbowTicks_, s.crossbowOffhand_, s.bowOffhand_, s.bowTicks_, s.usingItem_, s.usingSpyglass_,
                     s.useTicksLeft_, s.useDuration_, s.usedSlot_, s.offhandPass_, s.useActs_, s.useHeld_, s.brushTicks_, s.smashing_, s.itemCooldowns_, s.glideTicks_),
            // the buttons
            std::tie(s.scrollAccumulator_, s.attackRawO_, s.useRawO_, s.attackLatched_, s.useLatched_, s.sneakLatched_, s.sprintLatched_, s.attackStale_, s.useStale_, s.target_, s.breakCooldown_,
                     s.placeCooldown_, s.digPos_, s.digFace_, s.digProgress_, s.digTicks_, s.digDelay_, s.digHeld_, s.digItem_, s.digClock_),
            // health
            std::tie(s.invulnerableTime_, s.hurtTime_, s.lastHurt_, s.hurtDirection_, s.airSupply_, s.regenTimer_, s.exhaustion_, s.deathRequested_, s.healthBlinkTime_, s.lastHealthShown_,
                     s.displayHealth_, s.lastHealthMillis_, s.burnTicks_, s.frozenTicks_, s.vignette_, s.totemTicks_, s.totemShown_, s.deathMessage_, s.hurtCause_, s.hurtByMob_,
                     s.fellFrom_, s.nausea_, s.playerHurtBy_, s.playerHurtAt_, s.poppedBubble_, s.levelUpAt_, s.ticksSinceRest_, s.lastDeath_, s.lastDeathDimension_),
            // the body and the eyes
            std::tie(s.perspective_, s.stepClock_, s.wasInWater_, s.fovModifier_, s.fovModifierO_, s.walkPosition_, s.walkSpeed_, s.walkSpeedOld_, s.elytraX_, s.elytraY_, s.elytraZ_, s.elytraXO_,
                     s.elytraYO_, s.elytraZO_, s.cloak_, s.swimAmount_, s.swimAmountOld_, s.bodyYaw_, s.bodyYawOld_, s.waterVisionTicks_, s.bubbleColumnIn_, s.camera_, s.pinnedPose_, s.portalOverlay_,
                     s.portalOverlayO_),
            // where they sit and lie, and where they fell from
            std::tie(s.mountForward_, s.mountStrafe_, s.mountJump_, s.ridingJump_, s.sleepTicks_, s.sleepBed_, s.bedSpawn_, s.anchorSpawn_, s.anchorDue_, s.fallFrom_, s.levitateFrom_,
                     s.lavaRideFrom_, s.netherFrom_, s.statPosition_, s.statPositionKnown_),
            // what hurt them, a bundle shaken out, the crystals they step on, and the bar under their hearts
            std::tie(s.combat_, s.hurtWho_, s.hurtWith_, s.bundleTicks_, s.crystalStepAt_, s.crystalIntensity_, s.progressSeen_, s.progressAt_, s.locatorShown_, s.figureUntil_));
    }
};
struct GameSession::Seat {
    decltype(copyOf(SeatOf::refs(std::declval<GameSession&>()))) values;
};

// Before the save is read: the members are a new player's then, and a copy of them is the second one's.
void GameSession::makeSecondSeat() {
#ifdef __3DS__
    return;  // (one player holds it)
#endif
    if (remote_) return;
    other_ = std::make_shared<Seat>(Seat{copyOf(SeatOf::refs(*this))});
}

void GameSession::changeSeats() {
    const auto refs = SeatOf::refs(*this);
    swapAll(refs, other_->values, std::make_index_sequence<std::tuple_size_v<std::remove_const_t<decltype(refs)>>>());
    std::swap(aimX, secondPad.aimX), std::swap(aimY, secondPad.aimY), std::swap(freeAim, secondPad.freeAim);
    seat_ = 1 - seat_;
    if (mobSim_) mobSim_->seat = seat_;  // (whose blow, shot or hand it is)
}

std::string GameSession::seatName() const { return seat_ == 0 ? services_.playerName : kSecondName; }

const Player* GameSession::otherPlayer() const { return joined_ ? &std::get<0>(other_->values) : nullptr; }

std::array<int, 2> GameSession::viewSize(int width, int height) const {
    return {width, joined_ ? height / 2 : height};
}

bool GameSession::otherDead() const {
    return joined_ && std::get<1>(other_->values);
}

int GameSession::otherMount() const { return joined_ ? std::get<2>(other_->values) : 0; }

// The room a new block or body wants is one of the players'.
bool GameSession::inPlayers(const Aabb& room) const {
    return room.intersects(player_.boundingBox()) || (joined_ && room.intersects(otherPlayer()->boundingBox()));
}

// The second player's seat: beside the first.
void GameSession::placeBesideOther() {
    const Player& first = *otherPlayer();
    double x = first.x, z = first.z;
    for (const auto& [dx, dz] : {std::array<double, 2>{1.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {0.0, -1.0}}) {
        if (Player::collides(renderer_.level(), first.x + dx, first.y, first.z + dz)) continue;
        x += dx, z += dz;
        break;
    }
    player_.setPosition(x, first.y, z);
    player_.yaw = player_.yawO = first.yaw;
    player_.pitch = player_.pitchO = 0.0f;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    player_.lastFallDamage = 0;
    player_.flying = first.flying;
    stepClock_ = StepClock();
    secondDimension_ = dimension_;
}

void GameSession::joinSecond() {
    if (joined_ || !other_ || !ready_ || dead_) return;
    if (!renderer_.setSecondCamera(camera())) {
        falcon::log::line("no room for the second player\n");
        addChatMessage("There is not enough memory for a second player.");
        return;
    }
    joined_ = splitHalves = true;
    const Seated second(*this, 1);
    secondFromNbt(second_);
    placeBesideOther();
    if (const char* gift = std::getenv("FALCON_TEST_GIVE2")) (void)giveItem(gift);  // (a test aid: as --give, for the second player)
    int held = 0;
    for (int slot = 0; slot < Inventory::kSize; ++slot) held += inventory_.item(slot).isEmpty() ? 0 : inventory_.item(slot).count;
    falcon::log::line("the second player joined at %.1f %.1f %.1f, %s: health %.1f, %d items\n", player_.x, player_.y, player_.z,
                      second_.type == NbtTag::Type::Compound ? "back" : "new", static_cast<double>(vitals_.health), held);
}

void GameSession::leaveSecond() {
    if (!joined_) return;
    {
        const Seated second(*this, 1);
        if (hook_) (void)retrieveHook();
        if (mount_ != 0) dismount();
        second_ = secondToNbt();
    }
    joined_ = false;
    splitHalves = false;
    renderer_.clearSecondCamera();
    falcon::log::line("the second player left\n");
}

// Once a frame: their controller joins (+) and leaves (switched off for three seconds), and what it presses.
void GameSession::pumpSecond(double dt, bool active) {
    if (!other_) return;
    static const bool testJoin = std::getenv("FALCON_TEST_JOIN") != nullptr;  // (a test aid: joins with no controller, and stays)
    if (testJoin && !joined_) joinSecond();
    secondGone_ = secondPad.present ? 0.0 : secondGone_ + dt;
    if (joined_ && secondGone_ > 3.0 && !testJoin) leaveSecond();
    std::vector<int> pressed = std::exchange(secondPad.pressed, {});
    const int wheel = std::exchange(secondPad.wheel, 0);
    if (!active) return;
    for (const int key : pressed) {
        if (!joined_) {
            if (key == 256) joinSecond();  // (+)
            continue;
        }
        if (key == 256 || ((key == 69 || key == 67) && !std::get<0>(other_->values).spectator)) secondKey_ = key;  // (a screen: consumeSecondKey)
        else {
            const Seated second(*this, 1);
            if (!dead_) onKey(key);
        }
    }
    if (joined_ && wheel != 0) {
        const Seated second(*this, 1);
        onScroll(wheel);
    }
}

int GameSession::consumeSecondKey() {
    const int key = std::exchange(secondKey_, 0);
    const bool opened = std::exchange(secondOpened_, false);
    if (!joined_ || seat_ != 0 || (key == 0 && !opened)) return 0;
    secondPad.menu = secondOpening_ = true;  // (their Remote points in it)
    if (key != 256) changeSeats();  // (it is about their things: they sit in the members until play goes on)
    return opened ? 0 : key;
}

// The second player's part of a game tick.
void GameSession::tickSecond(const PlayerInput& input) {
    if (!joined_) return;
    const Seated second(*this, 1);
    player_.canFly = info_.gameType == 1 || info_.gameType == 3;
    if (!player_.canFly) player_.flying = false;
    player_.spectator = info_.gameType == 3;
    inventory_.infiniteMaterials = info_.gameType == 1;
    if (secondDimension_ != dimension_) mount_ = 0, sleepTicks_ = -1, placeBesideOther();  // (the first took a portal)
    secondDeadTicks_ = dead_ ? secondDeadTicks_ + 1 : 0;
    if (dead_ && secondDeadTicks_ > 20 && (input.jump || gameRuleOn("immediate_respawn"))) {
        freshBody();
        sleepTicks_ = -1;
        placeBesideOther();
    }
    if (!renderer_.level().isLoaded(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)))) {  // (they outran the world: held at its edge)
        player_.xo = player_.x, player_.yo = player_.y, player_.zo = player_.z;
        return;
    }
    tickPlayerOnce(dead_ ? PlayerInput{} : input);
    if (!dead_) tickEffects();
    if (player_.y < (dimension_ == 0 ? static_cast<double>(kMinY) : 0.0) - 64.0) hurt(4.0f, false, true, DamageKind::Void);
}

// Their look and clicks, once a frame after the first player's.
void GameSession::interactSecond(double dt, bool active) {
    if (!joined_) return;
    const bool taken = containerOpenRequested_ || signEdit_ || lectern_ || bookEdit_ || bookRead_;  // (the first player has just opened something)
    const Seated second(*this, 1);
    applyLook(active);
    const Aimed aimed(player_, aimLook());
    interact(dt, active && !dead_ && !taken);
    if (!taken && (containerOpenRequested_ || signEdit_ || lectern_ || bookEdit_ || bookRead_)) secondOpened_ = true;
}

// Saved beside the weather, as Falcon's other things without a place in the game's own files.
NbtTag GameSession::secondToNbt() const {
    using Type = NbtTag::Type;
    NbtTag t = NbtTag::compound();
    const auto items = [](const auto& from, int size) {
        std::vector<NbtTag> out;
        for (int slot = 0; slot < size; ++slot) {
            const ItemStack& stack = const_cast<std::remove_const_t<std::remove_reference_t<decltype(from)>>&>(from).item(slot);
            if (stack.isEmpty()) continue;
            NbtTag one = stackToNbt(stack);
            one.put("Slot", NbtTag::ofInteger(Type::Int, slot));
            out.push_back(std::move(one));
        }
        return out;
    };
    if (auto all = items(inventory_, Inventory::kSize); !all.empty()) t.put("Inventory", NbtTag::ofList(std::move(all)));
    if (auto all = items(enderChest_, enderChest_.size()); !all.empty()) t.put("EnderItems", NbtTag::ofList(std::move(all)));
    t.put("SelectedItemSlot", NbtTag::ofInteger(Type::Int, inventory_.selected));
    t.put("Health", real(static_cast<double>(dead_ ? vitals_.maxHealth : vitals_.health)));
    t.put("foodLevel", NbtTag::ofInteger(Type::Int, dead_ ? 20 : vitals_.food));
    t.put("foodSaturationLevel", real(static_cast<double>(vitals_.saturation)));
    t.put("XpLevel", NbtTag::ofInteger(Type::Int, vitals_.level));
    t.put("XpP", real(static_cast<double>(vitals_.progress)));
    if (!dead_) t.put("Effects", effects_.toNbt());
    return t;
}

void GameSession::secondFromNbt(const NbtTag& t) {
    if (t.type != NbtTag::Type::Compound) return;  // (new to this world)
    const auto items = [&t](const char* name, auto& to, int size) {
        for (int slot = 0; slot < size; ++slot) to.item(slot) = ItemStack();
        const NbtTag* list = t.get(name);
        if (list == nullptr) return;
        for (const NbtTag& one : list->items) {
            if (const int slot = static_cast<int>(one.getInt("Slot", -1)); slot >= 0 && slot < size) to.item(slot) = stackFromNbt(one);
        }
    };
    items("Inventory", inventory_, Inventory::kSize);
    items("EnderItems", enderChest_, enderChest_.size());
    inventory_.setSelected(static_cast<int>(t.getInt("SelectedItemSlot")));
    if (const NbtTag* effects = t.get("Effects")) effects_.fromNbt(*effects);
    refreshMaxHealth();
    vitals_.health = std::clamp(static_cast<float>(t.getDouble("Health", 20.0)), 1.0f, vitals_.maxHealth);
    vitals_.food = static_cast<int>(t.getInt("foodLevel", 20));
    vitals_.saturation = static_cast<float>(t.getDouble("foodSaturationLevel", 5.0));
    vitals_.level = static_cast<int>(t.getInt("XpLevel"));
    vitals_.progress = static_cast<float>(t.getDouble("XpP"));
    lastHealthShown_ = displayHealth_ = static_cast<int>(std::ceil(vitals_.health));
    dead_ = false;
}

}  // namespace falcon
