#include "falcon/game/game_session.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/world/enchantments.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <cmath>

// GameSession: using an item that takes time (eating and drinking): the use starts with the click and ends when the key is let go, the hotbar slot is changed or the time runs out
// (LivingEntity.startUsingItem / updatingUsingItem / completeUsingItem and the Consumable component, from the 26.3 behaviour).

namespace falcon {

using namespace session;

// Consumable.canConsume: food only when the player is hungry (or the food can always be eaten, or it is creative mode); anything else (a potion, milk) always.
bool GameSession::canConsume(const ItemStack& stack) const {
    if (stack.isEmpty() || !stack.type().consumable) return false;
    if (const auto& food = stack.type().food) return creative() || food->canAlwaysEat || vitals_.food < 20;
    return true;
}

void GameSession::startUsingItem() {
    const ItemStack& held = inventory_.selectedItem();
    if (held.isEmpty() || !held.type().consumable) return;
    const int ticks = static_cast<int>(held.type().consumeSeconds * 20.0f);
    usedSlot_ = offhandPass_ ? Inventory::kOffhand : inventory_.selected;
    useTicksLeft_ = useDuration_ = std::max(ticks, 1);
    usingItem_ = true;
    swingArm();
}

void GameSession::stopUsingItem() {
    usingItem_ = false;
    useTicksLeft_ = 0;
    useDuration_ = 0;
    usedSlot_ = -1;
}

// Consumable.emitParticlesAndSounds: a bite is quiet or loud by chance with a pitch around 1, a sip is quiet with a pitch of 0.9 to 1. (The crumbs that fly from a bite are not drawn.)
void GameSession::emitUseEffects(const ItemType& type) {
    const bool drink = type.consumeAnimation == "drink";
    const float volume = drink ? 0.5f : (randomFloat() < 0.5f ? 0.5f : 1.0f);
    const float pitch = drink ? 0.9f + randomFloat() * 0.1f : 1.0f + (randomFloat() - randomFloat()) * 0.2f;
    playWorldSound(type.consumeSound, SoundSource::Players, volume, pitch);
}

// LivingEntity.updatingUsingItem for the item that is eaten: a bite is heard every fourth tick once the first third is over; when the time is up it is eaten.
void GameSession::tickUsingItem() {
    if (!usingItem_) return;
    ItemStack& held = inventory_.item(usedSlot_);
    if (!useHeld_ || dead_ || info_.gameType == 3 || (usedSlot_ != Inventory::kOffhand && inventory_.selected != usedSlot_) || held.isEmpty() || !held.type().consumable) {
        stopUsingItem();
        return;
    }
    const ItemType& type = held.type();
    const int consumeTicks = static_cast<int>(type.consumeSeconds * 20.0f);
    const int elapsed = consumeTicks - useTicksLeft_;
    if (elapsed > static_cast<int>(static_cast<float>(consumeTicks) * 0.21875f) && useTicksLeft_ % 4 == 0) emitUseEffects(type);
    if (--useTicksLeft_ > 0) return;
    if (remote_) {  // (on a server what was eaten is the server's to say)
        stopUsingItem();
        return;
    }
    completeUsingItem();
}

// Consumable.onConsume and FoodProperties.onConsume: the last bite, the food (and the sound of it), the burp, and one of the stack is gone (a potion leaves its bottle, a stew its
// bowl); creative mode uses nothing up. The effects it carries (regeneration, hunger, milk's clearing ...) come from its consumable component.
void GameSession::completeUsingItem() {
    ItemStack& held = inventory_.item(usedSlot_);
    const ItemStack before = held;
    const ItemType& type = before.type();
    addStat("used/" + type.name);
    emitUseEffects(type);
    vibration(player_.x, player_.y, player_.z, 8);  // (GameEvent.EAT, DRINK)
    if (const auto& food = type.food) {
        playWorldSound(type.consumeSound, SoundSource::Neutral, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
        vitals_.food = std::min(20, vitals_.food + food->nutrition);
        vitals_.saturation = std::clamp(vitals_.saturation + food->saturation, 0.0f, static_cast<float>(vitals_.food));
        playWorldSound("entity.player.burp", SoundSource::Players, 0.5f, 0.9f + randomFloat() * 0.1f);
    }
    applyConsumeEffects(type.name);
    if (const auto stew = type.name == "suspicious_stew" ? parseSnbt(componentValue(before.components, "suspicious_stew_effects")) : std::nullopt) {  // SuspiciousStewEffects.onConsume
        for (const NbtTag& e : stew->items) {
            std::string id = e.getString("id");
            if (id.starts_with("minecraft:")) id.erase(0, 10);
            if (!id.empty()) addEffect({id, 0, static_cast<int>(e.getInt("duration", 160)), true});
        }
    }
    advancementEvent("consume_item", type.name);
    if (type.name == "potion") applyPotion(before);
    if (type.name == "ominous_bottle") {  // OminousBottleItem: bad omen of the bottle's level for 100 minutes
        const std::size_t at = before.components.find("ominous_bottle_amplifier=");
        const int amp = at == std::string::npos ? 0 : std::clamp(std::atoi(before.components.c_str() + at + 25), 0, 4);
        addEffect({"bad_omen", amp, 120000, true});
        playWorldSound("item.ominous_bottle.dispose", SoundSource::Players, 1.0f, 1.0f);
    }
    if (!creative()) {
        held.shrink(1);
        const auto remainder = type.useRemainder.empty() ? std::nullopt : itemRegistry().find(type.useRemainder);
        if (held.isEmpty()) {
            held = remainder && *remainder != Item::Air ? ItemStack(*remainder, 1) : ItemStack();
        } else if (remainder && *remainder != Item::Air) {
            ItemStack left(*remainder, 1);
            inventory_.placeItemBack(left, [this](const ItemStack& s) { dropFromPlayer(s); });
        }
    }
    stopUsingItem();
}

// BowItem: drawing (the use key held, up to 72000 ticks) and letting go: the power from the time drawn ((t / 20)^2 + 2 t / 20) / 3, at most
// 1; under 0.1 nothing; else an arrow at the look (shootFromRotation: power x 3 blocks a tick, inaccuracy 1, plus the player's own
// movement), critical at full power, the bow worn by 1 and an arrow used (not in creative). ponytail: any arrow item is a plain arrow (no
// spectral or tipped), no enchantments, the bow's pulling pictures are not shown (the hand draws it back).
void GameSession::tickBow() {
    if (bowTicks_ < 0) return;
    const ItemStack& held = bowOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
    if (dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "bow") {
        bowTicks_ = -1;
        return;
    }
    if (!useHeld_) {
        releaseBow();
        return;
    }
    ++bowTicks_;
}

// BundleItem.use and onUseTick: held up, a bundle throws out its last stack at once and, after half a second, one more every other tick.
void GameSession::tickBundle() {
    if (bundleTicks_ < 0) return;
    ItemStack& held = inventory_.selectedItem();
    if (!useHeld_ || dead_ || info_.gameType == 3 || held.isEmpty() || !held.type().name.ends_with("bundle")) {
        bundleTicks_ = -1;
        return;
    }
    const int tick = bundleTicks_++;
    if (tick != 0 && (tick <= 10 || tick % 2 != 0)) return;
    const ItemStack out = bundleTakeLast(held);
    if (out.isEmpty()) return;
    const float pitch = 0.8f + randomFloat() * 0.4f;
    playWorldSound("item.bundle.drop_contents", SoundSource::Players, 0.8f, pitch);
    dropFromPlayer(out);
    swingArm();
}

void GameSession::releaseBow() {
    const int ticks = bowTicks_;
    bowTicks_ = -1;
    float power = static_cast<float>(ticks) / 20.0f;
    power = std::min(1.0f, (power * power + power * 2.0f) / 3.0f);
    if (power < 0.1f || !mobSim_) return;
    // Player.getProjectile: an arrow in the other hand first (the off hand, or the main hand for an off-hand bow), then the inventory's first.
    int arrowSlot = -1;
    if (const int other = bowOffhand_ ? inventory_.selected : Inventory::kOffhand; !inventory_.item(other).isEmpty() && inventory_.item(other).type().name.ends_with("arrow")) arrowSlot = other;
    for (int i = 0; i < Inventory::kMainSize && arrowSlot < 0; ++i) {
        const ItemStack& s = inventory_.item(i);
        if (!s.isEmpty() && s.type().name.ends_with("arrow")) arrowSlot = i;
    }
    if (arrowSlot < 0 && !creative()) return;
    const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0, pitch = static_cast<double>(player_.pitch) * 3.14159265358979 / 180.0;
    double vx = -std::sin(yaw) * std::cos(pitch), vy = -std::sin(pitch), vz = std::cos(yaw) * std::cos(pitch);
    const auto gauss = [&] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
    const double speed = static_cast<double>(power) * 3.0;
    vx = (vx + gauss() * 0.0075) * speed + player_.vx;
    vy = (vy + gauss() * 0.0075) * speed + (player_.onGround ? 0.0 : player_.vy);
    vz = (vz + gauss() * 0.0075) * speed + player_.vz;
    addStat("used/bow");
    mobSim_->shoot(Projectile::Kind::Arrow, player_.x, player_.eyeY() - 0.1, player_.z, vx, vy, vz, 2.0f, -1);
    Projectile& arrow = mobSim_->lastShot();
    arrow.crit = power >= 1.0f;
    ItemStack& bow = bowOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
    if (const int p = enchantmentLevel(bow, "power"); p > 0) arrow.damage += 0.5f * static_cast<float>(p) + 0.5f;  // (its damage effect on arrows)
    arrow.punch = static_cast<float>(enchantmentLevel(bow, "punch"));
    arrow.flame = enchantmentLevel(bow, "flame") > 0;
    if (arrowSlot >= 0) {  // a tipped arrow carries its potion, a spectral one glowing for 10 s (SpectralArrow.duration)
        const ItemStack& ammo = inventory_.item(arrowSlot);
        arrow.ammo = ammo;
        arrow.ammo.count = 1;
        if (ammo.type().name == "tipped_arrow") arrow.potion = session::potionOf(ammo);
        if (ammo.type().name == "spectral_arrow") arrow.spectral = true, arrow.effect = {"glowing", 0, 200, true};
    }
    // infinity: a plain arrow is not used up (and cannot be picked up again)
    const bool infinite = enchantmentLevel(bow, "infinity") > 0 && arrowSlot >= 0 && inventory_.item(arrowSlot).type().name == "arrow";
    arrow.pickup = !creative() && !infinite;
    arrow.creativeOnly = !arrow.pickup;
    playWorldSound("entity.arrow.shoot", SoundSource::Players, 1.0f, 1.0f / (randomFloat() * 0.4f + 1.2f) + power * 0.5f);
    if (!creative()) {
        if (!infinite) {
            ItemStack& stack = inventory_.item(arrowSlot);
            stack.shrink(1);
            if (stack.isEmpty()) stack = ItemStack();
        }
        wearItem(bow, 1, false);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Fishing (FishingHook)

namespace {
constexpr double kDeg = 3.14159265358979 / 180.0;
}

// FishingHook(Player): from beside the eyes, thrown the way the player looks at about 0.6 + 0.5 with a little spread; lure takes 5 s a level
// off the wait. Luck of the sea moves the loot by its quality (BlockLoot::rollTable).
void GameSession::castHook() {
    FishingHook h;
    const double yaw = static_cast<double>(player_.yaw), pitch = static_cast<double>(player_.pitch);
    const double hc = std::cos(-yaw * kDeg - 3.14159265358979), hs = std::sin(-yaw * kDeg - 3.14159265358979), j = -std::cos(-pitch * kDeg), k = std::sin(-pitch * kDeg);
    h.x = h.xo = player_.x - hs * 0.3;
    h.y = h.yo = player_.eyeY();
    h.z = h.zo = player_.z - hc * 0.3;
    double vx = -hs, vy = std::clamp(-(k / j), -5.0, 5.0), vz = -hc;
    const double m = std::sqrt(vx * vx + vy * vy + vz * vz);
    const auto spread = [&] { return 0.6 / m + 0.5 + 0.0103365 * static_cast<double>(randomFloat() - randomFloat()); };
    h.vx = vx * spread();
    h.vy = vy * spread();
    h.vz = vz * spread();
    const ItemStack& rod = inventory_.selectedItem();
    h.lure = enchantmentLevel(rod, "lure") * 100;
    h.luck = enchantmentLevel(rod, "luck_of_the_sea") + static_cast<int>(std::floor(equipment().apply(Attribute::Luck, effects_.level("luck") - effects_.level("unluck"))));  // (Attributes.LUCK: +1 or -1 a level)
    hook_ = h;
}

// FishingHook.retrieve: a hooked mob is pulled toward the player (wear 5); a fish on the line comes out of the water (the gameplay/fishing
// loot, flung at the player, and 1 to 6 experience; wear 1); a hook on the ground wears 2.
int GameSession::retrieveHook() {
    if (!hook_) return 0;
    const FishingHook h = *hook_;
    hook_.reset();
    int wear = 0;
    if (h.hookedMob != 0 && mobSim_) {
        if (Mob* m = mobSim_->find(h.hookedMob)) {
            m->vx += (player_.x - h.x) * 0.1;
            m->vy += (player_.y - h.y) * 0.1;
            m->vz += (player_.z - h.z) * 0.1;
        }
        wear = 5;
    } else if (h.nibble > 0 && loot_) {
        const std::array<int, 3> at = {static_cast<int>(std::floor(h.x)), static_cast<int>(std::floor(h.y)), static_cast<int>(std::floor(h.z))};
        for (const ItemStack& caught : loot_->rollTable("gameplay/fishing", rng_, h.openWater, h.luck, &at)) {
            if (!caught.isEmpty()) advancementEvent("fishing_rod_hooked", caught.type().name);
            if (const std::string& fish = caught.isEmpty() ? std::string() : caught.type().name; fish == "cod" || fish == "salmon" || fish == "pufferfish" || fish == "tropical_fish") {  // (#fishes)
                addStat("custom/fish_caught");
            }
            const double dx = player_.x - h.x, dy = player_.y - h.y, dz = player_.z - h.z;
            itemEntities_.spawn(caught, h.x, h.y, h.z, dx * 0.1, dy * 0.1 + std::sqrt(std::sqrt(dx * dx + dy * dy + dz * dz)) * 0.08, dz * 0.1, 10, randomFloat() * 6.2831855f);
        }
        orbs_.spawn(player_.x, player_.y + 0.5, player_.z + 0.5, 1 + static_cast<int>(randomFloat() * 6.0f) % 6);
        wear = 1;
    }
    if (h.onGround) wear = 2;
    return wear;
}

// FluidState.getHeight: a source (or a waterlogged block) 8/9 high, a flowing one by its level, a full block under more water.
double GameSession::waterHeight(int x, int y, int z) const {
    const Block b = renderer_.level().block(x, y, z);
    if (!registry_->state(b).has(kStateWater)) return 0.0;
    if (registry_->state(renderer_.level().block(x, y + 1, z)).has(kStateWater)) return 1.0;
    int level = 0;
    if (registry_->type(b).name == "water") level = std::atoi(std::string(registry_->get(b, "level")).c_str());
    return (level == 0 || level >= 8 ? 8 : 8 - level) / 9.0;
}

// FishingHook.calculateOpenWater: the 5 x 5 layers from one below the hook up to two above are water sources (or bubble columns) at the
// bottom and air or lily pads higher up, never water over air.
bool GameSession::openWaterAt(int x, int y, int z) const {
    int last = -1;  // -1 none yet, 0 above water, 1 inside water
    for (int dy = -1; dy <= 2; ++dy) {
        int type = -2;
        for (int dz = -2; dz <= 2 && type != -1; ++dz) {
            for (int dx = -2; dx <= 2 && type != -1; ++dx) {
                const Block b = renderer_.level().block(x + dx, y + dy, z + dz);
                const std::string& name = registry_->type(b).name;
                int t = -1;
                if (registry_->state(b).has(kStateAir) || name == "lily_pad") t = 0;
                else if (name == "bubble_column" || (name == "water" && registry_->get(b, "level") == "0")) t = 1;
                type = type == -2 ? t : (type == t ? t : -1);
            }
        }
        if (type == -1 || (type == 0 && last == -1) || (type == 1 && last == 0)) return false;
        last = type;
    }
    return true;
}

// FishingHook.catchingFish: a wait of 5 to 30 s (less with lure; twice as fast in rain, half the time slower under a roof), splashes coming
// nearer as it ends; a fish swims in over 1 to 4 s leaving a wake; the bobber dips with a splash and bubbles, and for 1 to 2 s the fish is on.
void GameSession::catchingFish() {
    FishingHook& h = *hook_;
    const int bx = static_cast<int>(std::floor(h.x)), by = static_cast<int>(std::floor(h.y)), bz = static_cast<int>(std::floor(h.z));
    int speed = 1;
    if (randomFloat() < 0.25f && isRainingAt(bx, by + 1, bz)) speed = 2;
    if (randomFloat() < 0.5f && by + 1 < precipitationHeight(bx, bz)) --speed;
    const auto between = [&](int lo, int hi) { return lo + static_cast<int>(randomFloat() * static_cast<float>(hi - lo + 1)) % (hi - lo + 1); };
    const auto water = [&](double x, double y, double z) {
        return registry_->state(renderer_.level().block(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)))).has(kStateWater);
    };
    if (h.nibble > 0) {
        if (--h.nibble <= 0) {
            h.untilLured = h.untilHooked = 0;
            h.biting = false;
        }
    } else if (h.untilHooked > 0) {
        h.untilHooked -= speed;
        if (h.untilHooked > 0) {
            h.fishAngle += 9.188f * (randomFloat() - randomFloat());
            const double a = static_cast<double>(h.fishAngle) * kDeg, g = std::sin(a), c = std::cos(a);
            const double x = h.x + g * h.untilHooked * 0.1, y = std::floor(h.y) + 1.0, z = h.z + c * h.untilHooked * 0.1;
            if (water(x, y - 1.0, z)) {
                if (randomFloat() < 0.15f) particles_.spawn("bubble", x, y - 0.1, z, g, 0.1, c);
                particles_.spawn("fishing", x, y, z, c * 0.04, 0.01, -g * 0.04);
                particles_.spawn("fishing", x, y, z, -c * 0.04, 0.01, g * 0.04);
            }
        } else {
            playWorldSound("entity.fishing_bobber.splash", SoundSource::Neutral, 0.25f, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
            for (int i = 0; i < 6; ++i) {
                const double ox = (randomFloat() - randomFloat()) * 0.25, oz = (randomFloat() - randomFloat()) * 0.25;
                particles_.spawn("bubble", h.x + ox, h.y + 0.5, h.z + oz, 0.0, 0.2, 0.0);
                particles_.spawn("fishing", h.x + ox, h.y + 0.5, h.z + oz, (randomFloat() - 0.5f) * 0.2, 0.0, (randomFloat() - 0.5f) * 0.2);
            }
            h.nibble = between(20, 40);
            h.biting = true;
        }
    } else if (h.untilLured > 0) {
        h.untilLured -= speed;
        double chance = 0.15;
        if (h.untilLured < 20) chance += (20 - h.untilLured) * 0.05;
        else if (h.untilLured < 40) chance += (40 - h.untilLured) * 0.02;
        else if (h.untilLured < 60) chance += (60 - h.untilLured) * 0.01;
        if (randomFloat() < chance) {
            const double a = randomFloat() * 360.0 * kDeg, r = 25.0 + randomFloat() * 35.0;
            const double x = h.x + std::sin(a) * r * 0.1, y = std::floor(h.y) + 1.0, z = h.z + std::cos(a) * r * 0.1;
            if (water(x, y - 1.0, z)) {
                for (int i = 2 + static_cast<int>(randomFloat() * 2.0f); i > 0; --i) {
                    particles_.spawn("splash", x + (randomFloat() - randomFloat()) * 0.1, y, z + (randomFloat() - randomFloat()) * 0.1, 0.0, 0.0, 0.0);
                }
            }
        }
        if (h.untilLured <= 0) {
            h.fishAngle = randomFloat() * 360.0f;
            h.untilHooked = between(20, 80);
        }
    } else {
        h.untilLured = std::max(1, between(100, 600) - h.lure);
    }
}

// FishingHook.tick: it goes when the rod is not in a hand, the player is dead or 32 blocks off, or after a minute on the ground. Flying, it
// falls (0.03) and slows (0.92) until it lands in water (then it bobs) or catches on a mob (then it rides it); bobbing, it keeps near the
// surface and the fish are worked out.
void GameSession::tickFishing() {
    if (!hook_) return;
    FishingHook& h = *hook_;
    const auto isRod = [](const ItemStack& s) { return !s.isEmpty() && s.type().name == "fishing_rod"; };
    const double ddx = player_.x - h.x, ddy = player_.y - h.y, ddz = player_.z - h.z;
    if (dead_ || (!isRod(inventory_.selectedItem()) && !isRod(inventory_.offhand())) || ddx * ddx + ddy * ddy + ddz * ddz > 1024.0) {
        hook_.reset();
        return;
    }
    h.xo = h.x, h.yo = h.y, h.zo = h.z;
    if (h.onGround) {
        if (++h.life >= 1200) {
            hook_.reset();
            return;
        }
    } else {
        h.life = 0;
    }
    const int bx = static_cast<int>(std::floor(h.x)), by = static_cast<int>(std::floor(h.y)), bz = static_cast<int>(std::floor(h.z));
    const double surface = waterHeight(bx, by, bz);
    const bool inWater = surface > 0.0;
    if (h.state == FishingHook::State::Flying) {
        if (h.hookedMob != 0) {
            h.vx = h.vy = h.vz = 0.0;
            h.state = FishingHook::State::HookedInMob;
            return;
        }
        if (inWater) {
            h.vx *= 0.3, h.vy *= 0.2, h.vz *= 0.3;
            h.state = FishingHook::State::Bobbing;
            return;
        }
        if (mobSim_) {  // (checkCollision: the first mob it touches)
            for (const Mob& m : mobSim_->mobs()) {
                if (m.dead()) continue;
                const double half = static_cast<double>(m.width) / 2.0 + 0.125;
                if (std::abs(h.x - m.x) < half && std::abs(h.z - m.z) < half && h.y > m.y - 0.125 && h.y < m.y + static_cast<double>(m.height) + 0.125) {
                    h.hookedMob = m.id;
                    break;
                }
            }
        }
    } else {
        if (h.state == FishingHook::State::HookedInMob) {
            const Mob* m = mobSim_ ? mobSim_->find(h.hookedMob) : nullptr;
            if (m != nullptr && !m->dead()) {
                h.x = m->x, h.y = m->y + static_cast<double>(m->height) * 0.8, h.z = m->z;
                return;
            }
            h.hookedMob = 0;
            h.state = FishingHook::State::Flying;
        }
        if (h.state == FishingHook::State::Bobbing) {
            double d = h.y + h.vy - by - surface;
            if (std::abs(d) < 0.01) d += d < 0.0 ? -0.1 : 0.1;
            h.vx *= 0.9;
            h.vy -= d * randomFloat() * 0.2;
            h.vz *= 0.9;
            if (h.nibble <= 0 && h.untilHooked <= 0) h.openWater = true;
            else h.openWater = h.openWater && h.outOfWater < 10 && openWaterAt(bx, by, bz);
            if (inWater) {
                h.outOfWater = std::max(0, h.outOfWater - 1);
                if (h.biting) h.vy -= 0.1 * randomFloat() * randomFloat();
                catchingFish();
            } else {
                h.outOfWater = std::min(10, h.outOfWater + 1);
            }
        }
    }
    if (!registry_->state(renderer_.level().block(bx, by, bz)).has(kStateWater)) h.vy -= 0.03;
    // move: an axis at a time, stopped by a block that blocks movement (ponytail: whole blocks, not their shapes)
    const auto solid = [&](double x, double y, double z) {
        return registry_->state(renderer_.level().block(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)))).has(kStateFullCollision);
    };
    bool sideways = false;
    h.onGround = false;
    if (!solid(h.x, h.y + h.vy, h.z)) h.y += h.vy;
    else h.onGround = h.vy < 0.0, h.vy = 0.0;
    if (!solid(h.x + h.vx, h.y, h.z)) h.x += h.vx;
    else sideways = true, h.vx = 0.0;
    if (!solid(h.x, h.y, h.z + h.vz)) h.z += h.vz;
    else sideways = true, h.vz = 0.0;
    if (h.state == FishingHook::State::Flying && (h.onGround || sideways)) h.vx = h.vy = h.vz = 0.0;
    h.vx *= 0.92, h.vy *= 0.92, h.vz *= 0.92;
}

// The line's end at the rod (FishingHookRenderer.getPlayerHandPos): in first person a point beside and below the middle of the view (on the near
// plane at 0.525 across and 0.1 down, scaled by 960 / fov, turned with the arm's swing), in third person beside the body (its yaw) at the hand's
// height (lower when crouching).
std::array<double, 3> GameSession::rodTip(float partial) {
    const bool mainRod = !inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().name == "fishing_rod";
    const double side = (mainRod == services_.options.mainHandRight) ? 1.0 : -1.0;  // the right arm: 1
    const double yaw = static_cast<double>(player_.yawO + (player_.yaw - player_.yawO) * partial) * kDeg, pitch = static_cast<double>(player_.pitch) * kDeg;
    const double ex = player_.xo + (player_.x - player_.xo) * partial, ez = player_.zo + (player_.z - player_.zo) * partial;
    const double ey = player_.yo + (player_.y - player_.yo) * partial + (player_.eyeY() - player_.y);
    if (perspective_ == 0) {
        const double fov = static_cast<double>(services_.options.fov), d = 960.0 / fov, half = 0.05 * std::tan(fov * 0.5 * kDeg);
        const double aspect = static_cast<double>(lastAspect_);
        const std::array<double, 3> f{-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)}, r{-std::cos(yaw), 0.0, -std::sin(yaw)};
        const std::array<double, 3> u{r[1] * f[2] - r[2] * f[1], r[2] * f[0] - r[0] * f[2], r[0] * f[1] - r[1] * f[0]};
        const double a = 0.05 * d, b = side * 0.525 * half * aspect * d, c = -0.1 * half * d;
        double vx = f[0] * a + r[0] * b + u[0] * c, vy = f[1] * a + r[1] * b + u[1] * c, vz = f[2] * a + r[2] * b + u[2] * c;
        const double swing = std::sin(std::sqrt(static_cast<double>(hand_.swingProgress(partial))) * 3.14159265358979);  // (.yRot(f * 0.5).xRot(-f * 0.7))
        const double ya = swing * 0.5, xa = -swing * 0.7;
        const double x1 = vx * std::cos(ya) + vz * std::sin(ya), z1 = vz * std::cos(ya) - vx * std::sin(ya);
        const double y2 = vy * std::cos(xa) + z1 * std::sin(xa), z2 = z1 * std::cos(xa) - vy * std::sin(xa);
        return {ex + x1, ey + y2, ez + z2};
    }
    const double body = static_cast<double>(bodyYawOld_ + (bodyYaw_ - bodyYawOld_) * partial) * kDeg;
    const double k = side * 0.35, l = 0.8, s = std::sin(body), c = std::cos(body);
    return {ex - c * k - s * l, ey - 0.45 + (player_.pose() == PlayerPose::Crouching ? -0.1875 : 0.0), ez - s * k + c * l};
}

