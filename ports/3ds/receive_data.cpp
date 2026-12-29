// The game's data without taking the SD card out. The PC connects to port 17493 and sends a line, "FALCONDATA <id> <size>\n"; the console answers
// with how much of that id it has (4 bytes, little-endian), gets the rest (nothing when it has all of it), and answers with 4 bytes more once it is all on the card. Until then the
// file has another name, so the game never opens half of one. The port is open only while the console says it waits.
#include "receive_data.hpp"
#include "platform_3ds.hpp"

#include <3ds.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace falcon::n3ds {
namespace {
constexpr const char* kData = "sdmc:/3ds/falcon/data.romfs";
constexpr const char* kPart = "sdmc:/3ds/falcon/data.part";
constexpr const char* kPartId = "sdmc:/3ds/falcon/data.part.id";
constexpr const char* kDataId = "sdmc:/3ds/falcon/data.romfs.id";  // (Firecrest Builder writes it on a card as well)
constexpr std::size_t kChunk = 256 * 1024;

// False when the player or the system wants out.
bool goOn() {
    if (!aptMainLoop()) return false;
    hidScanInput();
    return (hidKeysDown() & KEY_START) == 0;
}

// How much of `id` the file has, when the note beside it says that it is that one.
u32 sizeIfIt(const std::string& id, const char* file, const char* note) {
    char had[80] = "";
    if (FILE* f = std::fopen(note, "r")) {
        if (std::fgets(had, sizeof had, f) == nullptr) had[0] = 0;
        std::fclose(f);
    }
    struct stat info;
    return id == had && stat(file, &info) == 0 ? static_cast<u32>(info.st_size) : 0;
}

// Bytes from the PC, some of them; 0 or less when it has gone, or has said nothing for 20 s. (accept's sockets are not among those net_3ds.cpp waits for.)
ssize_t receive(int peer, void* to, std::size_t most) {
    for (const u64 end = osGetTime() + 20000;;) {
        const ssize_t n = recv(peer, to, most, 0);
        if (n >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK) || osGetTime() > end) return n;
        svcSleepThread(1'000'000);
    }
}
bool sendNumber(int peer, u32 n) { return send(peer, &n, 4, 0) == 4; }

enum class Took { kAll, kBroken, kQuit };
Took take(int peer) {
    char line[96] = "";
    for (std::size_t n = 0; n + 1 < sizeof line; ++n) {
        if (receive(peer, line + n, 1) != 1) return Took::kBroken;
        if (line[n] == '\n') break;
    }
    char id[65] = "";
    unsigned long size = 0;
    if (std::sscanf(line, "FALCONDATA %64s %lu", id, &size) != 2 || size == 0) return Took::kBroken;
    if (sizeIfIt(id, kData, kDataId) == size) {
        std::printf("the data is here already\n");
        return sendNumber(peer, size) && sendNumber(peer, size) ? Took::kAll : Took::kBroken;
    }
    u32 have = sizeIfIt(id, kPart, kPartId);
    if (have > size) have = 0;
    FILE* out = std::fopen(kPart, have > 0 ? "r+b" : "wb");
    if (out == nullptr) return std::printf("cannot write to the SD card\n"), Took::kBroken;
    std::setvbuf(out, nullptr, _IONBF, 0);
    std::fseek(out, static_cast<long>(have), SEEK_SET);
    if (FILE* f = std::fopen(kPartId, "w")) std::fputs(id, f), std::fclose(f);

    std::vector<char> chunk(kChunk);
    std::size_t filled = 0;
    const u32 began = have;
    const u64 start = osGetTime();
    u64 shown = 0;
    Took result = sendNumber(peer, have) ? Took::kAll : Took::kBroken;
    while (result == Took::kAll && have < size) {
        const std::size_t want = std::min<std::size_t>(kChunk, size - have);
        const ssize_t n = receive(peer, chunk.data() + filled, want - filled);
        if (n <= 0) result = Took::kBroken;
        else filled += static_cast<std::size_t>(n);
        if (filled == want || (result != Took::kAll && filled > 0)) {
            if (std::fwrite(chunk.data(), 1, filled, out) != filled) {
                std::printf("\ncannot write: is the SD card full?\n");
                result = Took::kQuit;
                break;
            }
            have += static_cast<u32>(filled), filled = 0;
        }
        if (const u64 now = osGetTime(); now - shown > 500) {
            shown = now;
            const double seconds = static_cast<double>(now - start) / 1000.0, rate = seconds > 0 ? (have - began) / seconds : 0;
            std::printf("\r%lu of %lu MB, %.0f KB/s, %.0f min left   ", static_cast<unsigned long>(have >> 20), size >> 20, rate / 1024, rate > 0 ? (size - have) / rate / 60 : 0.0);
            std::fflush(stdout);
            if (!goOn()) result = Took::kQuit;
        }
    }
    if (std::fclose(out) != 0 && result == Took::kAll) result = Took::kBroken;
    std::printf("\n");
    if (result != Took::kAll) return result;
    std::remove(kDataId);
    std::remove(kData);
    if (std::rename(kPart, kData) != 0) return std::printf("cannot rename the data on the SD card\n"), Took::kQuit;
    std::rename(kPartId, kDataId);
    sendNumber(peer, have);
    return Took::kAll;
}

