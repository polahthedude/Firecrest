// No network: every connection fails with a word of why. Used until ports/3ds/io has its own (CMakeLists.txt). It stands where the Wii has
// net_wii.cpp (dialogs, TlsStream, the SRV lookup) and crypto_wii.cpp.
#include "falcon/net/crypto.hpp"
#include "falcon/platform/dialog.hpp"
#include "falcon/platform/tls_http.hpp"

#include <3ds.h>

#include <cstdio>

namespace falcon {

namespace n3ds {
bool startNetwork() { return false; }
}  // namespace n3ds

void showErrorDialog(const std::string& title, const std::string& message) { std::printf("%s: %s\n", title.c_str(), message.c_str()); }
void openFolderInFileManager(const std::string&) {}
void attachParentConsole() {}
bool wiiLookupSrv(const std::string&, std::string&, int&) { return false; }

struct TlsStream::Impl {};
TlsStream::TlsStream() = default;
TlsStream::~TlsStream() = default;
bool TlsStream::connect(const std::string&, int, int, int, std::string& error) { return error = "there is no network on the 3DS yet", false; }
bool TlsStream::connectPlain(const std::string& host, int port, int connectTimeoutMs, int ioTimeoutMs, std::string& error) { return connect(host, port, connectTimeoutMs, ioTimeoutMs, error); }
bool TlsStream::isOpen() const { return false; }
void TlsStream::close() {}
bool TlsStream::writeAll(const char*, std::size_t) { return false; }
int TlsStream::read(char*, std::size_t) { return -1; }
bool TlsStream::readLine(std::string&) { return false; }

namespace net {
bool randomBytes(std::uint8_t*, std::size_t) { return false; }
Bytes sha256(const Bytes&) { return {}; }
bool rsaSign(const Bytes&, const Bytes&, Bytes&, std::string& error) { return error = "there are no ciphers on the 3DS yet", false; }
Cfb8::~Cfb8() = default;
bool Cfb8::init(const std::uint8_t*, const std::uint8_t*) { return false; }
void Cfb8::process(std::uint8_t*, std::size_t, bool) {}
}  // namespace net

}  // namespace falcon
