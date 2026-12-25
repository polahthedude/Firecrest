// The 3DS's network and ciphers against test/run.mjs's stand-in servers on this PC (127.0.0.1) and against known answers. It joins no other server.
#include "check.hpp"
#include "falcon/net/connection.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/net/packet_ids.hpp"
#include "falcon/net/server_pinger.hpp"
#include "falcon/platform/tls_http.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>
#include <vector>

namespace falcon {
bool wiiLookupSrv(const std::string& name, std::string& target, int& port);
}

namespace {
using falcon::net::Bytes;
constexpr int kTls = 28441, kEcho = 28442, kSilent = 28443, kCipher = 28444, kStatus = 28445, kGame = 28446, kNobody = 28449;  // (run.mjs has them too)

Bytes file(const std::string& name) {
    std::ifstream in("sdmc:/3ds/falcon/" + name, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(in), {});
}
Bytes hex(const char* text) {
    Bytes out;
    for (; text[0] != 0; text += 2) out.push_back(static_cast<std::uint8_t>(std::stoi(std::string(text, 2), nullptr, 16)));
    return out;
}
std::uintptr_t dial(int port) {
    bool resolved = false;
    return falcon::connectWithin("127.0.0.1", port, [] { return false; }, resolved);
}
constexpr std::uintptr_t kNone = ~static_cast<std::uintptr_t>(0);

void ciphers() {
    // FIPS 180-2; NIST SP 800-38A F.3.7 and F.3.8 (CFB8-AES128)
    check(falcon::net::sha256({'a', 'b', 'c'}) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "SHA-256 of \"abc\"");
    check(falcon::net::sha256({}) == hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "SHA-256 of nothing");
    const Bytes key = hex("2b7e151628aed2a6abf7158809cf4f3c"), iv = hex("000102030405060708090a0b0c0d0e0f");
    const Bytes plain = hex("6bc1bee22e409f96e93d7e117393172aae2d"), secret = hex("3b79424c9c0dd436bace9e0ed4586a4f32b9");
    falcon::net::Cfb8 out, in;
    check(out.init(key.data(), iv.data()) && in.init(key.data(), iv.data()), "AES-128-CFB8 sets up");
    Bytes text = plain;
    out.encrypt(text.data(), 7);  // (in two pieces: the stream goes on)
    out.encrypt(text.data() + 7, text.size() - 7);
    check(text == secret, "AES-128-CFB8 encrypts");
    in.decrypt(text.data(), 1);
    in.decrypt(text.data() + 1, text.size() - 1);
    check(text == plain, "AES-128-CFB8 decrypts");

    Bytes signature;
    std::string error;
    const std::string message = "Firecrest on a 3DS";
    const double from = nowMillis();
    const bool signed_ = falcon::net::rsaSign(file("test_key.der"), Bytes(message.begin(), message.end()), signature, error);
    check(signed_ && !signature.empty() && signature == file("test_signature.bin"), "SHA256withRSA is OpenSSL's signature " + error);
    say("      %.0f ms\n", nowMillis() - from);
    check(!falcon::net::rsaSign({1, 2, 3}, {1}, signature, error) && !error.empty(), "a broken key is refused: " + error);

    alignas(32) std::uint8_t raw[2][32] = {};
    Result ps = psInit();
    if (R_SUCCEEDED(ps)) {
        ps = PS_GenerateRandomBytes(raw[0], 32);
        if (R_SUCCEEDED(ps)) ps = PS_GenerateRandomBytes(raw[1], 32);
        psExit();
    }
    check(R_SUCCEEDED(ps) && std::memcmp(raw[0], raw[1], 32) != 0, "the console's generator (ps:ps) answers");
    Bytes a(5000), b(5000);
    check(falcon::net::randomBytes(a.data(), a.size()) && falcon::net::randomBytes(b.data(), b.size()) && a != b, "random bytes");
    int ones = 0;
    for (const auto v : a) ones += __builtin_popcount(v);
    check(std::abs(ones - 20000) < 600, "half of their bits are set (" + std::to_string(ones) + " of 40000)");
}

void sockets() {
    addrinfo* found = nullptr;
    check(getaddrinfo("127.0.0.1", "80", nullptr, &found) == 0 && found != nullptr, "a dotted address; the network is up");
    if (found != nullptr) freeaddrinfo(found);
    const hostent* h = gethostbyname("localhost");
    check(h != nullptr && h->h_addr_list[0] != nullptr && std::memcmp(h->h_addr_list[0], "\x7f\0\0\1", 4) == 0, "the console's own look-up finds localhost");
    alignas(4) unsigned char table[336] = {};
    socklen_t size = sizeof table;
    const int r = SOCU_GetNetworkOpt(SOL_CONFIG, NETOPT_DNS_TABLE, table, &size);
    say("      the console's list of DNS servers: %d, %lu bytes\n", r, static_cast<unsigned long>(size));

    const auto s = static_cast<int>(dial(kEcho));
    if (!check(s >= 0, "connects (connectWithin)")) return;
    const int one = 1;
    check(setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) == 0, "TCP_NODELAY");
    check((fcntl(s, F_GETFL, 0) & O_NONBLOCK) == 0, "the socket is a blocking one again");
    // One thread waits in recv while this one sends: the answer comes only after the send.
    char got[8] = {};
    std::atomic<int> n{-2};
    std::thread reader([&] { n = static_cast<int>(recv(s, got, sizeof got, 0)); });
    svcSleepThread(300000000);
    check(n == -2, "recv waits");
    const double from = nowMillis();
    check(send(s, "hello", 5, 0) == 5, "another thread sends meanwhile");
    reader.join();
    check(n == 5 && std::memcmp(got, "hello", 5) == 0 && nowMillis() - from < 1000, "and the answer wakes the reader (" + std::to_string(static_cast<int>(nowMillis() - from)) + " ms)");
    n = -2;
    std::thread closed([&] { n = static_cast<int>(recv(s, got, sizeof got, 0)); });
    svcSleepThread(200000000);
    shutdown(s, SHUT_RDWR);
    closed.join();
    check(n <= 0, "shutdown wakes a reader");
    close(s);