// TridentItem.releaseUsing: let go after 10 ticks or more, it is thrown (shootFromRotation: 2.5 blocks a tick, inaccuracy 1, with the player's
// own movement), worn by 1 and gone from the hand (not in creative, where the thrown one cannot be picked up). With riptide (in water or
// rain) the player is flung instead, 1.5 + 0.75 a level more the way they look (lifted 1.2 off the ground first), its sound, spinning for
// 20 ticks: the first mob touched takes the player's blow (LivingEntity.checkAutoSpinAttack) and the player bounces back off at a fifth.
void GameSession::tickTrident() {
    if (riptideTicks_ > 0 && mobSim_) {
        --riptideTicks_;
        const Aabb box = player_.boundingBox();
        for (const Mob& m : mobSim_->mobs()) {
            const double half = static_cast<double>(m.width) / 2.0;
            const Aabb mb{m.x - half, m.y, m.z - half, m.x + half, m.y + m.height, m.z + half};
            if (m.dead() || !mb.intersects(box) || m.id == mount_) continue;
            attackMob(m.id);
            player_.vx *= -0.2;
            player_.vy *= -0.2;
            player_.vz *= -0.2;
            riptideTicks_ = 0;
            break;
        }
    }
    if (tridentTicks_ < 0) return;
    ItemStack& held = tridentOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
    if (dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "trident") {
        tridentTicks_ = -1;
        return;
    }
    if (useHeld_) {
        ++tridentTicks_;
        return;
    }
    const int ticks = tridentTicks_;
    tridentTicks_ = -1;
    if (ticks < 10 || !mobSim_) return;
    if (const int riptide = enchantmentLevel(held, "riptide"); riptide > 0) {
        const int px = static_cast<int>(std::floor(player_.x)), pz = static_cast<int>(std::floor(player_.z));
        if (!player_.inWater && !isRainingAt(px, static_cast<int>(std::floor(player_.y)), pz) && !isRainingAt(px, static_cast<int>(std::floor(player_.y + 1.8)), pz)) return;
        if (!creative()) wearItem(held, 1, false);
        const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0, pitch = static_cast<double>(player_.pitch) * 3.14159265358979 / 180.0;
        const double strength = 1.5 + 0.75 * (riptide - 1);
        player_.vx += -std::sin(yaw) * std::cos(pitch) * strength;
        player_.vy += -std::sin(pitch) * strength;
        player_.vz += std::cos(yaw) * std::cos(pitch) * strength;
        if (player_.onGround) {  // (move(SELF, 0, 1.2, 0): as far up as there is room)
            double lift = 1.1999999;
            while (lift > 0.0 && Player::collides(renderer_.level(), player_.x, player_.y + lift, player_.z)) lift -= 0.0625;
            player_.y += std::max(lift, 0.0);
        }
        riptideTicks_ = 20;
        playWorldSound(riptide >= 3 ? "item.trident.riptide_3" : riptide == 2 ? "item.trident.riptide_2" : "item.trident.riptide_1", SoundSource::Players, 1.0f, 1.0f);
        return;
    }
    ItemStack thrown = held;
    thrown.count = 1;
    if (!creative()) wearItem(thrown, 1, false);
    const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0, pitch = static_cast<double>(player_.pitch) * 3.14159265358979 / 180.0;
    const auto gauss = [&] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
    const double vx = (-std::sin(yaw) * std::cos(pitch) + gauss() * 0.0075) * 2.5 + player_.vx, vy = (-std::sin(pitch) + gauss() * 0.0075) * 2.5 + (player_.onGround ? 0.0 : player_.vy),
                 vz = (std::cos(yaw) * std::cos(pitch) + gauss() * 0.0075) * 2.5 + player_.vz;
    mobSim_->shoot(Projectile::Kind::Arrow, player_.x, player_.eyeY() - 0.1, player_.z, vx, vy, vz, 8.0f, -1);
    Projectile& trident = mobSim_->lastShot();
    trident.item = thrown;
    trident.loyalty = enchantmentLevel(thrown, "loyalty");
    trident.impaling = enchantmentLevel(thrown, "impaling");
    trident.channeling = enchantmentLevel(thrown, "channeling") > 0;
    trident.pickup = !creative();
    playWorldSound("item.trident.throw", SoundSource::Players, 1.0f, 1.0f);
    if (!creative()) {
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
}

// CrossbowItem.getChargeDuration: 1.25 s, a quarter second less a quick_charge level.
int GameSession::crossbowChargeTicks(const ItemStack& crossbow) const {
    return static_cast<int>(std::max(0.0f, 1.25f - 0.25f * static_cast<float>(enchantmentLevel(crossbow, "quick_charge"))) * 20.0f);
}

// CrossbowItem.onUseTick: charging while the use key is held; its start and middle sounds at a fifth and a half of the charge, and at the full
// charge an arrow is loaded (three copies with multishot; one used up, not in creative: tryLoadProjectiles / draw) with the end sound. The
// loaded arrows are the stack's charged_projectiles; a firework rocket in the other hand loads before any arrow (with its stars). ponytail: a
// tipped arrow loads as its item only (no potion).
void GameSession::tickCrossbow() {
    if (crossbowTicks_ < 0) return;
    ItemStack& held = crossbowOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
    if (!useHeld_ || dead_ || info_.gameType == 3 || held.isEmpty() || held.type().name != "crossbow") {
        crossbowTicks_ = -1;
        return;
    }
    ++crossbowTicks_;
    const int charge = std::max(1, crossbowChargeTicks(held));
    const float before = static_cast<float>(crossbowTicks_ - 1) / static_cast<float>(charge), now = static_cast<float>(crossbowTicks_) / static_cast<float>(charge);
    const int quick = std::min(3, enchantmentLevel(held, "quick_charge"));  // (its crossbow_charging_sounds: a start of its own for each level, no middle)
    if (before < 0.2f && now >= 0.2f) playWorldSound(quick > 0 ? "item.crossbow.quick_charge_" + std::to_string(quick) : std::string("item.crossbow.loading_start"), SoundSource::Players, 0.5f, 1.0f);
    if (quick <= 0 && before < 0.5f && now >= 0.5f) playWorldSound("item.crossbow.loading_middle", SoundSource::Players, 0.5f, 1.0f);
    if (now < 1.0f || held.charged) return;
    // Player.getProjectile: the arrow in a hand first, then the first one in the inventory.
    int slot = -1;
    if (const ItemStack& other = crossbowOffhand_ ? inventory_.selectedItem() : inventory_.offhand();
        !other.isEmpty() && (other.type().name.ends_with("arrow") || other.type().name == "firework_rocket")) {
        slot = crossbowOffhand_ ? inventory_.selected : Inventory::kOffhand;
    }
    for (int i = 0; i < Inventory::kMainSize && slot < 0; ++i) {
        if (!inventory_.item(i).isEmpty() && inventory_.item(i).type().name.ends_with("arrow")) slot = i;
    }
    if (slot < 0 && !creative()) return;
    const std::string id = slot >= 0 ? inventory_.item(slot).type().name : std::string("arrow");
    std::string extra;  // (a rocket keeps its fireworks component)
    if (const std::string fw = slot >= 0 && id == "firework_rocket" ? componentValue(inventory_.item(slot).components, "fireworks") : std::string(); !fw.empty()) {
        extra = ",components:{\"minecraft:fireworks\":" + fw + "}";
    }
    if (const std::string potion = slot >= 0 && id == "tipped_arrow" ? session::potionOf(inventory_.item(slot)) : std::string(); !potion.empty()) {
        extra = ",components:{\"minecraft:potion_contents\":{potion:\"minecraft:" + potion + "\"}}";
    }
    if (slot >= 0 && !creative()) {
        ItemStack& ammo = inventory_.item(slot);
        ammo.shrink(1);
        if (ammo.isEmpty()) ammo = ItemStack();
    }
    std::string loaded = "[";
    const int copies = enchantmentLevel(held, "multishot") > 0 ? 3 : 1;
    for (int i = 0; i < copies; ++i) loaded += std::string(i ? "," : "") + "{id:\"minecraft:" + id + "\",count:1" + extra + "}";
    held.components = editComponents(held.components, {"charged_projectiles"}, "charged_projectiles", loaded + "]");
    held.charged = true;
    playWorldSound("item.crossbow.loading_end", SoundSource::Players, 1.0f, 1.0f / (randomFloat() * 0.5f + 1.0f) + 0.2f);
}

// CrossbowItem.performShooting: every loaded arrow flies at 3.15 blocks a tick (inaccuracy 1, without the player's own movement), critical,
// with multishot's two more turned 10 degrees each way (pickup creative-only); each wears the crossbow by 1 and plays its shot sound
// (getShotPitch). A loaded rocket flies at 1.6 straight on, going off on what it hits, and wears the crossbow by 3. Piercing: an arrow
// goes through that many mobs more (each hit once), and cannot be picked up. The extra arrows turn about the view's up (getProjectileShotVector).
void GameSession::fireCrossbow() {
    ItemStack& crossbow = inventory_.selectedItem();  // (the off hand's during its pass)
    std::vector<std::string> ids;
    std::vector<ItemStack> rockets;  // (by index into ids: a rocket, or a tipped or spectral arrow)
    if (const auto list = parseSnbt(componentValue(crossbow.components, "charged_projectiles"))) {
        for (const NbtTag& entry : list->items) {
            std::string id = entry.getString("id");
            if (id.starts_with("minecraft:")) id = id.substr(10);
            if (!id.ends_with("arrow") && id != "firework_rocket") continue;
            ids.push_back(id);
            ItemStack rocket;
            if (id == "firework_rocket") {
                if (const auto item = itemRegistry().find(id)) rocket = ItemStack(*item, 1);
                if (const NbtTag* comps = entry.get("components")) {
                    if (const NbtTag* fw = comps->get("minecraft:fireworks"); fw != nullptr) rocket.components = "{\"minecraft:fireworks\":" + toSnbt(*fw) + "}";
                }
            }
            if (id == "tipped_arrow") {
                if (const auto item = itemRegistry().find(id)) rocket = ItemStack(*item, 1);
                if (const NbtTag* comps = entry.get("components")) {
                    if (const NbtTag* pc = comps->get("minecraft:potion_contents"); pc != nullptr) rocket.components = "{\"minecraft:potion_contents\":" + toSnbt(*pc) + "}";
                }
            } else if (id == "spectral_arrow") {
                if (const auto item = itemRegistry().find(id)) rocket = ItemStack(*item, 1);
            }
            rockets.push_back(rocket);
        }
    }
    crossbow.components = editComponents(crossbow.components, {"charged_projectiles"});
    crossbow.charged = false;
    if (!mobSim_ || ids.empty()) return;
    advancementEvent("shot_crossbow", "crossbow");
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const double angle = (i == 0 ? 0.0 : (i % 2 == 1 ? -10.0 : 10.0) * static_cast<double>((i + 1) / 2)) * 3.14159265358979 / 180.0;
        const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0, pitch = static_cast<double>(player_.pitch) * 3.14159265358979 / 180.0;
        const double fx = -std::sin(yaw) * std::cos(pitch), fy = -std::sin(pitch), fz = std::cos(yaw) * std::cos(pitch);
        const double ux = -std::sin(yaw) * std::sin(pitch), uy = std::cos(pitch), uz = std::cos(yaw) * std::sin(pitch);  // (the view's up)
        const double c = std::cos(angle), sn = std::sin(angle);
        const double dx = fx * c - (uy * fz - uz * fy) * sn, dy = fy * c - (uz * fx - ux * fz) * sn, dz = fz * c - (ux * fy - uy * fx) * sn;
        const auto gauss = [&] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
        const double speed = ids[i] == "firework_rocket" ? 1.6 : 3.15;
        const double vx = (dx + gauss() * 0.0075) * speed, vy = (dy + gauss() * 0.0075) * speed, vz = (dz + gauss() * 0.0075) * speed;
        const float pitchShift = i == 0 ? 1.0f : 1.0f / (randomFloat() * 0.5f + 1.8f) + (i % 2 == 1 ? 0.63f : 0.43f);
        if (ids[i] == "firework_rocket") {
            launchFirework(rockets[i], player_.x, player_.eyeY() - 0.15, player_.z, vx, vy, vz, true, false);
            playWorldSound("item.crossbow.shoot", SoundSource::Players, 1.0f, pitchShift);
            if (!creative()) wearItem(crossbow, 3, false);
            if (crossbow.isEmpty()) break;
            continue;
        }
        mobSim_->shoot(Projectile::Kind::Arrow, player_.x, player_.eyeY() - 0.1, player_.z, vx, vy, vz, 2.0f, -1);
        Projectile& arrow = mobSim_->lastShot();
        arrow.crit = arrow.crossbow = true;
        if (ids[i] == "spectral_arrow") arrow.spectral = true, arrow.effect = {"glowing", 0, 200, true};
        if (ids[i] == "tipped_arrow") arrow.potion = session::potionOf(rockets[i]);
        arrow.ammo = rockets[i];
        arrow.pickup = i == 0 && !creative();
        arrow.creativeOnly = !arrow.pickup;
        arrow.pierce = enchantmentLevel(crossbow, "piercing");
        playWorldSound("item.crossbow.shoot", SoundSource::Players, 1.0f, pitchShift);
        if (!creative()) wearItem(crossbow, 1, false);
        if (crossbow.isEmpty()) break;
    }
}

