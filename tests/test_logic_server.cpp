// What a server's world needs of the client alone: blocks changed ahead of the server, addresses and checksums of its resource packs, and what is answered.
#include "test_logic.hpp"

#include "falcon/game/block_predictions.hpp"
#include "falcon/game/server_packs.hpp"
#include "falcon/platform/download.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>

void testBlockPredictions() {
    using namespace falcon;
    const std::array<int, 3> at = {1, 64, -3}, other = {2, 64, -3};
    const Block air{}, stone = static_cast<Block>(1), dirt = static_cast<Block>(10);
    BlockPredictions p;
    LCHECK(!p.serverSays(at, stone));  // nothing was changed here: shown at once
    p.changing(at, 1, air, {0.5, 65.0, 0.5});
    LCHECK(p.serverSays(at, air) && !p.serverSays(other, air));  // (the server's word on the time before)
    p.changing(at, 2, stone, {9.0, 9.0, 9.0});  // changed again: what the server has there stays as it was
    int applied = 0;
    p.acknowledge(1, [&](const auto&, const auto&, bool) { ++applied; });
    LCHECK(applied == 0 && p.waiting() == 1);
    LCHECK(p.serverSays(at, dirt));
    p.acknowledge(2, [&](const std::array<int, 3>& where, const BlockPredictions::Held& held, bool moveBack) {
        ++applied;
        LCHECK(where == at && held.server == dirt && moveBack && held.player[1] == 65.0);
    });
    LCHECK(applied == 1 && p.waiting() == 0 && !p.serverSays(at, stone));
    p.changing(at, 2, stone, {});  // an act that is answered already holds nothing
    LCHECK(p.waiting() == 0);
    p.changing(at, 3, stone, {});
    p.teleported(3);  // moved by the server since: not put back
    p.acknowledge(3, [&](const auto&, const auto&, bool moveBack) { applied += moveBack ? 100 : 1; });
    LCHECK(applied == 2);
}

void testServerPacks() {
    using namespace falcon;
    WebUrl u;
    LCHECK(parseWebUrl("https://packs.example.net/a/b.zip?x=1#top", u) && u.secure && u.host == "packs.example.net" && u.port == 443 && u.path == "/a/b.zip?x=1");
    LCHECK(parseWebUrl("HTTP://10.0.0.1:8080", u) && !u.secure && u.host == "10.0.0.1" && u.port == 8080 && u.path == "/");
    LCHECK(parseWebUrl("http://a.example?q", u) && u.path == "/?q");
    LCHECK(!parseWebUrl("file:///c:/x.zip", u) && !parseWebUrl("level://x", u) && !parseWebUrl("https://", u) && !parseWebUrl("http://a:99999/", u) && !parseWebUrl("http://a b/", u) &&
          !parseWebUrl("http://a/\r\nHost: b", u) && !parseWebUrl("http://me@a/", u));
    const auto file = std::filesystem::temp_directory_path() / "falcon_sha1_test";
    const auto sum = [&](const std::string& text) {
        std::ofstream(file, std::ios::binary) << text;
        return sha1OfFile(file);
    };
    LCHECK(sum("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    LCHECK(sum("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    LCHECK(sum(std::string(1000000, 'a')) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");  // (FIPS 180's long one)
    std::filesystem::remove(file);
    LCHECK(sha1OfFile(file).empty());

    std::vector<PackAnswer> said;
    int applied = 0;
    ServerPacks packs(std::filesystem::temp_directory_path() / "falcon_packs_test");
    packs.answer = [&](const PackId&, PackAnswer a) { said.push_back(a); };
    packs.apply = [&](ServerPacks::Sources) { ++applied; };
    ServerPackOffer offer;
    offer.url = "ftp://a/b";
    packs.push(offer);
    LCHECK(said == std::vector<PackAnswer>{PackAnswer::InvalidUrl} && !packs.busy());
    offer.url = "http://127.0.0.1:1/none.zip";
    said.clear();
    packs.push(offer);
    LCHECK(said == std::vector<PackAnswer>{PackAnswer::Accepted} && packs.busy());
    packs.pop(offer.id);  // taken off before it came
    LCHECK((said == std::vector<PackAnswer>{PackAnswer::Accepted, PackAnswer::Discarded}) && !packs.busy());
    packs.update();
    LCHECK(applied == 0);
}
