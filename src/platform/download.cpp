#include "falcon/platform/download.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdio>
#include <functional>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#else
#include "falcon/platform/tls_http.hpp"
#endif

namespace falcon {

namespace {

std::FILE* openFile(const std::filesystem::path& file, bool writing) {
#ifdef _WIN32
    std::FILE* f = nullptr;
    return _wfopen_s(&f, file.c_str(), writing ? L"wb" : L"rb") == 0 ? f : nullptr;
#else
    return std::fopen(file.c_str(), writing ? "wb" : "rb");
#endif
}

// SHA-1 (FIPS 180-4), a 64-byte block at a time.
void sha1Block(std::array<std::uint32_t, 5>& h, const unsigned char* p) {
    std::uint32_t w[80];
    for (int i = 0; i < 16; ++i) w[i] = std::uint32_t{p[i * 4]} << 24 | std::uint32_t{p[i * 4 + 1]} << 16 | std::uint32_t{p[i * 4 + 2]} << 8 | std::uint32_t{p[i * 4 + 3]};
    for (int i = 16; i < 80; ++i) w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    auto [a, b, c, d, e] = h;
    for (int i = 0; i < 80; ++i) {
        const std::uint32_t f = i < 20 ? ((b & c) | (~b & d)) : i < 40 ? (b ^ c ^ d) : i < 60 ? ((b & c) | (b & d) | (c & d)) : (b ^ c ^ d);
        const std::uint32_t k = i < 20 ? 0x5A827999u : i < 40 ? 0x6ED9EBA1u : i < 60 ? 0x8F1BBCDCu : 0xCA62C1D6u;
        const std::uint32_t t = std::rotl(a, 5) + f + e + k + w[i];
        e = d, d = c, c = std::rotl(b, 30), b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

using Sink = std::function<bool(const char*, std::size_t)>;

#ifdef _WIN32

bool fetch(const std::string& url, const Sink& sink, std::string& error) {
    WebUrl to;
    if (!parseWebUrl(url, to)) return error = "not a web address", false;
    const auto widen = [](const std::string& s) { return std::wstring(s.begin(), s.end()); };
    struct Handle {
        HINTERNET h = nullptr;
        ~Handle() {
            if (h != nullptr) WinHttpCloseHandle(h);
        }
    } session, connection, request;
    session.h = WinHttpOpen(L"Firecrest", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session.h == nullptr) session.h = WinHttpOpen(L"Firecrest", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (session.h != nullptr) WinHttpSetTimeouts(session.h, 10000, 10000, 15000, 15000);
    if (session.h != nullptr) connection.h = WinHttpConnect(session.h, widen(to.host).c_str(), static_cast<INTERNET_PORT>(to.port), 0);
    if (connection.h != nullptr) request.h = WinHttpOpenRequest(connection.h, L"GET", widen(to.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, to.secure ? WINHTTP_FLAG_SECURE : 0);
    if (request.h == nullptr || WinHttpSendRequest(request.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) == FALSE || WinHttpReceiveResponse(request.h, nullptr) == FALSE) {
        return error = "no answer (error " + std::to_string(GetLastError()) + ")", false;
    }
    DWORD status = 0, size = sizeof status;
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) return error = "answered " + std::to_string(status), false;
    std::vector<char> chunk(1 << 16);
    for (;;) {
        DWORD read = 0;
        if (WinHttpReadData(request.h, chunk.data(), static_cast<DWORD>(chunk.size()), &read) == FALSE) return error = "it broke off (error " + std::to_string(GetLastError()) + ")", false;
        if (read == 0) return true;
        if (!sink(chunk.data(), read)) return false;
    }
}

#else

bool fetch(const std::string& first, const Sink& sink, std::string& error) {
    std::string url = first;
    for (int hop = 0; hop < 6; ++hop) {
        WebUrl to;
        if (!parseWebUrl(url, to)) return error = "not a web address", false;
        TlsStream stream;
        if (!(to.secure ? stream.connect(to.host, to.port, 10000, 15000, error) : stream.connectPlain(to.host, to.port, 10000, 15000, error))) return false;
        const std::string host = to.port == (to.secure ? 443 : 80) ? to.host : to.host + ":" + std::to_string(to.port);
        HttpHead head;
        if (!sendHttpRequest(stream, "GET", host, to.path, {{"User-Agent", "Firecrest"}, {"Accept", "*/*"}}, {}, false, error) || !readHttpHead(stream, head, error)) return false;
        if (head.status >= 301 && head.status <= 308 && head.status != 304) {
            std::string next = head.header("Location");
            if (next.starts_with("//")) next = (to.secure ? "https:" : "http:") + next;
            else if (next.starts_with("/")) next = (to.secure ? "https://" : "http://") + host + next;
            if (to.secure && !next.starts_with("https://")) return error = "it is moved to an address that is not safe", false;
            url = next;
            continue;
        }
        if (head.status != 200) return error = "answered " + std::to_string(head.status), false;
        bool reusable = false;
        return readHttpBody(stream, head, sink, reusable, error);
    }
    return error = "it is moved again and again", false;
}

#endif

}  // namespace

bool parseWebUrl(const std::string& url, WebUrl& out) {
    WebUrl to;
    std::string rest;
    const auto starts = [&url](const char* scheme) {
        for (std::size_t i = 0; scheme[i] != 0; ++i) {
            if (i >= url.size() || std::tolower(static_cast<unsigned char>(url[i])) != scheme[i]) return false;
        }
        return true;
    };
    if (starts("https://")) to.secure = true, rest = url.substr(8);
    else if (starts("http://")) rest = url.substr(7);
    else return false;
    for (const char c : url) {
        if (static_cast<unsigned char>(c) <= ' ' || static_cast<unsigned char>(c) >= 127) return false;  // (a request line is made of it)
    }
    rest = rest.substr(0, rest.find('#'));
    const std::size_t slash = rest.find_first_of("/?");
    if (slash != std::string::npos) to.path = rest[slash] == '?' ? "/" + rest.substr(slash) : rest.substr(slash);
    to.host = rest.substr(0, slash);
    if (to.host.find('@') != std::string::npos) return false;
    to.port = to.secure ? 443 : 80;
    if (const auto colon = to.host.rfind(':'); colon != std::string::npos && to.host.find(']', colon) == std::string::npos) {
        const std::string digits = to.host.substr(colon + 1);
        if (digits.empty() || digits.size() > 5 || !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) return false;
        to.port = std::stoi(digits);
        to.host.erase(colon);
    }
    if (to.host.empty() || to.port < 1 || to.port > 65535) return false;
    out = std::move(to);
    return true;
}

std::string sha1OfFile(const std::filesystem::path& file) {
    std::FILE* f = openFile(file, false);
    if (f == nullptr) return {};
    std::array<std::uint32_t, 5> h = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    std::vector<unsigned char> buffer(1 << 15);  // (whole blocks)
    std::uint64_t total = 0;
    std::size_t n = 0;
    while ((n = std::fread(buffer.data(), 1, buffer.size(), f)) == buffer.size()) {
        for (std::size_t at = 0; at < n; at += 64) sha1Block(h, buffer.data() + at);
        total += n;
    }
    const bool broken = std::ferror(f) != 0;
    std::fclose(f);
    if (broken) return {};
    total += n;
    buffer.resize(n);
    buffer.push_back(0x80);
    while (buffer.size() % 64 != 56) buffer.push_back(0);
    for (int i = 7; i >= 0; --i) buffer.push_back(static_cast<unsigned char>(total * 8 >> (8 * i)));
    for (std::size_t at = 0; at < buffer.size(); at += 64) sha1Block(h, buffer.data() + at);
    std::string out;
    for (const std::uint32_t word : h) {
        for (int i = 28; i >= 0; i -= 4) out += "0123456789abcdef"[word >> i & 15];
    }
    return out;
}

bool downloadToFile(const std::string& url, const std::filesystem::path& file, std::uint64_t maxBytes, std::atomic<std::uint64_t>& done, const std::atomic<bool>& cancel, std::string& error) {
    std::FILE* f = openFile(file, true);
    if (f == nullptr) return error = "the file cannot be written", false;
    done = 0;
    std::string stopped;  // why it was stopped here
    bool ok = fetch(url, [&](const char* data, std::size_t n) {
        if (cancel) stopped = "stopped";
        else if (done + n > maxBytes) stopped = "it is larger than " + std::to_string(maxBytes >> 20) + " MB";
        else if (std::fwrite(data, 1, n, f) != n) stopped = "the file cannot be written";
        done += n;
        return stopped.empty();
    }, error);
    if (!stopped.empty()) error = stopped;
    if (std::fclose(f) != 0 && ok) ok = false, error = "the file cannot be written";
    std::error_code ignored;
    if (!ok) std::filesystem::remove(file, ignored);
    return ok;
}

}  // namespace falcon