int GameSession::launchFirework(const ItemStack& rocket, double x, double y, double z, double vx, double vy, double vz, bool angled, bool attached, int owner) {
    // The fireworks component: flight_duration (1 on a plain rocket, 0 when the component leaves it out) and the explosions.
    int flight = 1;
    std::string explosions;
    int stars = 0;
    if (const auto tag = parseSnbt(componentValue(rocket.components, "fireworks"))) {
        flight = static_cast<int>(tag->getInt("flight_duration", 0));
        if (const NbtTag* list = tag->get("explosions"); list != nullptr && !list->items.empty()) {
            explosions = toSnbt(*list);
            stars = static_cast<int>(list->items.size());
        }
    }
    // FireworkRocketEntity(level, x, y, z, stack): a little sideways drift and 0.05 up (unless shot); 10 x (flight + 1) + 0..5 + 0..6 ticks.
    const auto triangle = [&] { return (static_cast<double>(randomFloat()) - static_cast<double>(randomFloat())) * 0.002297; };
    if (!angled && !attached) vx = triangle(), vy = 0.05, vz = triangle();
    mobSim_->shoot(Projectile::Kind::Firework, x, y, z, vx, vy, vz, stars > 0 ? 5.0f + 2.0f * static_cast<float>(stars) : 0.0f, owner);
    Projectile& p = mobSim_->lastShot();
    p.fireworks = explosions;
    p.angled = angled;
    p.attached = attached;
    p.lifetime = 10 * (flight + 1) + static_cast<int>(randomFloat() * 6.0f) + static_cast<int>(randomFloat() * 7.0f);
    return p.lifetime;
}