    const auto silent = static_cast<int>(dial(kSilent));
    const timeval half{0, 500000};
    setsockopt(silent, SOL_SOCKET, SO_RCVTIMEO, &half, sizeof half);
    const double asked = nowMillis();
    const auto none = recv(silent, got, sizeof got, 0);
    const double waited = nowMillis() - asked;
    check(none == -1 && errno == EWOULDBLOCK && waited > 450 && waited < 800, "SO_RCVTIMEO ends a wait (" + std::to_string(static_cast<int>(waited)) + " ms for 500)");
    close(silent);

    const double tried = nowMillis();
    check(dial(kNobody) == kNone && nowMillis() - tried < 9500, "nobody there: refused in " + std::to_string(static_cast<int>(nowMillis() - tried)) + " ms");
    const int plain = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(kNobody);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    check(connect(plain, reinterpret_cast<sockaddr*>(&to), sizeof to) != 0 && errno != EWOULDBLOCK && errno != EINPROGRESS, "and by a plain connect (errno " + std::to_string(errno) + ")");
    close(plain);
}

// 1 MB through the server's own AES-128-CFB8 (Node's OpenSSL) and back, sending and receiving at once.
void encryptedStream() {
    const auto s = static_cast<int>(dial(kCipher));
    if (!check(s >= 0, "connects to the cipher server")) return;
    Bytes key(16), iv(16), sent(1 << 20);
    if (!falcon::net::randomBytes(key.data(), 16) || !falcon::net::randomBytes(iv.data(), 16) || !falcon::net::randomBytes(sent.data(), sent.size())) return;
    Bytes hello = key;
    hello.insert(hello.end(), iv.begin(), iv.end());
    send(s, hello.data(), hello.size(), 0);
    falcon::net::Cfb8 out, in;
    if (!out.init(key.data(), iv.data()) || !in.init(iv.data(), key.data())) return;  // (the way back has them the other way round)
    Bytes back;
    const double from = nowMillis();
    std::thread reader([&] {
        Bytes piece(16384);
        while (back.size() < sent.size()) {
            const auto n = recv(s, piece.data(), piece.size(), 0);
            if (n <= 0) break;
            in.decrypt(piece.data(), static_cast<std::size_t>(n));
            back.insert(back.end(), piece.begin(), piece.begin() + n);
        }
    });
    Bytes coded = sent;
    const double coding = nowMillis();
    out.encrypt(coded.data(), coded.size());
    say("      1 MB encrypted in %.0f ms\n", nowMillis() - coding);
    for (std::size_t at = 0; at < coded.size();) {
        const auto n = send(s, coded.data() + at, std::min<std::size_t>(coded.size() - at, 30000), 0);
        if (n <= 0) break;
        at += static_cast<std::size_t>(n);
    }
    reader.join();
    close(s);
    check(back == sent, "1 MB encrypted, there and back (" + std::to_string(static_cast<int>(nowMillis() - from)) + " ms)");
}

void names() {
    setenv("FALCON_TEST_DNS", "127.0.0.1:28453", 1);
    const auto address = [](const char* name) -> std::string {
        addrinfo* found = nullptr;
        if (getaddrinfo(name, "80", nullptr, &found) != 0) return "none";
        const std::string text = inet_ntoa(reinterpret_cast<sockaddr_in*>(found->ai_addr)->sin_addr);
        freeaddrinfo(found);
        return text;
    };
    check(address("good.test") == "127.0.0.1", "a name, asked of a DNS server");
    check(address("alias.test") == "10.1.2.3", "an alias of an alias");
    check(address("forged.test") == "10.4.5.6", "an answer with the wrong number is not believed");
    check(address("missing.test") == "none", "a name that is not there");
    std::string target;
    int port = 0;
    check(falcon::wiiLookupSrv("_minecraft._tcp.play.test", target, port) && target == "real.play.test" && port == 25570, "the best SRV record (" + target + ":" + std::to_string(port) + ")");
    check(!falcon::wiiLookupSrv("_minecraft._tcp.good.test", target, port), "a name with no SRV record");
}

