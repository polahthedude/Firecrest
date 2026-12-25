#include "falcon/game/server_packs.hpp"

#include "falcon/assets/zip_archive.hpp"
#include "falcon/platform/download.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

namespace falcon {

namespace {

namespace fs = std::filesystem;

std::string knownHash(std::string hash) {  // DownloadedPackSource.tryParseSha1Hash: 40 hex digits, or it counts as none
    for (char& c : hash) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const bool good = hash.size() == 40 && std::all_of(hash.begin(), hash.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
    return good ? hash : std::string();
}

// The newest packs are kept for the next visit (DownloadQueue keeps twenty); never the ones in use.
void dropOldPacks(const fs::path& folder, const fs::path& keep, std::size_t most, std::uint64_t mostBytes) {
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (it->path().extension() == ".zip" && it->path() != keep) files.emplace_back(fs::last_write_time(it->path(), ignored), it->path());
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::uint64_t kept = 0;
    for (std::size_t i = 0; i < files.size(); ++i) {
        kept += fs::file_size(files[i].second, ec);
        if (i >= most || kept > mostBytes) fs::remove(files[i].second, ec);
    }
}

}  // namespace

struct ServerPacks::Shared {
    struct Job {
        std::uint64_t number = 0;
        std::string url, hash;
    };
    struct Result {
        std::uint64_t number = 0;
        PackAnswer answer = PackAnswer::FailedDownload;  // Downloaded, or why not
        std::shared_ptr<const ResourceSource> source;
    };
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Job> jobs;
    std::vector<Result> results;
    std::atomic<std::uint64_t> done{0};
    std::atomic<bool> cancel{false};  // the one that is being fetched is not wanted any more
    std::uint64_t current = 0;
    bool stop = false, running = false;

