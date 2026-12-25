#include "falcon/net/connection.hpp"

#include "falcon/net/packet_ids.hpp"
#include "falcon/net/server_pinger.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#ifdef __wii__
#include <tuxedo/thread.h>
#endif

#include <stb_image.h>  // declarations only: zlib inflate for compressed packets

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int data_len, int* out_len, int quality);

namespace falcon::net {

namespace {

#ifdef _WIN32
SOCKET asSocket(std::uintptr_t s) { return static_cast<SOCKET>(s); }

#else
// The same calls under their POSIX names. (A closed connection must not kill the program with SIGPIPE: send() is given MSG_NOSIGNAL.)
using SOCKET = int;
constexpr SOCKET INVALID_SOCKET = -1;
constexpr int SD_BOTH = SHUT_RDWR;
SOCKET asSocket(std::uintptr_t s) { return static_cast<SOCKET>(s); }
int closesocket(SOCKET s) { return ::close(s); }
#endif

#if defined(_WIN32) || defined(__wii__)  // (the Wii's IOS sockets take no MSG_NOSIGNAL, and have no SIGPIPE to stop)
constexpr int kSendFlags = 0;
#else
constexpr int kSendFlags = MSG_NOSIGNAL;
#endif

}  // namespace

Bytes unpackPacket(const std::uint8_t* packed, std::size_t n, int size) {
    Bytes plain;
    if (size <= 0 || size > 8388608) return plain;  // (CompressionDecoder's own limit)
    plain.resize(static_cast<std::size_t>(size));  // (a buffer of the size it says, not one that grows)
    if (stbi_zlib_decode_buffer(reinterpret_cast<char*>(plain.data()), size, reinterpret_cast<const char*>(packed), static_cast<int>(n)) != size) plain.clear();
    return plain;
}

bool Connection::dial(const std::string& host, int port, std::string& error) {
    bool resolved = false;
    const std::uintptr_t made = connectWithin(host, port, [this] { return !open_.load(); }, resolved);
    if (made == ~static_cast<std::uintptr_t>(0)) {
        error = !resolved ? "cannot find " + host : "cannot connect to " + host + ":" + std::to_string(port) + ": nothing answered there";
        return false;
    }
    const SOCKET s = asSocket(made);
    const int one = 1;
#ifdef GEKKO
    // IOS numbers it 0x2001, not libogc's 1 (which did nothing: every move waited on the last one's ack). ponytail: Dolphin swallows 0x2001
    // without passing it on (IOS/Network/IP/Top.cpp), so under Dolphin the moves still leave in clumps; on a Wii they do not.
    setsockopt(s, IPPROTO_TCP, 0x2001, reinterpret_cast<const char*>(&one), sizeof one);
#else
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
#endif
#if !defined(_WIN32) && !defined(__3DS__)  // (the 3DS's sockets have no such option)
    setsockopt(s, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);  // (a server that vanished without a word is noticed in the end)
#endif
    std::lock_guard<std::mutex> lock(mutex_);
    if (!open_.load()) {  // (closed meanwhile: close() has not seen this socket and is waiting for this thread)
        closesocket(s);
        return false;
    }
    socket_ = made;
    return true;
}

void Connection::reset() {
    open_.store(true);
    readerPhase_ = 0;
    inboxAt_ = inboxEnd_ = 0;
    offeredThreshold_ = inThreshold_ = outThreshold_ = -1;
    encrypting_ = false;
    decrypting_.store(false);
    haveKeys_.store(false);
}

bool Connection::connect(const std::string& host, int port, std::string& error) {
    reset();
    if (!dial(host, port, error)) {
        open_.store(false);
        return false;
    }
    reader_ = std::thread([this] { readLoop(); });
    return true;
}

void Connection::connectLater(const std::string& host, int port, std::vector<std::pair<int, Bytes>> greeting) {
    reset();
    reader_ = std::thread([this, host, port, greeting = std::move(greeting)] {
        std::string error;
        if (!dial(host, port, error)) {
            setClosed(error);
            return;
        }
        for (const auto& [id, body] : greeting) send(id, body);
        readLoop();
    });
}

int Connection::receive(std::uint8_t* out, std::size_t n) {
    const auto r = static_cast<int>(::recv(asSocket(socket_), reinterpret_cast<char*>(out), n, 0));
    if (r > 0 && decrypting_.load(std::memory_order_relaxed)) receiveCipher_.decrypt(out, static_cast<std::size_t>(r));
    return r;
}

// Through a buffer: a busy server sends hundreds of small packets a tick, and a recv for each byte of a length is a round trip to IOS on the Wii.
bool Connection::readExact(std::uint8_t* out, std::size_t n) {
    constexpr std::size_t kInbox = 16 * 1024;
    while (n > 0) {
        if (inboxAt_ == inboxEnd_) {
            if (n >= kInbox) {  // (a big packet goes straight where it belongs)
                const int r = receive(out, n);
                if (r <= 0) return false;
                out += r;
                n -= static_cast<std::size_t>(r);
                continue;
            }
            inbox_.resize(kInbox);
            const int r = receive(inbox_.data(), kInbox);
            if (r <= 0) return false;
            inboxAt_ = 0;
            inboxEnd_ = static_cast<std::size_t>(r);
        }
        const std::size_t take = std::min(n, inboxEnd_ - inboxAt_);
        std::memcpy(out, inbox_.data() + inboxAt_, take);
        inboxAt_ += take;
        out += take;
        n -= take;
    }
    return true;
}

void Connection::setClosed(const std::string& why) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (reason_.empty()) reason_ = why;
    open_.store(false);
}

