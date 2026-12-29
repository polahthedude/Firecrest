#include "hbl.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "util.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

// (stb_image_write's own deflate, as in package.cpp)
extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);

namespace launcher {

namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

struct Winsock {
    Winsock() { WSADATA data; WSAStartup(MAKEWORD(2, 2), &data); }
    ~Winsock() { WSACleanup(); }
};

sockaddr_in at(std::uint32_t address, std::uint16_t port) {  // (address as on the wire)
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(port), a.sin_addr.s_addr = address;
    return a;
}

// A connection that never blocks for longer than a moment, so that Cancel is heard.
class Peer {
public:
    explicit Peer(const std::atomic<bool>& cancel) : cancel_(cancel) {}
    ~Peer() { if (socket_ != INVALID_SOCKET) closesocket(socket_); }
    Peer(const Peer&) = delete;
    Peer& operator=(const Peer&) = delete;

    bool connect(const std::string& address, std::uint16_t port) {
        in_addr to{};
        socket_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        u_long on = 1;
        if (socket_ == INVALID_SOCKET || inet_pton(AF_INET, address.c_str(), &to) != 1 || ioctlsocket(socket_, FIONBIO, &on) != 0) return false;
        const sockaddr_in a = at(to.s_addr, port);
        ::connect(socket_, reinterpret_cast<const sockaddr*>(&a), sizeof a);
        return ready(true, 3);
    }
    bool use(SOCKET connected) {
        socket_ = connected;
        return socket_ != INVALID_SOCKET;
    }
    bool send(const void* data, std::size_t size) {
        for (const char* p = static_cast<const char*>(data); size > 0;) {
            const int n = ::send(socket_, p, static_cast<int>(std::min<std::size_t>(size, 1 << 16)), 0);
            if (n > 0) p += n, size -= static_cast<std::size_t>(n);
            else if (WSAGetLastError() != WSAEWOULDBLOCK || !ready(true, 30)) return false;
        }
        return true;
    }
    bool number(std::uint32_t& value, int seconds) {  // (4 bytes, little-endian, as this PC has them)
        for (char* p = reinterpret_cast<char*>(&value); p < reinterpret_cast<char*>(&value + 1);) {
            const int n = recv(socket_, p, static_cast<int>(reinterpret_cast<char*>(&value + 1) - p), 0);
            if (n > 0) p += n;
            else if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK || !ready(false, seconds)) return false;
        }
        return true;
    }

private:
    bool ready(bool toWrite, int seconds) {
        for (const auto end = Clock::now() + std::chrono::seconds(seconds); Clock::now() < end && !cancel_.load();) {
            fd_set set, failed;
            FD_ZERO(&set);
            FD_ZERO(&failed);
            FD_SET(socket_, &set);
            FD_SET(socket_, &failed);
            const timeval moment{0, 200'000};
            const int n = select(0, toWrite ? nullptr : &set, toWrite ? &set : nullptr, &failed, &moment);
            if (n < 0 || (n > 0 && FD_ISSET(socket_, &failed))) return false;
            if (n > 0) return true;
        }
        return false;
    }
    SOCKET socket_ = INVALID_SOCKET;
    const std::atomic<bool>& cancel_;
};

bool pause(const std::atomic<bool>& cancel, int milliseconds) {  // (false: cancelled)
    for (; milliseconds > 0 && !cancel.load(); milliseconds -= 50) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return !cancel.load();
}

// The console that waits, among those of this PC's own network (the last 8 bits of the address). 3dslink asks for it with a broadcast, but listening for the
// answer makes Windows' firewall put a window up. Going out does not. The launcher takes one connection, so the one that worked is the one that is used.
SOCKET findLauncher(std::uint16_t port, std::string& address) {
    ULONG size = 64 * 1024;
    std::vector<std::uint64_t> room(size / 8);
    const auto* adapters = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(room.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_DNS_SERVER, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(room.data()), &size) != NO_ERROR) return INVALID_SOCKET;
    std::vector<WSAPOLLFD> tried;
    std::vector<std::uint32_t> where;
    for (const auto* a = adapters; a != nullptr; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->FirstGatewayAddress == nullptr || a->FirstUnicastAddress == nullptr || tried.size() > 600) continue;  // (one without a gateway is a virtual one)
        const std::uint32_t own = ntohl(reinterpret_cast<const sockaddr_in*>(a->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr);
        if (own >> 24 != 10 && own >> 20 != 0xAC1 && own >> 16 != 0xC0A8) continue;  // (only a home's own addresses are ever tried)
        for (std::uint32_t last = 1; last < 255; ++last) {
            const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (s == INVALID_SOCKET) break;
            u_long on = 1;
            ioctlsocket(s, FIONBIO, &on);
            where.push_back((own & 0xFFFFFF00) | last);
            const sockaddr_in to = at(htonl(where.back()), port);
            ::connect(s, reinterpret_cast<const sockaddr*>(&to), sizeof to);
            tried.push_back({s, POLLWRNORM, 0});
        }
    }
    SOCKET found = INVALID_SOCKET;
    for (const auto end = Clock::now() + std::chrono::milliseconds(1500); found == INVALID_SOCKET && !tried.empty() && Clock::now() < end;) {
        if (WSAPoll(tried.data(), static_cast<ULONG>(tried.size()), 100) <= 0) continue;
        for (std::size_t i = 0; i < tried.size() && found == INVALID_SOCKET; ++i) {
            if ((tried[i].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                closesocket(tried[i].fd), tried[i].fd = INVALID_SOCKET;  // (WSAPoll passes over it from now on)
                tried[i].revents = 0;
            } else if ((tried[i].revents & POLLWRNORM) != 0) {
                char name[INET_ADDRSTRLEN] = {};
                const in_addr a = at(htonl(where[i]), port).sin_addr;
                address = inet_ntop(AF_INET, &a, name, sizeof name);
                found = std::exchange(tried[i].fd, INVALID_SOCKET);
            }
        }
    }
    for (const WSAPOLLFD& t : tried) {
        if (t.fd != INVALID_SOCKET) closesocket(t.fd);
    }
    return found;
}

}  // namespace

