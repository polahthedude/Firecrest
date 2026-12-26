// The 3DS's network, in place of ports/wii/net_wii.cpp: the sockets of the "soc:u" service, brought up at the first lookup; names, with a DNS
// question of our own for SRV records and for names the console does not find; HTTPS on mbedTLS; and the system dialogs it has none of.
//
// Every socket is non-blocking underneath and the waiting is done here, in the program (the linker's --wrap, io.cmake): libctru sends all calls
// of all threads through one session of the service, which takes the next only when it has answered the last. A recv that waited inside
// the service would hold up every other thread's send.
#include "falcon/platform/dialog.hpp"
#include "falcon/platform/tls_http.hpp"

#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>

#include <3ds.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <malloc.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::net {
int consoleRandom(void*, unsigned char* out, size_t n);  // (crypto_3ds.cpp)
}

// ---- sockets that wait in the program ------------------------------------------------------------------------------------------------

namespace {
u64 nowMs() { return svcGetSystemTick() / static_cast<u64>(CPU_TICKS_PER_MSEC); }

struct Socket {
    std::atomic<bool> ours{false};     // made by socket() below, so non-blocking underneath
    std::atomic<bool> blocking{true};  // what the program thinks it is
    std::atomic<int> receiveMs{0}, sendMs{0};  // SO_RCVTIMEO, SO_SNDTIMEO; 0: for ever
};
Socket g_sockets[1024];  // (newlib's descriptors under libctru: 1024 at most)
Socket* ours(int fd) { return fd >= 0 && fd < 1024 && g_sockets[fd].ours ? &g_sockets[fd] : nullptr; }

// Sleeps between two looks at a socket, 1 ms at first and 5 in the end. False when the time is up (0: never).
class Wait {
public:
    explicit Wait(int limitMs) : end_(limitMs > 0 ? nowMs() + static_cast<u64>(limitMs) : 0) {}
    bool again() {
        if (end_ != 0 && nowMs() >= end_) return false;
        svcSleepThread(1000000LL * std::min(5, 1 + rounds_++ / 8));
        return true;
    }

private:
    u64 end_;
    int rounds_ = 0;
};
}  // namespace