    Result fetch(const Job& job, const fs::path& folder) {
        const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
        constexpr std::uint64_t most = 250ull << 20;  // (the game's limit)
        Result out;
        out.number = job.number;
        std::error_code ec;
        fs::create_directories(folder, ec);
        fs::path file = job.hash.empty() ? fs::path() : folder / (job.hash + ".zip");
        if (file.empty() || !fs::exists(file, ec) || sha1OfFile(file) != job.hash) {
            const fs::path part = folder / ("part" + std::to_string(job.number));
            std::string error;
            if (!downloadToFile(job.url, part, most, done, cancel, error)) {
                log::line("server pack: %s\n", error.c_str());
                return out;
            }
            const std::string hash = sha1OfFile(part);
            if (hash.empty() || (!job.hash.empty() && hash != job.hash)) {
                log::line("server pack: what came is not what the server named (SHA-1 %s, not %s)\n", hash.c_str(), job.hash.c_str());
                fs::remove(part, ec);
                return out;
            }
            file = folder / (hash + ".zip");
            fs::remove(file, ec);
            ec.clear();
            fs::rename(part, file, ec);
            if (ec && !fs::exists(file)) {  // (in use already: the same pack, so that one serves)
                fs::remove(part, ec);
                return out;
            }
            fs::remove(part, ec);
        } else {
            fs::last_write_time(file, fs::file_time_type::clock::now(), ec);
        }
        log::line("server pack: %s, %.1f MB\n", file.filename().string().c_str(), static_cast<double>(fs::file_size(file, ec)) / 1048576.0);
        dropOldPacks(folder, file, lowMemory ? 4 : 20, lowMemory ? 256ull << 20 : ~0ull);  // (the card is small)
        out.answer = PackAnswer::Downloaded;
        if (auto zip = ZipArchive::open(file); zip && zip->contains("pack.mcmeta")) out.source = makeZipPack(std::move(*zip));
        return out;
    }
};

ServerPacks::ServerPacks(fs::path folder) : folder_(std::move(folder)), shared_(std::make_shared<Shared>()) {}

ServerPacks::~ServerPacks() {
    const std::lock_guard<std::mutex> lock(shared_->mutex);
    shared_->stop = shared_->cancel = true;
    shared_->wake.notify_all();
}

void ServerPacks::push(const ServerPackOffer& offer) {
    WebUrl ignored;
    if (!parseWebUrl(offer.url, ignored)) return send(offer.id, PackAnswer::InvalidUrl);
    pop(offer.id);
    Pack pack;
    pack.offer = offer;
    pack.job = ++nextJob_;
    send(offer.id, PackAnswer::Accepted);
    {
        const std::lock_guard<std::mutex> lock(shared_->mutex);
        shared_->jobs.push_back({pack.job, offer.url, knownHash(offer.hash)});
        shared_->wake.notify_one();
        if (!shared_->running) {  // (the thread is started with the first pack; it is let go of, not waited for, when the game closes)
            shared_->running = true;
            std::thread([shared = shared_, folder = folder_] {
                for (;;) {
                    Shared::Job job;
                    {
                        std::unique_lock<std::mutex> wait(shared->mutex);
                        shared->wake.wait(wait, [&] { return shared->stop || !shared->jobs.empty(); });
                        if (shared->stop) return;
                        job = std::move(shared->jobs.front());
                        shared->jobs.pop_front();
                        shared->current = job.number;
                        shared->cancel = false;
                    }
                    Shared::Result result;
                    result.number = job.number;
                    try {
                        result = shared->fetch(job, folder);
                    } catch (const std::exception& e) {
                        log::line("server pack: %s\n", e.what());
                    }
                    const std::lock_guard<std::mutex> done(shared->mutex);
                    shared->current = 0;
                    shared->results.push_back(std::move(result));
                }
            }).detach();
        }
    }
    packs_.push_back(std::move(pack));
}

void ServerPacks::pop(const std::optional<PackId>& id) {
    std::erase_if(packs_, [&](const Pack& p) {
        if (id && p.offer.id != *id) return false;
        if (p.state == State::Applying || p.state == State::On) changed_ = true;
        if (p.state != State::On) send(p.offer.id, PackAnswer::Discarded);
        const std::lock_guard<std::mutex> lock(shared_->mutex);
        std::erase_if(shared_->jobs, [&](const Shared::Job& j) { return j.number == p.job; });
        if (shared_->current == p.job) shared_->cancel = true;
        return true;
    });
}

void ServerPacks::clear() {
    const auto told = std::move(answer);
    answer = nullptr;
    pop(std::nullopt);
    answer = told;
}

bool ServerPacks::busy() const {
    return applying_ || std::any_of(packs_.begin(), packs_.end(), [](const Pack& p) { return p.state != State::On; });
}

std::uint64_t ServerPacks::bytesDone() const { return shared_->done; }

void ServerPacks::applyNow() {
    changed_ = false;
    Sources sources;
    for (Pack& p : packs_) {
        if (p.state == State::Fetching) continue;
        if (p.state == State::Fetched) p.state = State::Applying;
        sources.push_back(p.source);
    }
    applying_ = true;
    if (apply) apply(std::move(sources));
}

void ServerPacks::update() {
    std::vector<Shared::Result> results;
    {
        const std::lock_guard<std::mutex> lock(shared_->mutex);
        results.swap(shared_->results);
    }
    for (Shared::Result& r : results) {
        const auto it = std::find_if(packs_.begin(), packs_.end(), [&](const Pack& p) { return p.job == r.number; });
        if (it == packs_.end()) continue;  // (taken off meanwhile)
        const PackId id = it->offer.id;
        if (r.answer != PackAnswer::Downloaded) {
            packs_.erase(it);
            send(id, r.answer);
            continue;
        }
        send(id, PackAnswer::Downloaded);
        if (!r.source) {
            packs_.erase(it);
            send(id, PackAnswer::FailedReload);
            continue;
        }
        it->source = std::move(r.source);
        it->state = State::Fetched;
        changed_ = true;
    }
    if (applying_ && !(loading && loading())) {
        applying_ = false;
        for (Pack& p : packs_) {
            if (p.state != State::Applying) continue;
            p.state = State::On;
            send(p.offer.id, PackAnswer::Loaded);
        }
    }
    const bool waiting = std::any_of(packs_.begin(), packs_.end(), [](const Pack& p) { return p.state == State::Fetching; });
    if (changed_ && !applying_ && !waiting) applyNow();
}

}  // namespace falcon
