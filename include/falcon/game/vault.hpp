#pragma once
// VaultBlockEntity.tryInsertKey: what a right click on a vault does with what is in the hand.
#include <string_view>

namespace falcon {

enum class VaultUse { Pass, WrongKey, Rewarded, Unlock };

// An ominous vault takes the ominous key, one whose config names a `key` that one; each player is rewarded by a vault once.
constexpr VaultUse vaultUse(std::string_view held, bool ominous, bool rewarded, std::string_view key = {}) {
    if (held.empty()) return VaultUse::Pass;
    if (held != (!key.empty() ? key : ominous ? "ominous_trial_key" : "trial_key")) return VaultUse::WrongKey;
    return rewarded ? VaultUse::Rewarded : VaultUse::Unlock;
}

}  // namespace falcon