extern "C" {
int __real_socket(int domain, int type, int protocol);
int __real_connect(int fd, const sockaddr* to, socklen_t size);
ssize_t __real_recv(int fd, void* data, size_t size, int flags);
ssize_t __real_send(int fd, const void* data, size_t size, int flags);
int __real_poll(pollfd* fds, nfds_t count, int timeoutMs);
int __real_fcntl(int fd, int command, ...);
int __real_setsockopt(int fd, int level, int option, const void* value, socklen_t size);

int __wrap_socket(int domain, int type, int) {
    const int fd = __real_socket(domain, type, 0);  // (the service takes no other protocol number)
    if (fd < 0 || fd >= 1024) return fd;
    if (__real_fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        close(fd);
        return -1;
    }
    Socket& s = g_sockets[fd];
    s.blocking = true;
    s.receiveMs = s.sendMs = 0;
    s.ours = true;
    return fd;
}
int __wrap_poll(pollfd* fds, nfds_t count, int timeoutMs) {  // (libctru's select() comes here too)
    Wait wait(timeoutMs);
    for (;;) {
        const int ready = __real_poll(fds, count, 0);
        if (ready != 0 || timeoutMs == 0 || !wait.again()) return ready;
    }
}
// A connection under way is made when connect(), asked again, says so (EISCONN), as on the Wii: a real console's answers about the socket differ from
// the emulator's, and a server that was there "did not answer" (a New 3DS, 2026-12-25). Called again after ETIMEDOUT it goes on waiting for the same one.
int __wrap_connect(int fd, const sockaddr* to, socklen_t size) {
    const Socket* s = ours(fd);
    const auto underWay = [] { return errno == EINPROGRESS || errno == EWOULDBLOCK || errno == EALREADY; };  // (Azahar says the second)
    if (__real_connect(fd, to, size) == 0 || errno == EISCONN) return 0;
    if (s == nullptr) return -1;
    if (!underWay()) {
        const int why = errno;
        std::printf("[net] connect: errno %d at once\n", why);
        errno = why;
        return -1;
    }
    if (!s->blocking) return -1;
    const int limit = s->sendMs;  // (as on Linux: the time to send is also the time to connect)
    Wait wait(limit > 0 ? limit : 30000);
    int told = -1;
    do {
        pollfd one{fd, POLLOUT, 0};
        const int ready = __real_poll(&one, 1, 0);
        if (ready == 0) continue;
        int error = 0;
        socklen_t length = sizeof error;
        const int got = getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length);
        if (ready > 0 && one.revents == POLLOUT && got == 0 && error == 0) return 0;
        if (const int now = one.revents * 1000 + error; now != told) {
            told = now;
            std::printf("[net] connect: poll %d, events %d, option %d, error %d\n", ready, one.revents, got, error);
        }
        if (__real_connect(fd, to, size) == 0 || errno == EISCONN) return 0;
        if (underWay()) continue;
        const int why = errno;
        std::printf("[net] connect: errno %d\n", why);
        errno = why;
        return -1;
    } while (wait.again());
    errno = ETIMEDOUT;
    return -1;
}
ssize_t __wrap_recv(int fd, void* data, size_t size, int flags) {
    const Socket* s = ours(fd);
    Wait wait(s != nullptr ? s->receiveMs.load() : 0);
    for (;;) {
        const ssize_t n = __real_recv(fd, data, size, flags);
        if (n >= 0 || s == nullptr || !s->blocking || (flags & MSG_DONTWAIT) != 0 || errno != EWOULDBLOCK) return n;
        if (wait.again()) continue;
        errno = EWOULDBLOCK;
        return -1;
    }
}
ssize_t __wrap_send(int fd, const void* data, size_t size, int flags) {  // (may send a part, as any send may)
    const Socket* s = ours(fd);
    Wait wait(s != nullptr ? s->sendMs.load() : 0);
    for (;;) {
        const ssize_t n = __real_send(fd, data, size, flags);
        if (n >= 0 || s == nullptr || !s->blocking || (flags & MSG_DONTWAIT) != 0 || errno != EWOULDBLOCK) return n;
        if (wait.again()) continue;
        errno = EWOULDBLOCK;
        return -1;
    }
}
int __wrap_fcntl(int fd, int command, ...) {
    va_list args;
    va_start(args, command);
    const int value = va_arg(args, int);  // (F_GETFL has none: what is read then is not used)
    va_end(args);
    Socket* s = ours(fd);
    if (s == nullptr) return __real_fcntl(fd, command, value);
    if (command == F_GETFL) return s->blocking ? 0 : O_NONBLOCK;
    if (command == F_SETFL) {
        s->blocking = (value & O_NONBLOCK) == 0;
        return 0;
    }
    return __real_fcntl(fd, command, value);
}
int __wrap_setsockopt(int fd, int level, int option, const void* value, socklen_t size) {
    Socket* s = ours(fd);
    if (s == nullptr || level != SOL_SOCKET || (option != SO_RCVTIMEO && option != SO_SNDTIMEO)) return __real_setsockopt(fd, level, option, value, size);
    if (size < sizeof(timeval)) {
        errno = EINVAL;
        return -1;
    }
    timeval time;
    std::memcpy(&time, value, sizeof time);
    (option == SO_RCVTIMEO ? s->receiveMs : s->sendMs) = static_cast<int>(time.tv_sec * 1000 + (time.tv_usec + 999) / 1000);
    return 0;
}
}

// ---- the service, and names ----------------------------------------------------------------------------------------------------------