// FireworkRocketEntity.handleEntityEvent 17: the sparks of each explosion (FireworkExplosion: shape, colors, fade_colors, has_trail,
// has_twinkle); a rocket with none puffs a little smoke.
void GameSession::fireworkBurst(const Projectile& rocket) {
    std::vector<Particles::FireworkExplosion> list;
    if (const auto tag = parseSnbt(rocket.fireworks)) {
        for (const NbtTag& e : tag->items) {
            Particles::FireworkExplosion x;
            const std::string shape = e.getString("shape", "small_ball");
            using S = Particles::FireworkExplosion::Shape;
            x.shape = shape.ends_with("large_ball") ? S::LargeBall : shape.ends_with("star") ? S::Star : shape.ends_with("creeper") ? S::Creeper : shape.ends_with("burst") ? S::Burst : S::SmallBall;
            const auto colours = [&](const char* key, std::vector<std::uint32_t>& out) {
                if (const NbtTag* c = e.get(key)) {
                    for (const std::int64_t v : c->numbers) out.push_back(static_cast<std::uint32_t>(v) & 0xFFFFFFu);
                    for (const NbtTag& v : c->items) out.push_back(static_cast<std::uint32_t>(v.integer) & 0xFFFFFFu);
                }
            };
            colours("colors", x.colors);
            colours("fade_colors", x.fadeColors);
            x.trail = e.getBool("has_trail");
            x.twinkle = e.getBool("has_twinkle");
            list.push_back(std::move(x));
        }
    }
    if (list.empty()) {
        for (int i = 0; i < 2 + static_cast<int>(randomFloat() * 3.0f); ++i) particles_.spawn("smoke", rocket.x, rocket.y, rocket.z, (randomFloat() - 0.5f) * 0.1, 0.05, (randomFloat() - 0.5f) * 0.1);
        return;
    }
    particles_.fireworks(rocket.x, rocket.y, rocket.z, rocket.vx, rocket.vy, rocket.vz, std::move(list));
}

