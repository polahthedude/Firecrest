// GameSession: the parts of the HUD that are not there all the time: saved hotbars, a new player's hints, the locator bar and a spectator's menu.
#include "game_session_internal.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/game/hud_extras.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <cmath>

namespace falcon {

namespace {
constexpr std::uint32_t kTeamColors[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                           0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};

double nowMillis() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace

// ---- models in screens ----

namespace {
Matrix4f turnX(float a) {
    Matrix4f m = Matrix4f::identity();
    m.m[5] = m.m[10] = std::cos(a), m.m[6] = std::sin(a), m.m[9] = -std::sin(a);
    return m;
}
Matrix4f halfTurnZ() {
    Matrix4f m = Matrix4f::identity();
    m.m[0] = m.m[5] = -1.0f;
    return m;
}
}  // namespace

// The figure goes straight into the frame, in the nearest twentieth of the depth: in front of whatever the world left there.
void GameSession::drawInScreen(GuiGraphics& g, int x0, int y0, int x1, int y1, float scale, float down, const Matrix4f& turn,
                               const std::function<void(const Matrix4f&, const std::array<double, 3>&)>& draw) {
    float cx = 0.0f, cy = 0.0f, ex = 0.0f, ey = 0.0f;
    g.pose().apply(static_cast<float>(x0 + x1) / 2.0f, static_cast<float>(y0 + y1) / 2.0f, cx, cy);
    g.pose().apply(static_cast<float>(x0 + x1) / 2.0f + scale, static_cast<float>(y0 + y1) / 2.0f, ex, ey);
    const float s = ex - cx;  // (the screens are never turned)
    int viewport[4] = {0, 0, 1, 1};
    g.renderer().size(viewport[2], viewport[3]);
    const float w = static_cast<float>(viewport[2]), h = static_cast<float>(viewport[3]);
    static constexpr double kBack = 10.0;  // blocks: where the eye is (what lies on a surface is drawn a little towards it)
    Matrix4f place = Matrix4f::identity();
    place.m[0] = 2.0f * s / w, place.m[12] = 2.0f * cx / w - 1.0f;
    place.m[5] = -2.0f * s / h, place.m[13] = 1.0f - 2.0f * (cy + s * down) / h;
    place.m[10] = 0.0125f, place.m[14] = -0.95f;
    Matrix4f eye = Matrix4f::identity();
    eye.m[14] = static_cast<float>(-kBack);
    g.renderer().enableScissor(x0, y0, x1, y1);
    {
        const UiModels lit;
        draw(place * turn * eye, {0.0, 0.0, -kBack});
    }
    g.renderer().disableScissor();
    g.renderer().restoreState();
}

// InventoryScreen.extractEntityInInventoryFollowsMouse
void GameSession::drawPlayerPreview(GuiGraphics& g, int x0, int y0, int x1, int y1, float scale, float mouseX, float mouseY) {
    if (!body_ || !ready_) return;
    const float turnY = std::atan((static_cast<float>(x0 + x1) / 2.0f - mouseX) / 40.0f) * 20.0f, turnUp = std::atan((static_cast<float>(y0 + y1) / 2.0f - mouseY) / 40.0f) * 20.0f;
    BodyPose pose = selfPose();
    pose.position = {0.0, 0.0, 0.0};
    pose.scale = 1.0f;
    pose.sleeping = false;
    pose.bodyYaw = 180.0f + turnY;
    pose.headYaw = turnY;
    pose.headPitch = -turnUp;
    const float height = static_cast<float>(player_.boundingBox().maxY - player_.boundingBox().minY) / static_cast<float>(std::max(player_.attributes.scale, 0.01));
    drawInScreen(g, x0, y0, x1, y1, scale, height / 2.0f + 0.0625f, halfTurnZ() * turnX(turnUp * 0.017453293f), [&](const Matrix4f& viewProj, const std::array<double, 3>& cam) {
        BodyHands hands;
        body_->render(viewProj, cam, pose, &hands);
        drawSelfItems(viewProj, hands, 15, 15);
    });
}

// LCE's little figure in the top left corner: there while the player sprints, sneaks, swims, crawls, glides or flies, and for half a second after.
// It moves as they do, turned a little to its left; its head turns with theirs.
void GameSession::drawCornerFigure(GuiGraphics& g) {
    if (!consoleStyle || !services_.options.animatedCharacter || !body_ || info_.gameType == 3 || sleeping()) return;
    const double now = nowMillis();
    const bool lying = player_.isFallFlying() || player_.isVisuallySwimming();
    if (player_.sprinting || player_.sneaking || player_.flying || lying) figureUntil_ = now + 450.0;
    if (now >= figureUntil_) return;
    BodyPose pose = selfPose();
    pose.position = {0.0, 0.0, 0.0};
    pose.scale = 1.0f;
    pose.bodyYaw = 165.0f;
    if (!player_.isFallFlying()) pose.headPitch = -2.5f;
    constexpr float kScale = 16.0f;  // (units a block: it is 29 high)
    const int left = consolePromptLeft(g, g.guiWidth()), top = secondScreen.there() ? underBars() : 4;  // (there the hearts are in the corner)
    drawInScreen(g, left, top, left + 34, top + 40, kScale, lying ? 0.4f : 0.96f, halfTurnZ() * turnX(-0.0873f), [&](const Matrix4f& viewProj, const std::array<double, 3>& cam) {
        BodyHands hands;
        body_->render(viewProj, cam, pose, &hands);
        drawSelfItems(viewProj, hands, 15, 15);
    });
}

// SmithingScreen: the stand turned by 210 degrees, seen from 25 degrees above; what is not armour is in its left hand.
void GameSession::drawSmithingStand(GuiGraphics& g, int x0, int y0, int x1, int y1, const ItemStack& result) {
    if (!mobs_) return;
    MobPose pose;
    pose.bodyYaw = 210.0f;
    pose.standFlags = 4 | 8;
    bool worn = false;
    if (!result.isEmpty()) {
        static constexpr EquipSlot kSlots[4] = {EquipSlot::Head, EquipSlot::Chest, EquipSlot::Legs, EquipSlot::Feet};
        for (std::size_t i = 0; i < 4; ++i) {
            if (result.type().armorSlot != kSlots[i]) continue;
            worn = true;
            pose.armor[i] = result.type().name, pose.armorFoil[i] = hasFoil(result), pose.armorTrim[i] = armorTrim(result), pose.armorTint[i] = result.tintColor;
        }
    }
    drawInScreen(g, x0, y0, x1, y1, 25.0f, 1.0f, turnX(0.43633232f) * halfTurnZ(), [&](const Matrix4f& viewProj, const std::array<double, 3>& cam) {
        BodyHands hands;
        mobs_->render(viewProj, cam, "armor_stand", pose, &hands);
        if (!worn && !result.isEmpty() && hands.valid) hand_.renderItemInHand(renderer_, viewProj, result, hands.left, true, 15, 15);
    });
}

// ---- saved hotbars ----

SavedHotbars& GameSession::savedHotbars() {
    if (!savedHotbars_.loaded) savedHotbars_.load(services_.gameDir / "hotbar.nbt");
    return savedHotbars_;
}

std::string GameSession::keyLabel(const char* action) const { return keyDisplayName(services_.options.keyBindings.key(keyMappingIndex(action)), services_.language); }

// What the tab lists: a saved hotbar's items, and for one not saved yet a paper in its own place that says how.
std::vector<ItemStack> GameSession::savedHotbarItems() {
    std::vector<ItemStack> out;
    const auto paper = itemRegistry().find("paper");
    for (int i = 0; i < 9; ++i) {
        const SavedHotbars::Row& row = savedHotbars().rows[static_cast<std::size_t>(i)];
        const bool empty = SavedHotbars::empty(row);
        for (int k = 0; k < 9; ++k) {
            ItemStack s = row[static_cast<std::size_t>(k)];
            if (empty && k == i && paper) {
                s = ItemStack(*paper, 1);
                s.components = "{\"minecraft:creative_slot_lock\":{}}";
                s.customName = "\xC2\xA7r" + formatLanguageString(services_.language.get("inventory.hotbarInfo"), {keyLabel("key.saveToolbarActivator"), keyLabel(format("key.hotbar.%d", i + 1).c_str())});
            }
            out.push_back(std::move(s));
        }
    }
    return out;
}

// CreativeModeInventoryScreen.handleHotbarLoadOrSave
void GameSession::useSavedHotbar(int number, bool save) {
    SavedHotbars::Row& row = savedHotbars().rows[static_cast<std::size_t>(number)];
    if (!save) {
        for (int i = 0; i < 9; ++i) inventory_.setItem(i, row[static_cast<std::size_t>(i)]);  // (a server hears of it at the next tick: syncCreativeSlots)
        return;
    }
    for (int i = 0; i < 9; ++i) row[static_cast<std::size_t>(i)] = inventory_.item(i);
    if (!savedHotbars_.save(services_.gameDir / "hotbar.nbt")) falcon::log::line("could not write hotbar.nbt\n");
    setActionBar(formatLanguageString(services_.language.get("inventory.hotbarSaved"), {keyLabel("key.loadToolbarActivator"), keyLabel(format("key.hotbar.%d", number + 1).c_str())}));
}

// ---- hints ----

// ponytail: only in the PC look. The console look has the button hints under the hotbar, and these name keys and a mouse.
void GameSession::tickTutorial() {
    if (consoleStyle || pinnedPose_ || !ready_) return;
    if (!tutorialStarted_) tutorialStarted_ = true, tutorial_.start(services_.options.tutorialStep);
    if (tutorial_.step() == Tutorial::Step::None) return;
    const auto tree = [](std::string_view n) { return n.ends_with("_log") || n.ends_with("_wood") || n.ends_with("_stem") || n.ends_with("_hyphae"); };
    Tutorial::Seen seen;
    seen.survival = info_.gameType == 0;
    seen.inventoryOpen = false;
    seen.moved = std::hypot(player_.x - player_.xo, player_.z - player_.zo) > 0.01 || player_.y > player_.yo + 0.01;  // (a key held against a wall does not count)
    seen.turned = std::abs(player_.yaw - tutorialLook_[0]) > 0.01f || std::abs(player_.pitch - tutorialLook_[1]) > 0.01f;
    tutorialLook_ = {player_.yaw, player_.pitch};
    if (target_) {
        const std::string& at = registry_->type(renderer_.level().block(target_->x, target_->y, target_->z)).name;
        seen.atTree = tree(at) || at.ends_with("_leaves") || at.ends_with("wart_block");
        if (tree(at)) seen.digging = std::min(digProgress_, 0.99f);
    }
    for (int i = 0; i < Inventory::kSize; ++i) {
        const ItemStack& s = inventory_.item(i);
        if (s.isEmpty()) continue;
        const std::string& n = s.type().name;
        seen.hasLog = seen.hasLog || tree(n);
        seen.hasTree = seen.hasTree || tree(n) || n.ends_with("_leaves") || n.ends_with("wart_block");
        seen.hasPlanks = seen.hasPlanks || n.ends_with("_planks");
    }
    if (seen.hasLog && tutorial_.step() == Tutorial::Step::PunchTree && tutorialDug_) seen.digging = 1.0f;
    tutorialDug_ = seen.digging > 0.0f;
    if (tutorialInventory_) seen.inventoryOpen = true, tutorialInventory_ = false;
    if (tutorial_.tick(seen)) services_.options.tutorialStep = tutorial_.name();  // (saved with the other options)
}

void GameSession::renderTutorial(GuiGraphics& g, int guiWidth, float y, double now) {
    const Tutorial::Hint wanted = consoleStyle ? Tutorial::Hint::None : tutorial_.hint();
    if (tutorialToast_.hint == Tutorial::Hint::None && wanted == Tutorial::Hint::None) return;
    auto& t = tutorialToast_;
    if (t.hint == Tutorial::Hint::None) {
        t = {wanted, now, false, 0.0f};
        playWorldSound("ui.toast.in", SoundSource::Master, 1.0f, 1.0f);
    }
    if (!t.leaving && wanted != t.hint) {
        t.leaving = true, t.since = now;
        playWorldSound("ui.toast.out", SoundSource::Master, 1.0f, 1.0f);
    }
    const double way = std::clamp((now - t.since) / 600.0, 0.0, 1.0);
    if (t.leaving && way >= 1.0) {
        t = {};
        return;
    }
    if (hudHidden_) return;
    const double portion = t.leaving ? 1.0 - way * way : 1.0 - (1.0 - way) * (1.0 - way);
    static constexpr const char* kKeys[7] = {"", "move", "look", "find_tree", "punch_tree", "open_inventory", "craft_planks"};
    static constexpr const char* kIcons[7] = {"", "movement_keys", "mouse", "tree", "tree", "recipe_book", "wooden_planks"};
    const auto n = static_cast<std::size_t>(t.hint);
    const std::string key = std::string("tutorial.") + kKeys[n];
    const std::string title = formatLanguageString(services_.language.get(key + ".title"), {keyLabel("key.forward"), keyLabel("key.left"), keyLabel("key.back"), keyLabel("key.right")});
    const std::string words = formatLanguageString(services_.language.get(key + ".description"),
                                                   {keyLabel(t.hint == Tutorial::Hint::Move ? "key.jump" : t.hint == Tutorial::Hint::PunchTree ? "key.attack" : "key.inventory")});
    std::vector<std::string> lines = wrapText(g.font(), title, 126);
    const std::size_t titleLines = lines.size();
    for (std::string& l : wrapText(g.font(), words, 126)) lines.push_back(std::move(l));
    const int rows = std::max(static_cast<int>(lines.size()), 2), height = 10 + 11 * rows;
    g.pushPose();
    g.pose().translate(static_cast<float>(guiWidth) - 160.0f * static_cast<float>(portion), y);
    g.blitSprite("toast/tutorial", 0, 0, 160, height);
    g.blitSprite(std::string("toast/") + kIcons[n], 6, 6, 20, 20);
    const float top = 7.0f + static_cast<float>((rows - static_cast<int>(lines.size())) * 11) / 2.0f;
    for (std::size_t i = 0; i < lines.size(); ++i) g.text(lines[i], 30.0f, top + 11.0f * static_cast<float>(i), i < titleLines ? 0xFF500050u : 0xFF000000u, false);
    if (const float p = tutorial_.progress(); p >= 0.0f && !t.leaving) {
        const bool grows = p >= t.bar;
        t.bar += (std::min(p, 1.0f) - t.bar) * 0.2f;
        g.fill(3, height - 4, 157, height - 3, 0xFFFFFFFFu);
        g.fill(3, height - 4, 3 + static_cast<int>(154.0f * std::clamp(t.bar, 0.0f, 1.0f)), height - 3, grows ? 0xFF005500u : 0xFF550000u);
    }
    g.popPose();
}

// ---- the locator bar ----

// The dots there are to show: a server's waypoints, or the mobs of this world that /attribute gave a waypoint_transmit_range (a player's own is never shown to them).
std::vector<GameSession::LocatorDot> GameSession::locatorDots() {
    std::vector<LocatorDot> out;
    const auto colorOf = [](std::uint32_t hash) {  // (a waypoint without a colour takes its name's, made bright)
        const int r = hash >> 16 & 255, gr = hash >> 8 & 255, b = hash & 255, top = std::max({r, gr, b, 1});
        const auto bright = [&](int c) { return static_cast<std::uint32_t>(std::lround(static_cast<double>(c) * 229.5 / top)); };
        return bright(r) << 16 | bright(gr) << 8 | bright(b);
    };
    const auto hashOf = [](const net::Uuid& id) {
        std::uint32_t h = 0;
        for (std::size_t i = 0; i < id.size(); ++i) h ^= static_cast<std::uint32_t>(id[i]) << (24 - 8 * (i % 4));
        return h;
    };
    const auto dot = [&](double x, double y, double z) {
        LocatorDot d;
        d.at = {x, y, z};
        d.distance = std::sqrt((x - player_.x) * (x - player_.x) + (y - player_.y) * (y - player_.y) + (z - player_.z) * (z - player_.z));
        return d;
    };
    if (remote_) {
        for (const net::Waypoint& w : remote_->waypoints()) {
            if (w.name.empty() && w.id == remote_->selfId()) continue;
            LocatorDot d;
            if (w.kind == net::Waypoint::Kind::Block) {
                d = dot(w.x + 0.5, w.y + 0.5, w.z + 0.5);
                for (const auto& [id, p] : remote_->players()) {  // (near its waypoint the player itself is followed: it moves more smoothly)
                    if (w.name.empty() && p.id == w.id && std::abs(p.x - w.x) + std::abs(p.y - w.y) + std::abs(p.z - w.z) <= 4.0) {
                        const auto between = [this](double o, double n) { return o + (n - o) * partialTick_; };
                        d.at = {between(p.xo, p.x), between(p.yo, p.y) + 1.62, between(p.zo, p.z)};
                    }
                }
            } else if (w.kind == net::Waypoint::Kind::Chunk) {
                d = dot(w.x * 16 + 8.5, player_.y, w.z * 16 + 8.5);
                d.level = true;
            } else if (w.kind == net::Waypoint::Kind::Angle) {
                d.yaw = w.angle * 57.29578f, d.level = true, d.distance = 1.0e9;
            } else {
                continue;
            }
            std::uint32_t name = 0;
            for (const char c : w.name) name = name * 31 + static_cast<unsigned char>(c);
            d.color = w.color >= 0 ? static_cast<std::uint32_t>(w.color) : colorOf(w.name.empty() ? hashOf(w.id) : name);
            d.bowtie = w.style == "minecraft:bowtie";
            out.push_back(d);
        }
    } else if (mobSim_ && gameRuleOn("locator_bar")) {
        for (const auto& [id, changes] : cmd_.attributes) {
            const auto sends = changes.find("waypoint_transmit_range");
            const Mob* m = id != 0 && sends != changes.end() ? mobSim_->find(id) : nullptr;
            if (m == nullptr || m->dead()) continue;
            LocatorDot d = dot(m->xo + (m->x - m->xo) * partialTick_, m->yo + (m->y - m->yo) * partialTick_ + (m->eyeY() - m->y), m->zo + (m->z - m->zo) * partialTick_);
            if (d.distance > sends->second.apply(0.0, 0.0)) continue;
            d.color = colorOf(static_cast<std::uint32_t>(id) * 2654435761u);
            out.push_back(d);
        }
    }
    std::sort(out.begin(), out.end(), [](const LocatorDot& a, const LocatorDot& b) { return a.distance > b.distance; });
    return out;
}

// LocatorBar: in the experience bar's place, a dot for each waypoint within 60 degrees of where the player looks, and an arrow when it is above or below the picture.
void GameSession::drawLocatorBar(GuiGraphics& g, const std::vector<LocatorDot>& dots, int guiWidth, int guiHeight) {
    const Camera cam = camera();
    const int top = secondScreen.there() ? 1 : guiHeight - 29, middle = static_cast<int>(std::ceil(static_cast<float>(guiWidth - 9) / 2.0f));
    g.blitSprite("hud/locator_bar_background", guiWidth / 2 - 91, top, 182, 5);
    constexpr double kRad = 0.017453292519943295;
    const double yaw = cam.look.yaw * kRad, pitch = cam.look.pitch * kRad, half = std::tan(cam.fov * 0.5 * kRad);
    for (const LocatorDot& d : dots) {
        const double dx = d.at[0] - cam.x, dy = d.at[1] - cam.y, dz = d.at[2] - cam.z;
        double turn = (d.yaw ? static_cast<double>(*d.yaw) : std::atan2(-dx, dz) / kRad) - cam.look.yaw;
        turn -= 360.0 * std::floor((turn + 180.0) / 360.0);
        if (turn <= -60.0 || turn > 60.0) continue;
        const int x = middle + static_cast<int>(std::floor(turn * 173.0 / 2.0 / 60.0));
        int picture = waypointPicture(d.distance, d.bowtie ? 64 : 128, 332, d.bowtie ? 5 : 4);
        const std::string name = d.bowtie && picture == 0 ? "bowtie" : "default_" + std::to_string(d.bowtie ? picture - 1 : picture);
        g.blitSprite("hud/locator_bar_dot/" + name, x, top - 2, 9, 9, 0xFF000000u | d.color);
        double height = 0.0;  // on the picture: over 1 above it, under -1 below
        if (d.level) {
            height = std::tan(std::clamp(pitch, -1.5707, 1.5707)) / half;
        } else {
            const double ahead = -std::sin(yaw) * std::cos(pitch) * dx - std::sin(pitch) * dy + std::cos(yaw) * std::cos(pitch) * dz;
            const double up = -std::sin(yaw) * std::sin(pitch) * dx + std::cos(pitch) * dy + std::cos(yaw) * std::sin(pitch) * dz;
            height = ahead > 0.0 ? up / (ahead * half) : up > 0.0 ? 2.0 : -2.0;
        }
        if (std::abs(height) <= 1.0) continue;
        const int frame = static_cast<int>(playerAgeTicks_) % 14 < 10 ? 0 : 5;
        const Texture2D& arrow = g.sprite(height > 0.0 ? "hud/locator_bar_arrow_up" : "hud/locator_bar_arrow_down");
        g.blit(arrow, x + 1, top + (height > 0.0 ? -6 : 6), 0.0f, static_cast<float>(frame), 7, 5, 7, 10);
    }
}

// ---- spectating ----

void GameSession::openSpectatorMenu() {
    std::vector<SpectatorMenu::Entry> players, teams;
    if (remote_) {
        std::map<std::string, SpectatorMenu::Entry> byTeam;
        for (const net::TabEntry& e : remote_->tabList(1000)) {
            if (e.gameMode == 3 || e.id == remote_->selfId()) continue;
            players.push_back({e.name, e.id, -1, {}});
            if (const net::TeamInfo* team = remote_->teamOfPlayer(e.name)) {
                SpectatorMenu::Entry& t = byTeam[team->name];
                t.name = team->name, t.color = team->color, t.id = e.id;  // ponytail: the team's short name, and the face of its last player
                t.members.push_back(players.back());
            }
        }
        std::sort(players.begin(), players.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
        for (auto& [name, t] : byTeam) teams.push_back(std::move(t));
    }
    spectatorMenu_.open(std::move(players), std::move(teams), nowMillis());
}

void GameSession::useSpectatorSlot(int slot) {
    if (!spectatorMenu_.shown) return openSpectatorMenu();
    if (slot < 0) return;
    if (const auto to = spectatorMenu_.choose(slot, nowMillis()); to && remote_) remote_->sendTeleportToEntity(*to);
}

void GameSession::drawSpectatorMenu(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!spectatorMenu_.shown) return;
    const float alpha = spectatorMenu_.alpha(nowMillis());
    if (alpha <= 0.0f) {
        spectatorMenu_.shown = false;
        return;
    }
    const auto a = static_cast<std::uint32_t>(std::lround(alpha * 255.0f)) << 24;
    const int left = guiWidth / 2 - 91, y = static_cast<int>(std::floor(static_cast<float>(guiHeight) - 22.0f * alpha));
    g.blitSprite("hud/hotbar", left, y, 182, 22, a | 0xFFFFFFu);
    if (spectatorMenu_.selected >= 0) g.blitSprite("hud/hotbar_selection", left - 1 + spectatorMenu_.selected * 20, y - 1, 24, 23, a | 0xFFFFFFu);
    using Slot = SpectatorMenu::Slot;
    const auto pictureOf = [](Slot s) {
        return s == Slot::Close ? "spectator/close" : s == Slot::Back ? "spectator/scroll_left" : s == Slot::Next ? "spectator/scroll_right" : s == Slot::Players ? "spectator/teleport_to_player" : "spectator/teleport_to_team";
    };
    for (int i = 0; i < 9; ++i) {
        const Slot what = spectatorMenu_.slot(i);
        if (what == Slot::Empty) continue;
        const bool usable = spectatorMenu_.usable(i);
        const int x = left + 3 + i * 20;
        const std::uint32_t tint = a | (usable ? 0xFFFFFFu : 0x404040u);
        if (const SpectatorMenu::Entry* e = what == Slot::Entry ? spectatorMenu_.entry(i) : nullptr) {
            if (!e->members.empty() && e->color >= 0) g.fill(x + 1, y + 4, x + 15, y + 18, a | kTeamColors[e->color & 15]);
            drawPlayerFace(g, e->id, x + 2, y + 5, 12, tint);
        } else {
            g.blitSprite(pictureOf(what), x, y + 3, 16, 16, tint);
        }
        if (usable) {
            const std::string key = keyLabel(format("key.hotbar.%d", i + 1).c_str());
            g.text(key, static_cast<float>(x + 17 - g.textWidth(key)), static_cast<float>(y + 12), a | 0xFFFFFFu);
        }
    }
    const char* words = "";
    std::string name;
    switch (spectatorMenu_.slot(spectatorMenu_.selected)) {
        case Slot::Empty:
            words = spectatorMenu_.page == SpectatorMenu::Page::Root ? "spectatorMenu.root.prompt" : spectatorMenu_.page == SpectatorMenu::Page::Teams ? "spectatorMenu.team_teleport.prompt" : "spectatorMenu.teleport.prompt";
            break;
        case Slot::Close: words = "spectatorMenu.close"; break;
        case Slot::Back: words = "spectatorMenu.previous_page"; break;
        case Slot::Next: words = "spectatorMenu.next_page"; break;
        case Slot::Players: words = "spectatorMenu.teleport"; break;
        case Slot::Teams: words = "spectatorMenu.team_teleport"; break;
        case Slot::Entry: name = spectatorMenu_.entry(spectatorMenu_.selected)->name; break;
    }
    if (name.empty()) name = services_.language.get(words);
    g.text(name, static_cast<float>((guiWidth - g.textWidth(name)) / 2), static_cast<float>(guiHeight - 35), a | 0xFFFFFFu);
}

// PlayerFaceRenderer: the face from the player's own skin once it is here, else from the default skin their id gives.
void GameSession::drawPlayerFace(GuiGraphics& g, const net::Uuid& id, int x, int y, int size, std::uint32_t tint) {
    static constexpr const char* kDefaultSkins[9] = {"alex", "ari", "efe", "kai", "makena", "noor", "steve", "sunny", "zuri"};
    const Texture2D* skin = nullptr;
    if (const net::SkinInfo* own = remote_ ? remote_->skinOf(id) : nullptr) {
        if (const auto texture = skinTextures_.find(own->hash); texture != skinTextures_.end()) skin = texture->second.get();
        else remote_->wantSkin(id);
    }
    if (skin == nullptr) {
        const int index = net::defaultSkinOf(id);
        skin = &g.textures().get(std::string("entity/player/") + (index < 9 ? "slim/" : "wide/") + kDefaultSkins[index % 9] + ".png");
    }
    g.blit(*skin, x, y, 8.0f, 8.0f, size, size, 8, 8, 64, 64, tint);
    g.blit(*skin, x, y, 40.0f, 8.0f, size, size, 8, 8, 64, 64, tint);
}

}  // namespace falcon