namespace {
// The socket service, at the first lookup. False when it cannot start: it is tried again at a later lookup, 15 s on at the earliest.
bool networkUp() {
    static std::mutex mutex;
    static bool up = false;
    static u64 failedAt = 0;
    const std::lock_guard lock(mutex);
    if (up || (failedAt != 0 && nowMs() - failedAt < 15000)) return up;
    constexpr u32 kBuffer = 0x100000;  // (all sockets' data waits in it; the service keeps it until socExit)
    void* buffer = memalign(0x1000, kBuffer);
    const Result r = buffer != nullptr ? socInit(static_cast<u32*>(buffer), kBuffer) : -1;
    up = R_SUCCEEDED(r);
    in_addr self{};
    if (up) {
        self.s_addr = static_cast<in_addr_t>(gethostid());
        std::atexit([] { socExit(); });  // (else the Homebrew Launcher's own network does not start again)
    } else {
        failedAt = nowMs();
        std::free(buffer);
    }
    std::printf("[net] socInit: %08lx, address %s\n", static_cast<unsigned long>(r), inet_ntoa(self));
    return up;
}

}  // namespace
namespace falcon::n3ds {
bool startNetwork() { return networkUp(); }
}  // namespace falcon::n3ds
namespace {

using Message = std::vector<unsigned char>;
constexpr int kTypeA = 1, kTypeAlias = 5, kTypeSrv = 33;

// A name in the answer, which may point back into the message (compression); returns the offset after it, or 0 when it is broken.
std::size_t readName(const Message& m, std::size_t at, std::string* out) {
    const std::size_t size = m.size();
    std::size_t end = 0;
    for (int jumps = 0; at < size && jumps < 16;) {
        const unsigned len = m[at];
        if (len == 0) return end != 0 ? end : at + 1;
        if ((len & 0xC0) == 0xC0) {
            if (at + 1 >= size) return 0;
            if (end == 0) end = at + 2;
            at = ((len & 0x3F) << 8) | m[at + 1];
            ++jumps;
            continue;
        }
        if (at + 1 + len > size) return 0;
        if (out != nullptr) {
            if (!out->empty()) out->push_back('.');
            out->append(reinterpret_cast<const char*>(m.data() + at + 1), len);
        }
        at += 1 + len;
    }
    return 0;
}

// Who to ask: the servers the console got with its address, then two public ones. FALCON_TEST_DNS=<address>:<port> (a test aid): only that one.
std::vector<sockaddr_in> dnsServers() {
    std::vector<sockaddr_in> servers;
    const auto add = [&](in_addr_t address, int port) {
        if (address == 0 || std::any_of(servers.begin(), servers.end(), [&](const sockaddr_in& s) { return s.sin_addr.s_addr == address; })) return;
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(static_cast<u16>(port));
        to.sin_addr.s_addr = address;
        servers.push_back(to);
    };
    if (const char* test = std::getenv("FALCON_TEST_DNS")) {
        const std::string text = test;
        const std::size_t colon = text.find(':');
        add(inet_addr(text.substr(0, colon).c_str()), colon == std::string::npos ? 53 : std::atoi(text.c_str() + colon + 1));
        return servers;
    }
    alignas(4) unsigned char table[336] = {};  // (what the service gives back, of which two entries are set)
    socklen_t size = sizeof table;
    if (SOCU_GetNetworkOpt(SOL_CONFIG, NETOPT_DNS_TABLE, table, &size) == 0) {
        for (std::size_t i = 0; i < 2; ++i) {
            SOCU_DNSTableEntry entry;
            std::memcpy(&entry, table + i * sizeof entry, sizeof entry);
            add(entry.ip.s_addr, 53);
        }
    }
    add(htonl(0x01010101u), 53);
    add(htonl(0x08080808u), 53);
    return servers;
}

// The answer to one UDP question (empty: none, or no such name). 1.5 s a server.
Message askDns(const std::string& name, int type) {
    if (!networkUp() || name.size() > 250) return {};
    unsigned char id[2];
    if (falcon::net::consoleRandom(nullptr, id, sizeof id) != 0) return {};
    Message q = {id[0], id[1], 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0};  // recursion wanted, one question
    for (std::size_t at = 0; at <= name.size();) {
        const std::size_t dot = std::min(name.find('.', at), name.size());
        if (dot - at > 63) return {};
        if (dot > at) {
            q.push_back(static_cast<unsigned char>(dot - at));
            q.insert(q.end(), name.begin() + static_cast<std::ptrdiff_t>(at), name.begin() + static_cast<std::ptrdiff_t>(dot));
        }
        at = dot + 1;
    }
    q.insert(q.end(), {0, 0, static_cast<unsigned char>(type), 0, 1});  // (the end of the name; the type; class IN)
    for (const sockaddr_in& server : dnsServers()) {
        const int s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s < 0) {
            std::printf("[net] DNS: no UDP socket (errno %d)\n", errno);
            return {};
        }
        Message m(1024);
        ssize_t got = -1;
        if (::sendto(s, q.data(), q.size(), 0, reinterpret_cast<const sockaddr*>(&server), sizeof server) >= 0) {
            Wait wait(1500);
            do {
                sockaddr_in from{};
                socklen_t size = sizeof from;
                got = ::recvfrom(s, m.data(), m.size(), 0, reinterpret_cast<sockaddr*>(&from), &size);
                // (only what was asked, from whom it was asked)
                if (got >= 12 && from.sin_addr.s_addr == server.sin_addr.s_addr && from.sin_port == server.sin_port && m[0] == id[0] && m[1] == id[1] && (m[2] & 0x80) != 0) break;
                got = -1;
            } while (wait.again());
        }
        ::close(s);
        if (got < 0) continue;
        if ((m[3] & 0x0F) == 3) return {};  // (the name does not exist: no record anywhere)
        m.resize(static_cast<std::size_t>(got));
        return m;
    }
    return {};
}