std::string Connection::closedReason() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return reason_;
}

void Connection::readLoop() {
#ifdef __wii__
    // libogc runs threads strictly by priority with no time slices, so at the game threads' level (40) this one would wait for a busy chunk
    // worker before it could answer a keep-alive, and the server times the player out. It mostly waits in recv: above the main thread (30).
    KThreadSetPrio(KThreadGetSelf(), 25);
#endif
    while (open_.load()) {
        // The length of the frame: a VarInt, a byte at a time.
        std::uint32_t length = 0;
        bool good = true;
        for (int shift = 0; shift < 35; shift += 7) {
            std::uint8_t b;
            if (!readExact(&b, 1)) { good = false; break; }
            length |= static_cast<std::uint32_t>(b & 0x7F) << shift;
            if ((b & 0x80) == 0) break;
        }
        if (!good || length == 0 || length > (1u << 24)) {
            setClosed(good ? "the server sent a bad packet length" : "the connection was closed");
            break;
        }
        Bytes frame(length);
        if (!readExact(frame.data(), frame.size())) {
            setClosed("the connection was closed");
            break;
        }
        Reader r(frame);
        Bytes plain;
        if (inThreshold_ >= 0) {
            const int dataLength = r.varint();
            if (dataLength > 0) {
                if (readerPhase_ == 2 && dataLength >= 2048) {  // a chunk? Its first bytes say so (the unpacking stops at the end of `start`)
                    std::uint8_t start[512] = {};  // (a copy inside the stream is 258 bytes at most, so far more than the 9 looked at are there)
                    (void)stbi_zlib_decode_buffer(reinterpret_cast<char*>(start), sizeof start, reinterpret_cast<const char*>(r.here()), static_cast<int>(r.left()));
                    if (start[0] == play_in::LevelChunkWithLight) {
                        Packet chunk;
                        chunk.id = play_in::LevelChunkWithLight;
                        chunk.unpacked = dataLength;
                        Reader at(start + 1, 8);
                        chunk.chunkX = at.i32();
                        chunk.chunkZ = at.i32();
                        chunk.body.assign(r.here(), r.here() + r.left());
                        std::lock_guard<std::mutex> lock(mutex_);
                        queue_.push_back(std::move(chunk));
                        continue;
                    }
                }
                plain = unpackPacket(r.here(), r.left(), dataLength);
                if (plain.empty()) {
                    setClosed("a compressed packet could not be unpacked");
                    break;
                }
                Bytes().swap(frame);
            } else {
                plain.assign(r.here(), r.here() + r.left());
            }
        } else {
            plain.assign(r.here(), r.here() + r.left());
        }
        Reader p(plain);
        Packet packet;
        packet.id = p.varint();
        plain.erase(plain.begin(), plain.begin() + static_cast<std::ptrdiff_t>(p.pos()));  // (the id)
        packet.body = std::move(plain);
        if (readerPhase_ == 0) {
            if (packet.id == login_in::SetupCompression) {  // (only what it will be: applyOptions starts it)
                offeredThreshold_ = Reader(packet.body).varint();
            } else if (packet.id == login_in::ApplyOptions) {
                if (!applyOptions(Reader(packet.body).u8(), login_out::OptionsApplied)) break;
            } else if (packet.id == login_in::LoginFinished) {  // the configuration phase starts; the same flags are its last byte
                if (packet.body.empty() || !applyOptions(packet.body.back(), login_out::LoginAcknowledged)) break;
                readerPhase_ = 1;
            }
        } else if ((readerPhase_ == 1 && packet.id == config_in::KeepAlive) || (readerPhase_ == 2 && packet.id == play_in::KeepAlive)) {
            // A keep-alive is answered here, as the game's network thread does (handleKeepAlive is not queued to the main thread): a
            // slow computer still working through a queue of chunks would otherwise be timed out by the server.
            send(readerPhase_ == 1 ? static_cast<int>(config_out::KeepAlive) : static_cast<int>(play_out::KeepAlive), packet.body);
            continue;
        } else if (readerPhase_ == 1 && packet.id == config_in::FinishConfiguration) {  // play from here on
            readerPhase_ = 2;
        } else if (readerPhase_ == 2 && packet.id == play_in::StartConfiguration) {
            readerPhase_ = 1;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.push_back(std::move(packet));
    }
    open_.store(false);
}

bool Connection::poll(Packet& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (queue_.empty()) return false;
    out = std::move(queue_.front());
    queue_.pop_front();
    return true;
}

Bytes Connection::frameOf(int id, const Bytes& body, int threshold) {
    Writer inner;
    inner.varint(id);
    inner.raw(body);
    Writer frame;
    if (threshold >= 0) {
        if (static_cast<int>(inner.data.size()) >= threshold) {
            int outLength = 0;
            unsigned char* z = stbi_zlib_compress(inner.data.data(), static_cast<int>(inner.data.size()), &outLength, 4);
            frame.varint(static_cast<std::int32_t>(inner.data.size()));
            if (z != nullptr) frame.data.insert(frame.data.end(), z, z + outLength);
            free(z);
        } else {
            frame.varint(0);
            frame.raw(inner.data);
        }
    } else {
        frame.raw(inner.data);
    }
    Writer out;
    out.varint(static_cast<std::int32_t>(frame.data.size()));
    out.raw(frame.data);
    return std::move(out.data);
}

void Connection::transmit(Bytes& bytes) {
    if (encrypting_) sendCipher_.encrypt(bytes.data(), bytes.size());
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const auto r = static_cast<int>(::send(asSocket(socket_), reinterpret_cast<const char*>(bytes.data() + sent), static_cast<std::size_t>(bytes.size() - sent), kSendFlags));
        if (r <= 0) {
            setClosed("the connection was closed");
            return;
        }
        sent += static_cast<std::size_t>(r);
    }
}

