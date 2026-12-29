#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The resource and data packs of Modrinth, asked for by the game itself: a page of what there is, the newest file of a pack that is for this version,
// and that file fetched, checked and put in its folder. (CurseForge answers only with a key, which its terms forbid to pass on: left out, Ty, 2026-12-29.)
namespace falcon::packstore {

enum class Kind { Resource, Data };
enum class Order { Best, Downloads, Newest };

struct Listing {
    std::string id, title, author, about;
    std::uint64_t downloads = 0;
    std::uint32_t color = 0x808080;  // 0xRRGGBB  // ponytail: a tile of this colour stands for the picture (they are WebP, which nothing here reads)
};
struct Page {
    std::vector<Listing> items;
    int total = 0;
    std::string error;  // in plain words; empty when it worked
};
struct File {
    std::string version, name, url, sha1;
    std::uint64_t size = 0;
    std::string error;
};
struct Installed {
    std::filesystem::path file;
    std::string error;
};

constexpr int kPageSize = 20;

// ---- the parts that need no network (tests/test_world_rules.cpp) ----
[[nodiscard]] std::string searchPath(Kind kind, const std::string& words, Order order, int from);
[[nodiscard]] std::string filesPath(Kind kind, const std::string& id, const std::string& gameVersion);  // empty: that is no id
[[nodiscard]] Page readPage(const std::string& json);
[[nodiscard]] File readFile(const std::string& json);
// A name for the card: the site's without folders and odd letters, ending in .zip.
[[nodiscard]] std::string safeFileName(const std::string& name);
// Whether a file may be fetched from there: the site's own file server, over HTTPS.
[[nodiscard]] bool ownServer(const std::string& url);

// ---- the parts that wait for the network: not for the screen's thread ----
[[nodiscard]] Page search(Kind kind, const std::string& words, Order order, int from);
[[nodiscard]] File newestFile(Kind kind, const std::string& id);
[[nodiscard]] Installed install(const File& file, const std::filesystem::path& folder, std::atomic<std::uint64_t>& done, const std::atomic<bool>& cancel);

// One of them on a thread of its own, which is let go of: the screen that asked may be gone when it answers.
template <class T>
struct Task {
    std::atomic<bool> ready{false}, cancel{false};
    std::atomic<std::uint64_t> done{0};  // bytes
    T value;                             // (once ready)
};
void onThread(std::function<void()> work, std::function<void(const char*)> failed);
template <class T, class F>
[[nodiscard]] std::shared_ptr<Task<T>> start(F work) {
    auto task = std::make_shared<Task<T>>();
    onThread([task, work = std::move(work)] { task->value = work(*task), task->ready = true; }, [task](const char* why) { task->value.error = why, task->ready = true; });
    return task;
}

}  // namespace falcon::packstore