// Each record of the answer: its type, where its data starts and how long it is.
template <typename Visit>
void eachAnswer(const Message& m, Visit visit) {
    if (m.size() < 12) return;
    std::size_t at = readName(m, 12, nullptr) + 4;  // (past the question)
    for (int i = 0, answers = (m[6] << 8) | m[7]; i < answers && at > 4; ++i) {
        at = readName(m, at, nullptr);
        if (at == 0 || at + 10 > m.size()) return;
        const int type = (m[at] << 8) | m[at + 1];
        const std::size_t length = static_cast<std::size_t>((m[at + 8] << 8) | m[at + 9]), data = at + 10;
        at = data + length;
        if (at > m.size()) return;
        visit(type, data, length);
    }
}

// The IPv4 address of `name`. A server that answers with the name's alias alone is asked for that.
bool lookupAddress(std::string name, in_addr& address) {
    for (int aliases = 0; aliases < 4; ++aliases) {
        const Message m = askDns(name, kTypeA);
        bool found = false;
        std::string alias;
        eachAnswer(m, [&](int type, std::size_t data, std::size_t length) {
            if (type == kTypeA && length == 4 && !found) std::memcpy(&address, m.data() + data, 4), found = true;
            if (type == kTypeAlias) alias.clear(), (void)readName(m, data, &alias);
        });
        if (found) return true;
        if (alias.empty()) return false;
        name = alias;
    }
    return false;
}
}  // namespace

namespace falcon {
// The best SRV record of `name`. (src/net/server_pinger.cpp calls it by this name on either console.)
bool wiiLookupSrv(const std::string& name, std::string& target, int& port) {
    const Message m = askDns(name, kTypeSrv);
    int bestPriority = 0x10000, bestWeight = -1;
    bool found = false;
    eachAnswer(m, [&](int type, std::size_t data, std::size_t length) {
        if (type != kTypeSrv || length < 7) return;
        const int priority = (m[data] << 8) | m[data + 1], weight = (m[data + 2] << 8) | m[data + 3];
        std::string host;
        if (readName(m, data + 6, &host) == 0 || host.empty()) return;
        if (priority < bestPriority || (priority == bestPriority && weight > bestWeight)) {
            bestPriority = priority, bestWeight = weight, found = true;
            target = host;
            port = (m[data + 4] << 8) | m[data + 5];
        }
    });
    std::printf("[net] %s: %s\n", name.c_str(), found ? (target + ":" + std::to_string(port)).c_str() : "no SRV record");
    return found;
}
}  // namespace falcon

