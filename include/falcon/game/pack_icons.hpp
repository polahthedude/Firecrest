#pragma once

#include "falcon/assets/resource_manager.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// The item pictures of the resource packs that are on: made behind the game when the set of packs changes, kept in
// <game folder>/falcon_cache/icons, one file per set (render/icon_cache.hpp), and used from there the next time.
namespace falcon {

struct ScreenServices;

// The block and item registries from the game's data, read once and shared with the worlds (game_session.cpp). Any thread.
void loadGameRegistries(const ScreenServices& services, const ResourceManager& resources);

class PackIcons {
public:
    static constexpr std::size_t kKept = 8;  // sets of packs whose pictures stay on the card (~2 MB each at 32 pixels)

    enum class Stage { Off, Looking, Reading, Making, Done, Failed };  // Off: no pack that changes items is on
    struct Progress {
        Stage stage = Stage::Off;
        int done = 0, total = 0;
        bool cached = false;  // Done: from the card, nothing was made
        std::string error;    // Failed: why
        bool missing = false;  // Done, on a console: a pack has no file, so its pictures are drawn as they are seen
    };

    // `load`: the registries (loadGameRegistries), called on the thread that makes the pictures.
    // `readyMade` (a console): nothing is made here, a pack's file is there or it is not (packIconFile, in `folder` or the data's pack_icons).
    PackIcons(std::filesystem::path folder, std::string version, std::function<void(const ResourceManager&)> load, bool readyMade = false);
    ~PackIcons();
    PackIcons(const PackIcons&) = delete;
    PackIcons& operator=(const PackIcons&) = delete;

    // Main thread, once a frame, before anything draws items: `resources` as they are live now, `size` the pixels of a picture.
    // `inWorld`: a world is open. Pictures for which there was no memory beside one are tried once more when it has been left.
    void update(const ResourceManager& resources, int size, bool inWorld);
    [[nodiscard]] Progress progress() const;
    [[nodiscard]] bool working() const;  // pictures are being looked for or made

private:
    struct Job;
    void find(Job& job, const ResourceManager& resources) const;  // (readyMade)
    void run(Job& job, const ResourceManager& resources, int size) const;

    std::filesystem::path folder_;
    std::string version_;
    std::function<void(const ResourceManager&)> load_;

    bool readyMade_ = false;

    ResourceManager::PackList wanted_;  // the packs that change items, held so that none else takes their address
    int size_ = 0;
    bool retried_ = false;  // (once for a set of packs)
    std::unique_ptr<ResourceManager> resources_;  // of `wanted_`, waiting to be worked on (null: nothing waits)
    std::shared_ptr<Job> job_;                    // of the set that is on
    std::shared_ptr<Job> running_;                // the thread's: the same, or one that was cancelled and has not ended
    std::thread thread_;
};

}  // namespace falcon
