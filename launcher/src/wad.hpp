#pragma once

#include "http.hpp"
#include "resources.hpp"
#include "result.hpp"

#include <filesystem>
#include <vector>

namespace launcher {

// The Falcon channel for the Wii Menu: a WAD whose program starts sd:/apps/falcon_game/boot.dol (ports/wii/make_wad.py, which this follows).
constexpr const char* kChannelFile = "wad/Firecrest.wad";  // (where WAD managers look)

// Nintendo's public certificates, which every WAD carries: from its update server, kept in `work`.
[[nodiscard]] Result<std::vector<unsigned char>> wiiCertificates(HttpClient& http, const std::filesystem::path& work);

// `contents`: what make_wad.py --contents wrote. Fakesigned: a WAD manager with an IOS that takes such titles installs it.
[[nodiscard]] Result<std::vector<unsigned char>> channelWad(const Blob& contents, const std::vector<unsigned char>& certificates);

}  // namespace launcher