// How deep `work` goes into this thread's stack: the part below is painted first.
[[gnu::noinline]] int stackUsed(const std::function<void()>& work) {
    constexpr int kPaint = 56 * 1024;
    volatile unsigned char* here = static_cast<volatile unsigned char*>(__builtin_frame_address(0)) - 512;
    for (int i = 0; i < kPaint; ++i) here[-i] = 0xA5;
    work();
    int deepest = kPaint;
    while (deepest > 0 && here[-(deepest - 1)] == 0xA5) --deepest;
    return deepest + 512;
}

bool fetch(const std::string& host, std::string& body, std::string& error, int ioTimeoutMs = 10000, int port = kTls) {
    falcon::TlsStream stream;
    falcon::HttpHead head;
    bool reusable = false;
    body.clear();
    return stream.connect(host, port, 5000, ioTimeoutMs, error) && falcon::sendHttpRequest(stream, "GET", host, "/", {}, "", false, error) && falcon::readHttpHead(stream, head, error) &&
           head.status == 200 && falcon::readHttpBody(stream, head, [&](const char* p, std::size_t n) { body.append(p, n); return true; }, reusable, error);
}

void https() {
    std::string body, error, expected;
    for (int i = 0; i < 20000; ++i) expected += std::to_string(i) + "\n";
    int used = 0;
    std::thread([&] {
        used = stackUsed([&] { check(fetch("good.test", body, error) && body == expected, "HTTPS, an RSA certificate, 108 KB " + error); });
    }).join();
    say("      it used %d bytes of its thread's stack\n", used);
    check(fetch("ec.test", body, error) && body == expected, "HTTPS, an ECDSA certificate " + error);
    for (const auto& [host, why] : {std::pair{"other.test", "for another name"}, {"expired.test", "that has expired"}, {"stranger.test", "of an unknown authority"}, {"selfsigned.test", "signed by itself"}}) {
        error.clear();
        check(!fetch(host, body, error) && error.find("certificate") != std::string::npos, std::string("a certificate ") + why + " is refused: " + error);
    }
    const double from = nowMillis();
    check(!fetch("good.test", body, error, 1000, kSilent) && nowMillis() - from > 900 && nowMillis() - from < 2500 && error.find("secure") != std::string::npos, "a server that never answers is given up: " + error);
    check(!fetch("good.test", body, error, 1000, kNobody) && error.find("could not connect") != std::string::npos, "nobody there: " + error);
    std::atomic<int> good{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&] {
            std::string mine, problem;
            if (fetch("good.test", mine, problem) && mine == expected) ++good;
            else say("      %s\n", problem.c_str());
        });
    }
    for (auto& t : threads) t.join();
    check(good == 4, "four at once");
}

void game() {
    const auto status = falcon::ServerPing::runBlocking("127.0.0.1", kStatus);
    check(status.state == falcon::PingState::Successful && status.playersOnline == 3 && status.versionName == "26.4.1", "a server's status and ping (" + std::to_string(status.pingMillis) + " ms)");

    // tools/fake_server: the login, the configuration and the first chunks, through the game's own Connection.
    using namespace falcon::net;
    Connection c;
    Writer hello, login;
    hello.varint(kProtocolVersion);
    hello.string("127.0.0.1");
    hello.i16(kGame);
    hello.varint(2);
    login.string("Tester");
    login.uuid({});
    c.connectLater("127.0.0.1", kGame, {{0, hello.data}, {login_out::Hello, login.data}});
    int registries = 0, chunks = 0;
    bool finished = false, batch = false;
    for (const double end = nowMillis() + 20000; nowMillis() < end && c.open() && !batch;) {
        Packet p;
        if (!c.poll(p)) {
            svcSleepThread(2000000);
            continue;
        }
        if (!finished) {
            if (p.id == config_in::RegistryData) ++registries;
            if (p.id == config_in::FinishConfiguration && registries > 0) c.send(config_out::FinishConfiguration, {}), finished = true;
        } else {
            if (p.id == play_in::LevelChunkWithLight) ++chunks;
            if (p.id == play_in::ChunkBatchFinished) batch = true;
        }
    }
    check(finished && chunks == 289, "joins the stand-in server: " + std::to_string(registries) + " registries, " + std::to_string(chunks) + " chunks " + c.closedReason());
    const double from = nowMillis();
    c.close();
    check(nowMillis() - from < 500, "leaves it");
    Connection nobody;
    nobody.connectLater("127.0.0.1", kNobody, {});
    for (const double end = nowMillis() + 12000; nowMillis() < end && nobody.open();) svcSleepThread(20000000);
    check(!nobody.open() && !nobody.closedReason().empty(), "a server that is not there: " + nobody.closedReason());
}
}  // namespace

// net_3ds.cpp, built for this test (FALCON_IO_TEST), trusts this one too: run.mjs makes it anew for each run.
const char* ioTestRoot() {
    static const std::string text = [] {
        const Bytes b = file("test_root.pem");
        return std::string(b.begin(), b.end());
    }();
    return text.c_str();
}

int main() {
    begin("net_test");
    ciphers();
    sockets();
    encryptedStream();
    names();
    https();
    game();
    return finish();
}
