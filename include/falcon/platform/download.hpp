#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace falcon {

// "http(s)://host[:port]/path?query" taken apart (a fragment is dropped); false for anything else.
struct WebUrl {
    bool secure = false;
    std::string host;
    int port = 0;
    std::string path = "/";  // with the query
};
[[nodiscard]] bool parseWebUrl(const std::string& url, WebUrl& out);

// SHA-1 of a file as 40 small hex digits, read a piece at a time; empty when it cannot be read.
[[nodiscard]] std::string sha1OfFile(const std::filesystem::path& file);

// What `url` names, written to `file` as it comes (redirects are followed). It stops when it grows past `maxBytes` or `cancel` is set. Blocks: for a
// thread that is not the screen's. False, with `error` in plain words, when it does not all arrive; the file is then taken away again.
[[nodiscard]] bool downloadToFile(const std::string& url, const std::filesystem::path& file, std::uint64_t maxBytes, std::atomic<std::uint64_t>& done, const std::atomic<bool>& cancel, std::string& error);

}  // namespace falcon