void copyFile(const std::string& from, const std::string& to) {
    FILE* in = std::fopen(from.c_str(), "rb");
    FILE* out = in != nullptr ? std::fopen(to.c_str(), "wb") : nullptr;
    std::vector<char> chunk(64 * 1024);
    bool good = out != nullptr;
    for (std::size_t n; good && (n = std::fread(chunk.data(), 1, chunk.size(), in)) > 0;) good = std::fwrite(chunk.data(), 1, n, out) == n;
    if (in != nullptr) std::fclose(in);
    if (out != nullptr) good = std::fclose(out) == 0 && good;
    if (!good) std::printf("could not copy %s\n", from.c_str());
}
}  // namespace

bool mountData() {
    Handle file = 0;
    if (R_FAILED(FSUSER_OpenFileDirectly(&file, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""), fsMakePath(PATH_ASCII, kData + 5), FS_OPEN_READ, 0))) return false;
    const Result r = romfsMountFromFile(file, 0, "data");  // (it closes the file, now or when it is unmounted)
    if (R_FAILED(r)) {
        std::printf("the data on the SD card cannot be read (%08lx)\n", static_cast<unsigned long>(r));
        return false;
    }
    // What the game writes to as well lies on the card itself. The tables belong to the data, and are new with it; the options are the player's.
    for (const char* folder : {"sdmc:/3ds/falcon/game", "sdmc:/3ds/falcon/game/falcon_cache"}) mkdir(folder, 0777);
    const auto word = [](const char* path) {
        char text[80] = "";
        if (FILE* f = std::fopen(path, "r")) {
            if (std::fgets(text, sizeof text, f) == nullptr) text[0] = 0;
            std::fclose(f);
        }
        return std::string(text);
    };
    constexpr const char* kIn = "data:/falcon_cache/id";
    constexpr const char* kOn = "sdmc:/3ds/falcon/game/falcon_cache/id";
    if (word(kIn) != word(kOn)) {
        for (const char* table : {"blocks.cache", "collision.cache", "outlines.cache", "items.cache", "recipes.cache"})
            copyFile(std::string("data:/falcon_cache/") + table, std::string("sdmc:/3ds/falcon/game/falcon_cache/") + table);
        copyFile(kIn, kOn);  // (the last: a copying that was cut short starts again)
    }
    struct stat there;
    if (stat("data:/args.txt", &there) == 0 && stat("sdmc:/3ds/falcon/args.txt", &there) != 0) copyFile("data:/args.txt", "sdmc:/3ds/falcon/args.txt");
    if (stat("sdmc:/3ds/falcon/game/falcon_options.txt", &there) != 0) copyFile("data:/falcon_options.txt", "sdmc:/3ds/falcon/game/falcon_options.txt");
    return true;
}

bool receiveData() {
    std::printf("\nThe game's data comes from the PC.\nKeep this open and plugged in. START leaves.\n\n");
    aptSetSleepAllowed(false);
    while (!startNetwork()) {
        std::printf("\rno Wi-Fi yet ...");
        std::fflush(stdout);
        for (int i = 0; i < 300; ++i) {
            if (!goOn()) return false;
            gspWaitForVBlank();
        }
    }
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(17493);
    struct stat info;  // (as in main.cpp: in Azahar only this PC)
    at.sin_addr.s_addr = stat("sdmc:/3ds/falcon/auto", &info) == 0 ? htonl(INADDR_LOOPBACK) : static_cast<in_addr_t>(gethostid());
    if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0 || listen(listener, 1) != 0) {
        std::printf("the network does not work (%d)\n", errno);
        return false;
    }
    std::printf("waiting at %s\n", inet_ntoa(at.sin_addr));
    Took took = Took::kBroken;
    while (took == Took::kBroken && goOn()) {
        pollfd coming{listener, POLLIN, 0};
        if (poll(&coming, 1, 0) <= 0) {
            gspWaitForVBlank();
            continue;
        }
        const int peer = accept(listener, nullptr, nullptr);
        if (peer < 0) continue;
        fcntl(peer, F_SETFL, fcntl(peer, F_GETFL, 0) | O_NONBLOCK);
        took = take(peer);
        close(peer);
        if (took == Took::kBroken) std::printf("broken off: waiting for the PC again\n");
    }
    close(listener);
    return took == Took::kAll;
}

}  // namespace falcon::n3ds