void Connection::send(int id, const Bytes& body) {
    if (!open_.load()) return;
    std::lock_guard<std::mutex> lock(sendMutex_);  // (the cipher goes through the stream in order: the packets must too)
    Bytes bytes = frameOf(id, body, outThreshold_);
    transmit(bytes);
}

bool Connection::sendKeys(int id, const Bytes& body, const StreamKeys& keys) {
    if (!sendCipher_.init(keys.outKey.data(), keys.outIv.data()) || !receiveCipher_.init(keys.inKey.data(), keys.inIv.data())) return false;
    haveKeys_.store(true, std::memory_order_release);
    send(id, body);
    return true;
}

bool Connection::applyOptions(int flags, int reply) {
    const bool encrypt = (flags & 1) != 0 && !decrypting_.load(), compress = (flags & 2) != 0;
    if (encrypt) {
        if (!haveKeys_.load(std::memory_order_acquire)) {
            setClosed("the server wants an encryption that was not agreed on");
            return false;
        }
        receiveCipher_.decrypt(inbox_.data() + inboxAt_, inboxEnd_ - inboxAt_);  // (what came along with this packet is encrypted already)
        decrypting_.store(true);
    }
    if (compress) inThreshold_ = offeredThreshold_;
    std::lock_guard<std::mutex> lock(sendMutex_);
    Bytes bytes = frameOf(reply, {}, outThreshold_);
    transmit(bytes);
    if (encrypt) encrypting_ = true;
    if (compress) outThreshold_ = offeredThreshold_;
    return true;
}

void Connection::close() {
    std::uintptr_t made;
    {
        std::lock_guard<std::mutex> lock(mutex_);  // (against dial, which may be about to have a socket)
        open_.store(false);
        made = socket_;
    }
    if (made != ~static_cast<std::uintptr_t>(0)) {
        shutdown(asSocket(socket_), SD_BOTH);  // wakes the reader if it waits in recv()
        if (reader_.joinable()) reader_.join();  // (before the descriptor goes: a number that is closed can be given to the next open file at once)
#ifdef GEKKO
        // (Dolphin answers the reader's recv at the shutdown and, when the close comes before its next look at the sockets, once more: the second
        // answer writes into freed memory and the game crashes. The reader's recv is given time to be forgotten.)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
#endif
        closesocket(asSocket(socket_));
        socket_ = ~static_cast<std::uintptr_t>(0);
    }
    if (reader_.joinable()) reader_.join();
}

}  // namespace falcon::net