extern "C" {
// In place of libctru's: it starts the network, and asks a DNS server itself when the console has no answer. IPv4 only. One result.
int getaddrinfo(const char* host, const char* service, const addrinfo* hints, addrinfo** result) {
    *result = nullptr;
    if (host == nullptr || (hints != nullptr && hints->ai_family != AF_UNSPEC && hints->ai_family != AF_INET)) return EAI_FAMILY;
    if (!networkUp()) return EAI_NONAME;
    in_addr address{};
    if (inet_aton(host, &address) == 0) {
        bool found = false;
        if (std::getenv("FALCON_TEST_DNS") == nullptr) {
            static std::mutex mutex;  // (gethostbyname has one answer for all threads)
            const std::lock_guard lock(mutex);
            const hostent* h = gethostbyname(host);
            if (h != nullptr && h->h_addr_list != nullptr && h->h_addr_list[0] != nullptr) std::memcpy(&address, h->h_addr_list[0], sizeof address), found = true;
        }
        if (!found) {
            found = lookupAddress(host, address);
            std::printf("[net] the console has no address for '%s'; asked a DNS server: %s\n", host, found ? inet_ntoa(address) : "none");
        }
        if (!found) return EAI_NONAME;
    }
    struct Block {
        addrinfo info;
        sockaddr_in in;
    };
    auto* block = static_cast<Block*>(std::calloc(1, sizeof(Block)));
    if (block == nullptr) return EAI_MEMORY;
    block->in.sin_family = AF_INET;
    block->in.sin_port = htons(static_cast<u16>(service != nullptr ? std::atoi(service) : 0));
    block->in.sin_addr = address;
    block->info.ai_family = AF_INET;
    block->info.ai_socktype = hints != nullptr && hints->ai_socktype != 0 ? hints->ai_socktype : SOCK_STREAM;
    block->info.ai_addrlen = sizeof(sockaddr_in);
    block->info.ai_addr = reinterpret_cast<sockaddr*>(&block->in);
    *result = &block->info;
    return 0;
}
void freeaddrinfo(addrinfo* info) { std::free(info); }
}

#ifdef FALCON_IO_TEST
const char* ioTestRoot();  // (test/net_test.cpp: the certificate of the stand-in server's own authority. Not in the game.)
#endif