// TargetBlock.onProjectileHit: the hit lights it by how near the middle of the face it landed (1 at the edge, 15 at the middle), for 20
// ticks after an arrow, 8 after anything else; a lit one waits for its tick.
void GameSession::shotHitBlock(Projectile::Kind kind, int bx, int by, int bz, const std::array<double, 3>& from, const std::array<double, 3>& to, bool fastTrident, bool byPlayer) {
    vibration(to[0], to[1], to[2], 2, 10, byPlayer);  // (GameEvent.PROJECTILE_LAND: a warden grows less angry at a projectile)
    const Block b = renderer_.level().block(bx, by, bz);
    // Block.onProjectileHit of the ones a shot breaks (projectiles_can_break_blocks): a chorus flower and a decorated pot.
    // And pointed dripstone, sulfur spikes and icicles, by a trident thrown hard enough. Pearls and potions are not #impact_projectiles.
    if (kind != Projectile::Kind::EnderPearl && kind != Projectile::Kind::Potion && kind != Projectile::Kind::XpBottle && gameRuleOn("projectiles_can_break_blocks")) {
        const std::string& hit = registry_->type(b).name;
        if (hit == "chorus_flower" || hit == "decorated_pot" || (fastTrident && (hit == "pointed_dripstone" || hit == "sulfur_spike" || hit == "icicle"))) {
            popOff(bx, by, bz, b);
            return;
        }
    }
    if (crystalSoundBlock(registry_->type(b).name)) {  // (AmethystBlock.onProjectileHit)
        const std::array<double, 3> rings = {bx + 0.5, by + 0.5, bz + 0.5};
        playWorldSound("block.amethyst_block.hit", SoundSource::Blocks, 1.0f, 0.5f + randomFloat() * 1.2f, &rings);
        playWorldSound("block.amethyst_block.chime", SoundSource::Blocks, 1.0f, 0.5f + randomFloat() * 1.2f, &rings);
    }
    if (registry_->type(b).name != "target") return;
    if (byPlayer) addStat("custom/target_hit");
    if (!redstone_ || blockTicks_.hasScheduled({bx, by, bz}, TickQueue::kRedstone)) return;
    // Where the line from `from` to `to` enters the block, and through which face (the slab method).
    double tEnter = 0.0;
    int axis = 1;
    for (int a = 0; a < 3; ++a) {
        const double lo = static_cast<double>(a == 0 ? bx : a == 1 ? by : bz), d = to[a] - from[a];
        if (std::abs(d) < 1.0e-9) continue;
        const double t = ((d > 0.0 ? lo : lo + 1.0) - from[a]) / d;
        if (t > tEnter) tEnter = t, axis = a;
    }
    std::array<double, 3> at{};
    for (int a = 0; a < 3; ++a) at[a] = from[a] + (to[a] - from[a]) * tEnter;
    const auto off = [&](int a) { return std::abs(at[a] - std::floor(at[a]) - 0.5); };
    const double d = axis == 1 ? std::max(off(0), off(2)) : axis == 2 ? std::max(off(0), off(1)) : std::max(off(1), off(2));
    const int power = std::max(1, static_cast<int>(std::ceil(15.0 * std::clamp((0.5 - d) / 0.5, 0.0, 1.0))));
    setBlock(bx, by, bz, registry_->with(b, "power", std::to_string(power)));
    if (byPlayer) {
        AdvancementContext c;
        c.number("signal_strength", power).number("projectile.distance.horizontal", std::hypot(to[0] - player_.x, to[2] - player_.z));
        advancementEvent("target_hit", std::move(c));
    }
    redstone_->later(bx, by, bz, kind == Projectile::Kind::Arrow ? 20 : 8);
}

}  // namespace falcon
