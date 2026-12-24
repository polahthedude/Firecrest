#pragma once
// RespawnAnchorBlock.use: what a right click on a respawn anchor does.
namespace falcon {

enum class AnchorUse { Pass, Charge, SetSpawn, Explode };

// Glowstone charges it (to 4); else an empty one does nothing, and a charged one sets the respawn point in the Nether and blows up
// anywhere else.
constexpr AnchorUse respawnAnchorUse(int charges, bool holdsGlowstone, bool inNether) {
    if (holdsGlowstone && charges < 4) return AnchorUse::Charge;
    if (charges <= 0) return AnchorUse::Pass;
    return inNether ? AnchorUse::SetSpawn : AnchorUse::Explode;
}

}  // namespace falcon