namespace falcon {

// ---- HTTPS: TLS 1.2 on mbedTLS over the sockets above ----------------------------------------------------------------------------------

namespace {
// The trusted certificates, the Wii's (io.cmake takes them out of ports/wii/net_wii.cpp: one list for both).
#include "roots.inc"

const mbedtls_x509_crt* roots() {
    static mbedtls_x509_crt chain;
    static const bool ok = [] {
        mbedtls_x509_crt_init(&chain);
#ifdef FALCON_IO_TEST
        const std::string test = ioTestRoot();
        if (mbedtls_x509_crt_parse(&chain, reinterpret_cast<const unsigned char*>(test.c_str()), test.size() + 1) != 0) return false;
#endif
        return mbedtls_x509_crt_parse(&chain, reinterpret_cast<const unsigned char*>(kRoots), sizeof kRoots) == 0;
    }();
    return ok ? &chain : nullptr;
}

timeval seconds(int ms) { return {ms / 1000, (ms % 1000) * 1000}; }
}  // namespace

struct TlsStream::Impl {
    int descriptor = -1;
    bool open = false, plain = false;  // (plain: no TLS, the socket itself)
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    Impl() {
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&config);
    }
    ~Impl() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&config);
    }
    // Up to `size` bytes of the decrypted stream: how many, 0 at its end, -1 when it broke or timed out.
    int read(char* buffer, std::size_t size) {
        if (!open) return -1;
        if (plain) return static_cast<int>(::recv(descriptor, buffer, std::min<std::size_t>(size, 16384), 0));
        for (;;) {
            const int got = mbedtls_ssl_read(&ssl, reinterpret_cast<unsigned char*>(buffer), size);
            if (got >= 0) return got;
            if (got == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            if (got != MBEDTLS_ERR_SSL_WANT_READ && got != MBEDTLS_ERR_SSL_WANT_WRITE && got != MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return -1;
        }
    }
};

TlsStream::TlsStream() : impl_(std::make_unique<Impl>()) {}
TlsStream::~TlsStream() { close(); }
bool TlsStream::isOpen() const { return impl_->open; }

void TlsStream::close() {
    if (impl_->open && !impl_->plain) mbedtls_ssl_close_notify(&impl_->ssl);
    impl_->open = false;
    if (impl_->descriptor >= 0) ::close(impl_->descriptor);
    impl_->descriptor = -1;
    buffered_.clear();
    bufferedAt_ = 0;
}

bool TlsStream::dial(const std::string& host, int port, int connectTimeoutMs, int ioTimeoutMs, std::string& error) {
    close();
    impl_ = std::make_unique<Impl>();  // (an mbedTLS context is not used twice: a fresh one for each connection)
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) {
        error = "no internet connection (could not find " + host + ")";
        return false;
    }
    Impl& m = *impl_;
    m.descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    bool connected = false;
    if (m.descriptor >= 0) {
        const timeval toConnect = seconds(connectTimeoutMs), toWait = seconds(ioTimeoutMs);
        setsockopt(m.descriptor, SOL_SOCKET, SO_SNDTIMEO, &toConnect, sizeof toConnect);  // (connect waits as long as a send may)
        connected = ::connect(m.descriptor, found->ai_addr, found->ai_addrlen) == 0;
        setsockopt(m.descriptor, SOL_SOCKET, SO_SNDTIMEO, &toWait, sizeof toWait);
        setsockopt(m.descriptor, SOL_SOCKET, SO_RCVTIMEO, &toWait, sizeof toWait);
    }
    freeaddrinfo(found);
    if (!connected) {
        error = "could not connect to " + host;
        close();
        return false;
    }
    return true;
}

bool TlsStream::connectPlain(const std::string& host, int port, int connectTimeoutMs, int ioTimeoutMs, std::string& error) {
    if (!dial(host, port, connectTimeoutMs, ioTimeoutMs, error)) return false;
    return impl_->open = impl_->plain = true;
}

