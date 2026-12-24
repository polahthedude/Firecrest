#pragma once

#include "falcon/net/bytes.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/net/key_exchange.hpp"

#include <vector>
#include <utility>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace falcon::net {

struct Packet {
    int id = 0;
    Bytes body;
    // A chunk (level_chunk_with_light) is left as it came, 6 KB for 45: `unpacked` is its size before compression (0: body is unpacked, without the
    // id), and unpackPacket gives the id and the body. Whoever wants the chunk unpacks it, on a thread of their own.
    int unpacked = 0;
    int chunkX = 0, chunkZ = 0;
};

// The bytes of a compressed packet; empty when they do not unpack to that size.
[[nodiscard]] Bytes unpackPacket(const std::uint8_t* packed, std::size_t n, int size);

// One TCP connection to a server, speaking the game's packet framing: a VarInt length, then (once the server asks for compression) a VarInt of the size before
// compression (0: not compressed), then the id and the body. A thread reads and unpacks; the main thread takes packets off the queue. Compression and encryption
// (AES-128/CFB8 of every byte, under the compression) both start where the server says so in the login: see applyOptions.
class Connection {
public:
    Connection() = default;
    ~Connection() { close(); }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Blocks until connected or failed (ten seconds at most).
    bool connect(const std::string& host, int port, std::string& error);
    // The same on the reader's thread, which then sends `greeting`: open() from now on, and closed with the reason when no one answers. (Done on
    // the main thread, an address that never answers held the whole Wii.)
    void connectLater(const std::string& host, int port, std::vector<std::pair<int, Bytes>> greeting);
    void send(int id, const Bytes& body);
    // Sends this packet as it is (the answer to the server's request for encryption) and keeps the keys for when the server says that the encryption starts.
    // False when the system's cipher cannot be set up (nothing is sent then).
    bool sendKeys(int id, const Bytes& body, const StreamKeys& keys);
    [[nodiscard]] bool encrypted() const { return decrypting_.load(); }
    // The oldest packet that arrived, if any.
    bool poll(Packet& out);
    void close();
    [[nodiscard]] bool open() const { return open_.load(); }
    [[nodiscard]] std::string closedReason() const;

private:
    void readLoop();
    void reset();
    bool dial(const std::string& host, int port, std::string& error);
    bool readExact(std::uint8_t* out, std::size_t n);
    int receive(std::uint8_t* out, std::size_t n);  // one recv, decrypted
    void setClosed(const std::string& why);
    [[nodiscard]] static Bytes frameOf(int id, const Bytes& body, int threshold);
    // The server has switched the way it sends (flags: 1 encrypted, 2 compressed): so does what is read from here on, then `reply` goes out the old way, and
    // everything after it the new way. (On the reader's thread, so that no packet is unpacked the wrong way.) False when that cannot be.
    bool applyOptions(int flags, int reply);
    void transmit(Bytes& bytes);  // (under the send lock) encrypts when that is on, then writes it all

    std::uintptr_t socket_ = ~static_cast<std::uintptr_t>(0);
    std::thread reader_;
    std::atomic<bool> open_{false};
    int offeredThreshold_ = -1, inThreshold_ = -1;  // (the reader's) what the server would compress from, and what it does; -1: nothing
    Bytes inbox_;  // (the reader's) what one recv brought and is not read yet: from inboxAt_ to inboxEnd_
    std::size_t inboxAt_ = 0, inboxEnd_ = 0;
    int readerPhase_ = 0;  // (the reader thread's alone) 0 login, 1 configuration, 2 play: for answering keep-alives there
    mutable std::mutex mutex_;
    std::deque<Packet> queue_;
    std::string reason_;
    std::mutex sendMutex_;
    Cfb8 sendCipher_;                      // used under sendMutex_
    bool encrypting_ = false;              // (under sendMutex_)
    int outThreshold_ = -1;                // (under sendMutex_)
    std::atomic<bool> haveKeys_{false};    // the ciphers are set up
    Cfb8 receiveCipher_;                   // used by the reader thread alone
    std::atomic<bool> decrypting_{false};  // (written by the reader thread alone)
};

}  // namespace falcon::net
