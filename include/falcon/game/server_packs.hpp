#pragma once

#include "falcon/assets/resource_source.hpp"
#include "falcon/net/pack_offer.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// ServerPackManager: the packs of the server the player is on. They are fetched one after the other on a thread of its own into `folder` (one with a
// known hash that is there already is not fetched again); once none is on its way the ones that came are put over the player's own, in the order they
// were asked for, and the server hears how each of them went. Every call is the main thread's.
class ServerPacks {
public:
    using Sources = std::vector<std::shared_ptr<const ResourceSource>>;
    std::function<void(const PackId& id, PackAnswer answer)> answer;
    std::function<void(Sources packs)> apply;    // puts these on (and takes off what was on before): loading goes on after it returns
    std::function<bool()> loading;               // whether that is still going on

    explicit ServerPacks(std::filesystem::path folder);
    ~ServerPacks();
    ServerPacks(const ServerPacks&) = delete;
    ServerPacks& operator=(const ServerPacks&) = delete;

    void push(const ServerPackOffer& offer);  // the player agreed (an offer that takes the place of one with its id does so)
    void pop(const std::optional<PackId>& id);  // the server takes one off, or all
    void clear();  // the server is left: nobody is told
    void update();  // once a frame
    [[nodiscard]] bool busy() const;  // one is being fetched or put on
    [[nodiscard]] std::uint64_t bytesDone() const;  // of the one being fetched

private:
    enum class State { Fetching, Fetched, Applying, On };
    struct Pack {
        ServerPackOffer offer;
        State state = State::Fetching;
        std::uint64_t job = 0;
        std::shared_ptr<const ResourceSource> source;
    };
    struct Shared;
    void send(const PackId& id, PackAnswer what) const {
        if (answer) answer(id, what);
    }
    void applyNow();

    std::filesystem::path folder_;
    std::vector<Pack> packs_;
    std::uint64_t nextJob_ = 0;
    bool changed_ = false;   // the packs that are on are not the ones that should be
    bool applying_ = false;
    std::shared_ptr<Shared> shared_;
};

}  // namespace falcon
