#include "falcon/game/pack_icons.hpp"

#include "falcon/game/creative_tabs.hpp"
#include "falcon/platform/system_info.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/icon_cache.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"

#include <chrono>
#include <cstdlib>
#include <new>
#include <system_error>

namespace falcon {
#ifdef __3DS__
void runBehindWorkers();  // (platform_3ds.cpp: this thread on its core after the chunk workers)
#endif
namespace fs = std::filesystem;

namespace {
constexpr const char* kNoMemory = "out of memory";
}

struct PackIcons::Job {
    std::atomic<bool> cancel{false};
    std::atomic<bool> finished{false};
    std::atomic<Stage> stage{Stage::Looking};
    std::atomic<int> done{0}, total{0};
    // Written by the thread before `finished`, read after it.
    std::shared_ptr<const PackPictures> file;
    bool cached = false, missing = false;
    std::string error;
};

PackIcons::PackIcons(fs::path folder, std::string version, std::function<void(const ResourceManager&)> load, bool readyMade)
    : folder_(std::move(folder)), version_(std::move(version)), load_(std::move(load)), readyMade_(readyMade) {}

PackIcons::~PackIcons() {
    if (running_) running_->cancel = true;
    if (thread_.joinable()) thread_.join();
    setPackIcons(nullptr);
}

void PackIcons::update(const ResourceManager& resources, int size, bool inWorld) {
    ResourceManager::PackList packs;
    for (const auto& pack : resources.packs()) {
        if (pack->changesItems()) packs.push_back(pack);
    }
    const bool retry = !inWorld && !retried_ && !thread_.joinable() && job_ && job_->finished.load() && job_->error == kNoMemory;
    if (packs != wanted_ || (size != size_ && !packs.empty()) || retry) {
        retried_ = retry;
        wanted_ = packs;
        size_ = size;
        if (running_) running_->cancel = true;
        job_ = packs.empty() ? nullptr : std::make_shared<Job>();
        resources_ = packs.empty() ? nullptr : std::make_unique<ResourceManager>(resources.withPacks(resources.packs()));
        setPackIcons(nullptr);
    }
    if (job_ && resources_ && readyMade_) {
        find(*job_, *resources_);
        resources_.reset();
        setPackIcons(job_->file);
        return;
    }
    if (thread_.joinable()) {
        if (!running_->finished.load()) return;  // (one at a time: two would not fit a console)
        thread_.join();
        if (running_ == job_) setPackIcons(job_->file);
        running_.reset();
    }
    if (job_ && resources_) {
        running_ = job_;
        try {
            nextThreadMakesChunks(0);  // (a 3DS: core 2, which the main thread is not on; nothing elsewhere)
            thread_ = std::thread([this, job = job_, all = std::shared_ptr<ResourceManager>(std::move(resources_)), pixels = size_] { run(*job, *all, pixels); });
        } catch (const std::system_error&) {  // (no memory for its stack)
            running_.reset();
            job_->error = kNoMemory;
            job_->finished = true;
        }
    }
}

void PackIcons::find(Job& job, const ResourceManager& resources) const {
    auto found = std::make_shared<PackPictures>();
    found->restAsGame = true;
    try {
        for (auto it = wanted_.rbegin(); it != wanted_.rend() && found->restAsGame; ++it) {  // (the uppermost first)
            const std::string stamp = (*it)->stamp(), name = packIconFile(stamp);
            auto file = IconFile::open(folder_ / name);
            if (!file) file = IconFile::open(resources.dataRoot() / "pack_icons" / name);
            log::line("pack icons: %s %s, %zu pictures\n", stamp.c_str(), file ? "ready-made" : "has none: drawn as they are seen (Firecrest Builder makes them)", file ? file->count() : 0);
            if (!file) found->restAsGame = false;  // (what is below it may look otherwise with it)
            else job.done = job.total = job.total + static_cast<int>(file->count()), found->files.push_back(std::move(file));
        }
    } catch (const std::bad_alloc&) {
        found->restAsGame = false;
    }
    job.missing = !found->restAsGame;
    job.cached = true;
    job.file = std::move(found);
    job.finished = true;
}

void PackIcons::run(Job& job, const ResourceManager& resources, int size) const {
#if defined(__3DS__)
    runBehindWorkers();
#elif !defined(FALCON_CONSOLE)
    lowerCurrentThreadPriority();  // (a Wii's threads are below the game's as they are made)
#endif
    const auto since = std::chrono::steady_clock::now();
    try {
        std::vector<std::string> stamps;
        for (const auto& pack : resources.packs()) {
            if (pack->changesItems()) stamps.push_back(pack->stamp());
        }
        const fs::path file = folder_ / iconCacheName(stamps, size, version_);
        for (const std::string& stamp : stamps) log::line("pack icons: %s is for %s\n", file.filename().string().c_str(), stamp.c_str());
        std::error_code ec;
        if (auto there = IconFile::open(file); there && there->size() == size) {
            fs::last_write_time(file, fs::file_time_type::clock::now(), ec);  // (the ones used last are kept)
            job.cached = true;
            job.total = job.done = static_cast<int>(there->count());
            job.file = std::make_shared<PackPictures>(PackPictures{{std::move(there)}, false});
        } else {
            job.stage = Stage::Reading;
            load_(resources);
            const auto blocks = currentBlockRegistry();
            const auto items = currentItemRegistry();
            std::string error;
            const auto tabs = blocks && items ? CreativeTabs::loadFromGameData(resources.dataRoot(), *items, error) : nullptr;
            if (!tabs) {
                job.error = "the game's item data cannot be read: " + error;
            } else {
                trimIconCache(folder_, kKept - 1);  // (before the new one: room on the card)
                // FALCON_LOW_MEM: every model and texture read stays in these two (some MB by the end, more than a Wii has in a world),
                // so they are made anew now and then.
                const int anew = std::getenv("FALCON_LOW_MEM") != nullptr ? 128 : 0;
                std::unique_ptr<BlockModels> models;
                std::unique_ptr<ItemIcons> icons;
                const auto drawer = [&](int made) -> ItemIcons& {
                    if (!icons || (anew != 0 && made % anew == 0 && made != 0)) {
                        icons.reset();
                        models.reset();
                        models = std::make_unique<BlockModels>(resources, *blocks);
                        icons = std::make_unique<ItemIcons>(*models);
                    }
                    return *icons;
                };
                const std::vector<ItemStack> stacks = iconStacks(*tabs, *items);
                job.stage = Stage::Making;
                job.error = writeIconFile(file, size, stacks, drawer, job.done, job.total, job.cancel);
                if (job.error.empty()) {
                    if (auto made = IconFile::open(file)) job.file = std::make_shared<PackPictures>(PackPictures{{std::move(made)}, false});
                    else job.error = "what was written cannot be read back";
                }
            }
        }
    } catch (const std::bad_alloc&) {
        job.error = kNoMemory;
    } catch (const std::exception& e) {
        job.error = e.what();
    }
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
    if (job.cached) log::line("pack icons: %d pictures at %d px from the card\n", job.total.load(), size);
    else log::line("pack icons: %d of %d pictures at %d px in %.2f s%s%s\n", job.done.load(), job.total.load(), size, seconds, job.error.empty() ? "" : ": ", job.error.c_str());
    job.finished = true;
}

PackIcons::Progress PackIcons::progress() const {
    Progress p;
    if (wanted_.empty()) return p;
    if (!job_) {
        p.stage = Stage::Looking;
        return p;
    }
    if (!job_->finished.load()) {
        p.stage = job_->stage.load();
        p.done = job_->done.load();
        p.total = job_->total.load();
        return p;
    }
    p.stage = job_->error.empty() ? Stage::Done : Stage::Failed;
    p.done = job_->done.load();
    p.total = job_->total.load();
    p.cached = job_->cached;
    p.missing = job_->missing;
    p.error = job_->error;
    return p;
}

bool PackIcons::working() const {
    const Stage s = progress().stage;
    return s == Stage::Looking || s == Stage::Reading || s == Stage::Making;
}

}  // namespace falcon
