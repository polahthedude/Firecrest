#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace falcon {

using PackId = std::array<std::uint8_t, 16>;

// A resource pack a server asks the player to put on.
struct ServerPackOffer {
    PackId id{};
    std::string url, hash;  // the hash: SHA-1 in hex, or nothing
    bool required = false;
    std::string prompt;  // the server's own words; may be empty
};

// What is answered (ServerboundResourcePackPacket.Action), by its number.
enum class PackAnswer { Loaded = 0, Declined = 1, FailedDownload = 2, Accepted = 3, Downloaded = 4, InvalidUrl = 5, FailedReload = 6, Discarded = 7 };

}  // namespace falcon