bool TlsStream::connect(const std::string& host, int port, int connectTimeoutMs, int ioTimeoutMs, std::string& error) {
    if (!dial(host, port, connectTimeoutMs, ioTimeoutMs, error)) return false;
    Impl& m = *impl_;
    const mbedtls_x509_crt* trusted = roots();
    if (trusted == nullptr || mbedtls_ssl_config_defaults(&m.config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        error = "the secure connection cannot start";
        close();
        return false;
    }
    mbedtls_ssl_conf_authmode(&m.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&m.config, const_cast<mbedtls_x509_crt*>(trusted), nullptr);
    mbedtls_ssl_conf_rng(&m.config, net::consoleRandom, nullptr);
    if (mbedtls_ssl_setup(&m.ssl, &m.config) != 0 || mbedtls_ssl_set_hostname(&m.ssl, host.c_str()) != 0) {  // (the name is what the certificate is checked against)
        error = "the secure connection cannot start";
        close();
        return false;
    }
    const auto sendTo = [](void* context, const unsigned char* data, size_t size) {
        const int sent = static_cast<int>(::send(static_cast<Impl*>(context)->descriptor, data, size, 0));
        return sent >= 0 ? sent : errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_NET_SEND_FAILED;
    };
    const auto receiveFrom = [](void* context, unsigned char* data, size_t size) {
        const int got = static_cast<int>(::recv(static_cast<Impl*>(context)->descriptor, data, size, 0));
        return got >= 0 ? got : errno == EWOULDBLOCK ? MBEDTLS_ERR_SSL_TIMEOUT : MBEDTLS_ERR_NET_RECV_FAILED;  // (0: the server closed the connection)
    };
    mbedtls_ssl_set_bio(&m.ssl, &m, sendTo, receiveFrom, nullptr);
    const u64 started = nowMs();
    int r;
    while ((r = mbedtls_ssl_handshake(&m.ssl)) == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {}
    if (r != 0) {
        const uint32_t verify = mbedtls_ssl_get_verify_result(&m.ssl);
        char text[160];
        mbedtls_strerror(r, text, sizeof text);
        error = verify != 0 && verify != static_cast<uint32_t>(-1) ? "the certificate of " + host + " is not accepted (check the 3DS's date and time)"
                                                                   : "the secure connection to " + host + " failed (" + text + ")";
        char why[256] = "";  // (which of the checks: the name, the dates, the authority)
        if (verify != 0 && verify != static_cast<uint32_t>(-1)) mbedtls_x509_crt_verify_info(why, sizeof why, "", verify);
        std::replace(why, why + std::strlen(why), '\n', ' ');
        // (The console's clock is its owner's local time, and nothing tells its zone: a certificate made in the last hours can be "in the future".)
        const std::time_t now = std::time(nullptr);
        char date[32] = "";
        if (const std::tm* t = std::gmtime(&now)) std::strftime(date, sizeof date, "%Y-%m-%d %H:%M", t);
        std::printf("[tls] %s: %s; %s(it is %s here)\n", host.c_str(), error.c_str(), why, date);
        close();
        return false;
    }
    std::printf("[tls] %s: secure in %u ms\n", host.c_str(), static_cast<unsigned>(nowMs() - started));
    m.open = true;
    return true;
}

bool TlsStream::writeAll(const char* data, std::size_t size) {
    if (!impl_->open) return false;
    std::size_t sent = 0;
    while (sent < size) {
        const int written = impl_->plain ? static_cast<int>(::send(impl_->descriptor, data + sent, std::min<std::size_t>(size - sent, 16384), 0)) : mbedtls_ssl_write(&impl_->ssl, reinterpret_cast<const unsigned char*>(data + sent), size - sent);
        if (written == MBEDTLS_ERR_SSL_WANT_READ || written == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (written <= 0) return false;
        sent += static_cast<std::size_t>(written);
    }
    return true;
}

int TlsStream::read(char* buffer, std::size_t size) {
    if (size == 0) return 0;
    if (bufferedAt_ < buffered_.size()) {
        const std::size_t n = std::min(size, buffered_.size() - bufferedAt_);
        buffered_.copy(buffer, n, bufferedAt_);
        bufferedAt_ += n;
        return static_cast<int>(n);
    }
    return impl_->read(buffer, size);
}

bool TlsStream::readLine(std::string& line) {
    line.clear();
    for (;;) {
        for (; bufferedAt_ < buffered_.size(); ++bufferedAt_) {
            const char c = buffered_[bufferedAt_];
            if (c == '\n') {
                ++bufferedAt_;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return true;
            }
            line.push_back(c);
            if (line.size() > 65536) return false;
        }
        buffered_.clear();
        bufferedAt_ = 0;
        char chunk[4096];
        const int got = impl_->read(chunk, sizeof chunk);
        if (got <= 0) return false;
        buffered_.assign(chunk, static_cast<std::size_t>(got));
    }
}

// ponytail: to the log only; the system's error applet (errorInit, errorDisp) once the game owns the screen and can tell when it may be shown.
void showErrorDialog(const std::string& title, const std::string& message) { std::printf("%s: %s\n", title.c_str(), message.c_str()); }
void openFolderInFileManager(const std::string&) {}
void attachParentConsole() {}

}  // namespace falcon
