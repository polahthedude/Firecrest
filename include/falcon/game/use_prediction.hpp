#pragma once

#include "falcon/net/multiplayer_client.hpp"
#include "falcon/world/item_stack.hpp"

#include <functional>
#include <string>
#include <string_view>

// What a right click does on a server, as the game itself guesses it before the server answers: whether the off hand is tried after the main one,
// and whether the arm swings at once.
namespace falcon {

// InteractionResult: Success swings the arm here, Consume leaves that to the server; both end the click. Pass goes on to the next thing to try. Fail
// ends the click when a block or thing gave it, and only the hand's go when the item did.
enum class UseResult { Pass, Fail, Consume, Success };

struct UseHand {
    const ItemStack* held = nullptr;  // in the hand whose go it is
    bool offHand = false;
    bool sneaking = false;
    bool creative = false;
    int self = 0;                     // the player's own entity number, and account
    net::Uuid id{};
    [[nodiscard]] std::string_view item() const { return held == nullptr || held->isEmpty() ? std::string_view() : std::string_view(held->type().name); }
};

// Entity.interact and the kinds' own (mobInteract): `kind` is the entity type's name ("player" for one). `ridden`: something sits on it.
[[nodiscard]] UseResult predictEntityUse(std::string_view kind, const net::RemotePlayer& thing, bool ridden, const UseHand& hand);

// BlockState.useItemOn, then useWithoutItem for the main hand. `property` reads one of the block's own.
[[nodiscard]] UseResult predictBlockUse(std::string_view block, const std::function<std::string_view(const char*)>& property, const UseHand& hand, int face = 1);

// Item.useOn for what is no block: a tool on what it works on, a spawn egg, a dye on nothing. `up`: the top of the block was clicked; `airAbove`: with air on it.
[[nodiscard]] UseResult predictItemOnBlock(std::string_view block, const std::function<std::string_view(const char*)>& property, const UseHand& hand, int face, bool airAbove);

struct ItemUse {
    bool canEat = false;    // Player.canEat of the food in the hand
    bool hasArrow = false;  // something to shoot
    bool seesFluid = false; // water or lava in reach (a bucket, a bottle, a boat, a lily pad)
    bool gliding = false;
    bool onBlock = false;   // aimed at a block
};
// Item.use.
[[nodiscard]] UseResult predictItemUse(const UseHand& hand, const ItemUse& how);

// Whether using it is holding it (LivingEntity.startUsingItem): letting go is told to the server.
[[nodiscard]] bool heldInUse(const ItemStack& stack);

}  // namespace falcon