bool isAddress(const std::string& text) {
    in_addr a{};
    return inet_pton(AF_INET, text.c_str(), &a) == 1;
}

Result<std::string> sendToLauncher(const Blob& program, const std::string& name, const std::vector<std::string>& arguments, const N3dsLink& link, const ProgressFn& progress,
                                   const std::atomic<bool>& cancel) {
    using R = Result<std::string>;
    const Winsock winsock;
    int size = 0;
    const std::unique_ptr<unsigned char, void (*)(void*)> packed(stbi_zlib_compress(const_cast<unsigned char*>(program.data), static_cast<int>(program.size), &size, 5), std::free);
    if (!packed) return R::fail("memory", "There is not enough memory.");
    std::string line = "sdmc:/3ds/" + name + '\0';
    for (const std::string& a : arguments) line += a + '\0';
    if (progress) progress({"Waiting for the 3DS. Open the Homebrew Launcher on it and press Y", 0, 0});
    int refused = 0;
    while (!cancel.load()) {
        std::string address = link.address;
        Peer peer(cancel);
        if (address.empty() ? !peer.use(findLauncher(link.launcherPort, address)) : !peer.connect(address, link.launcherPort)) {
            pause(cancel, 1500);
            continue;
        }
        const auto number = [&](std::size_t n) { const auto v = static_cast<std::uint32_t>(n); return peer.send(&v, 4); };
        std::uint32_t answer = 0;
        bool good = number(name.size()) && peer.send(name.data(), name.size()) && number(program.size) && peer.number(answer, 30);
        if (good && answer != 0) return R::fail("card", "The Homebrew Launcher could not make the file. Is the 3DS's SD card full or locked?");
        const auto total = static_cast<std::size_t>(size);
        for (std::size_t done = 0; good && done < total;) {
            const std::size_t n = std::min<std::size_t>(16 * 1024, total - done);
            good = number(n) && peer.send(packed.get() + done, n);
            done += n;
            if (progress) progress({"Sending the game", done, total});
        }
        if (good && peer.number(answer, 60) && number(line.size()) && peer.send(line.data(), line.size())) {
            pause(cancel, 500);  // (the last of it leaves before the connection is closed)
            return R::success(address);
        }
        if (++refused >= 3) return R::fail("network", "The connection to the 3DS broke off three times. Move it closer to the router, press Y again, and send once more.");
        if (progress) progress({"The connection broke off. Press Y in the Homebrew Launcher again", 0, 0});
        pause(cancel, 1000);
    }
    return R::fail("cancelled", "Cancelled.");
}

Result<bool> sendGameData(const fs::path& file, const std::string& id, const N3dsLink& link, const ProgressFn& progress, const std::atomic<bool>& cancel, int patience) {
    using R = Result<bool>;
    const Winsock winsock;
    std::error_code ec;
    const std::uint64_t size = fs::file_size(file, ec);
    std::ifstream in(file, std::ios::binary);
    if (ec || !in) return R::fail("disk", "Could not read " + narrow(file.wstring()) + ".");
    const std::string hello = "FALCONDATA " + id + " " + std::to_string(size) + "\n";
    std::vector<char> piece(64 * 1024);
    bool spoke = false;
    if (progress) progress({"Waiting for the game to start on the 3DS", 0, 0});
    for (auto last = Clock::now(); !cancel.load() && Clock::now() - last < std::chrono::seconds(patience); pause(cancel, 1000)) {
        Peer peer(cancel);
        std::uint32_t have = 0;
        if (!peer.connect(link.address, link.dataPort) || !peer.send(hello.data(), hello.size()) || !peer.number(have, 60) || have > size) continue;
        spoke = true;
        in.clear(), in.seekg(have);
        std::uint64_t done = have;
        const auto began = Clock::now();
        bool good = true;
        while (good && done < size) {
            in.read(piece.data(), static_cast<std::streamsize>(std::min<std::uint64_t>(piece.size(), size - done)));
            const auto n = static_cast<std::size_t>(in.gcount());
            if (n == 0) return R::fail("disk", "Could not read " + narrow(file.wstring()) + ".");
            good = peer.send(piece.data(), n);
            if (!good) break;
            done += n, last = Clock::now();
            const double seconds = std::chrono::duration<double>(last - began).count(), rate = seconds > 5 ? static_cast<double>(done - have) / seconds : 0;
            const int minutes = rate > 0 ? static_cast<int>(static_cast<double>(size - done) / rate / 60) + 1 : 0;
            if (progress) progress({"Sending the game's data" + (minutes == 0 ? "" : ", about " + std::to_string(minutes) + (minutes == 1 ? " minute left" : " minutes left")), done, size});
        }
        if (good && peer.number(have, 60) && have == size) return R::success(true);
        if (progress && !cancel.load()) progress({"The connection broke off. Trying again", done, size});
    }
    if (cancel.load()) return R::fail("cancelled", spoke ? "Cancelled. What arrived stays on the 3DS, and sending again goes on from there." : "Cancelled.");
    return R::fail("network", spoke ? "The 3DS stopped answering. Send again, and it goes on where it stopped." : "Firecrest was sent, but it did not ask for its data. If the game opened on the 3DS, close it and hold SELECT while you start it: it then waits for the data, and you can send again. It needs a New 3DS or New 2DS XL.");
}

}  // namespace launcher
