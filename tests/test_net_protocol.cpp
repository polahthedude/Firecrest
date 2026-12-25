// The multiplayer protocol's data: the byte reader and writer and the item stacks as the network writes them (no game data is needed).
#include "test_net_vectors.hpp"

#include "falcon/net/bytes.hpp"
#include "falcon/net/crypto.hpp"
#include "falcon/net/key_exchange.hpp"
#include "falcon/net/last_seen.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/net/packet_ids.hpp"
#include "falcon/net/server_commands.hpp"
#include "falcon/net/session_auth.hpp"
#include "falcon/net/skin_fetcher.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/net/protocol_data.hpp"
#include "falcon/world/light.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#endif

namespace {
int g_failures = 0;
}

#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " << #expr << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

using namespace falcon;
using namespace falcon::net;

namespace {

void test_varints() {
    for (const int v : {0, 1, 127, 128, 255, 300, 25565, 2097151, 2147483647, -1}) {
        Writer w;
        w.varint(v);
        Reader r(w.data);
        CHECK(r.varint() == v);
        CHECK(r.ok);
        CHECK(r.left() == 0);
    }
    Writer w;
    w.varint(300);
    CHECK(w.data.size() == 2);  // 300 takes two bytes
}

void test_reader_runs_out() {
    const Bytes none;
    Reader r(none);
    (void)r.i32();
    CHECK(!r.ok);  // reading past the end is an error, not a crash
}

ComponentIds ids() {
    ComponentIds c;
    c.damage = 3;
    c.enchantments = 9;
    c.customData = 20;
    c.unbreakable = 5;
    c.glintOverride = 11;
    return c;
}

void test_item_stacks() {
    {  // nothing: a count of zero is all there is
        Writer w;
        w.varint(0);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(s.isEmpty());
        CHECK(known);
        CHECK(r.left() == 0);
    }
    {  // a plain stack: five of item 123
        Writer w;
        w.varint(5);
        w.varint(123);
        w.varint(0);
        w.varint(0);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(static_cast<int>(s.item) == 123);
        CHECK(s.count == 5);
        CHECK(known);
        CHECK(r.left() == 0);
    }
    {  // components that can be read are stepped over, and the damage is kept; the removed ones are only a list of numbers
        Writer w;
        w.varint(1);
        w.varint(7);
        w.varint(4);  // four components
        w.varint(2);  // and two removed
        w.varint(3);  // damage
        w.varint(17);
        w.varint(9);  // enchantments: two of them
        w.varint(2);
        w.varint(11);
        w.varint(1);
        w.varint(12);
        w.varint(3);
        w.varint(5);  // unbreakable: a unit, which is nothing
        w.varint(20);  // custom data: an empty compound
        w.u8(10);
        w.u8(0);
        w.varint(40);  // removed
        w.varint(41);
        w.varint(99);  // after the stack: something else
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(known);
        CHECK(s.damage == 17);
        CHECK(r.varint() == 99);  // the reader stands right after the stack
    }
    {  // a component that has no known layout stops the reading and says so
        Writer w;
        w.varint(2);
        w.varint(9);
        w.varint(1);
        w.varint(0);
        w.varint(77);  // not one of the components that can be read
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids(), known);
        CHECK(!known);
        CHECK(static_cast<int>(s.item) == 9);
        CHECK(s.count == 2);
    }
    {  // what is written (without components) reads back the same
        ItemStack s(static_cast<Item>(55), 32);
        Writer w;
        writeItemStack(w, s);
        Reader r(w.data);
        bool known = true;
        const ItemStack back = readItemStack(r, ids(), known);
        CHECK(known);
        CHECK(back.item == s.item);
        CHECK(back.count == 32);
        Writer none;
        writeItemStack(none, ItemStack());
        CHECK(none.data.size() == 1 && none.data[0] == 0);  // an empty stack is one zero
    }
}

// Which of the 18 default skins a UUID gets: Java's UUID.hashCode and Math.floorMod, worked out by hand.
void test_default_skins() {
    Uuid id{};
    CHECK(defaultSkinOf(id) == 0);  // the nil UUID hashes to 0
    id[7] = 1;                      // most significant half 1
    CHECK(defaultSkinOf(id) == 1);
    id = Uuid{};
    id[15] = 0x80;  // the least significant half 0x80 (the hash's low half is then 0x80 = 128; 128 mod 18 = 2)
    CHECK(defaultSkinOf(id) == 2);
    id = Uuid{};
    for (int i = 8; i < 16; ++i) id[static_cast<std::size_t>(i)] = 0xFF;
    id[15] = 0xFE;  // the least significant half is -2: the hash is (-1) ^ (-2) = 1
    CHECK(defaultSkinOf(id) == 1);
    id = Uuid{};
    id[12] = 0x80;  // the low half of the hash is 0x80000000, which is -2147483648 as a signed number; floorMod(-2147483648, 18) is 16
    CHECK(defaultSkinOf(id) == 16);
}

// Entity data values of the kinds whose layout is known are stepped over; one of another kind stops the reading.
void test_entity_data_skipping() {
    Writer w;
    w.u8(5);  // a byte (kind 0)
    w.varint(300);  // an int (kind 1)
    w.string("abc");  // a string (kind 4)
    w.boolean(false);  // an optional component that is absent (kind 6)
    w.boolean(true);  // an optional block position that is there (kind 11)
    w.i64(123456);
    w.varint(77);  // the marker after them all
    Reader r(w.data);
    CHECK(skipEntityDataValue(0, r));
    CHECK(skipEntityDataValue(1, r));
    CHECK(skipEntityDataValue(4, r));
    CHECK(skipEntityDataValue(6, r));
    CHECK(skipEntityDataValue(11, r));
    CHECK(r.varint() == 77);
    CHECK(!skipEntityDataValue(18, r));  // villager data: not known here
}

Bytes bytesOf(const std::string& s) { return Bytes(s.begin(), s.end()); }

std::string hexOf(const Bytes& b) {
    static const char* const kHex = "0123456789abcdef";
    std::string s;
    for (const std::uint8_t v : b) {
        s += kHex[v >> 4];
        s += kHex[v & 15];
    }
    return s;
}

Bytes fromHex(const std::string& s) {
    Bytes b;
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(static_cast<std::uint8_t>(std::stoi(s.substr(i, 2), nullptr, 16)));
    return b;
}

Key32 keyOf(const std::string& hex) {
    Key32 k{};
    const Bytes b = fromHex(hex);
    std::copy(b.begin(), b.end(), k.begin());
    return k;
}

// The agreement on the keys of an encrypted connection: its parts against the examples of their RFCs, and the whole against what the game's own
// SessionKeyExchange made of the same request (tools/real_server/KeyVectors.java).
void test_key_exchange() {
    CHECK(hexOf(sha256(bytesOf("abc"))) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const auto hex32 = [](const Key32& k) { return hexOf(Bytes(k.begin(), k.end())); };
    CHECK(hex32(x25519(keyOf("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4"), keyOf("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c"))) ==
          "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");  // RFC 7748, 5.2
    CHECK(hex32(x25519(keyOf("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d"), keyOf("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493"))) ==
          "95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957");
    Key32 k{9}, u{9};
    for (int i = 0; i < 1000; ++i) {
        const Key32 next = x25519(k, u);
        u = k;
        k = next;
        if (i == 0) CHECK(hex32(k) == "422c8e7a6227d7bca1350b3e2bb7279f7897b87bb6854b783c60e80311ae3079");
    }
    CHECK(hex32(k) == "684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51");  // (a thousand times over)
    CHECK(hexOf(hmacSha256(bytesOf("Jefe"), bytesOf("what do ya want for nothing?"))) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");  // RFC 4231, 2
    const Bytes prk = hkdfExtract(fromHex("000102030405060708090a0b0c"), Bytes(22, 0x0B));  // RFC 5869, A.1
    CHECK(hexOf(prk) == "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");
    const Bytes info = fromHex("f0f1f2f3f4f5f6f7f8f9");
    CHECK(hexOf(hkdfExpand(prk, std::string(info.begin(), info.end()), 42)) == "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865");

    for (const vectors::KeyVector& v : vectors::kKeyVectors) {
        LoginKeys keys;
        CHECK(agreeOnKeys({v.salt, "server", fromHex(v.serverPublic), v.authenticate}, v.username, 779, keyOf(v.clientPrivate), keys));
        CHECK(hexOf(keys.publicKey) == v.clientPublic);
        CHECK(hexOf(keys.proof) == v.proof);
        CHECK(keys.sessionHash == v.sessionHash);
        const auto hex16 = [](const std::array<std::uint8_t, 16>& a) { return hexOf(Bytes(a.begin(), a.end())); };
        CHECK(hex16(keys.stream.inKey) == v.inKey && hex16(keys.stream.outKey) == v.outKey);
        CHECK(hex16(keys.stream.inIv) == v.inIv && hex16(keys.stream.outIv) == v.outIv);
    }
    LoginKeys none;
    CHECK(!agreeOnKeys({1, "server", Bytes(44, 1), true}, "Steve", 779, Key32{1}, none));  // not such a key
}

// The packets' numbers against the list the game's data generator writes, where that is there (FALCON_PACKETS_JSON).
void test_packet_ids() {
    const char* path = std::getenv("FALCON_PACKETS_JSON");
    if (path == nullptr) return;
    std::ifstream in(path, std::ios::binary);
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    const auto id = [&](const char* phase, const char* way, const char* name) { return doc.at(phase).at(way).at(std::string("minecraft:") + name).at("protocol_id").get<int>(); };
    CHECK(id("login", "clientbound", "apply_options") == login_in::ApplyOptions);
    CHECK(id("login", "serverbound", "options_applied") == login_out::OptionsApplied);
    CHECK(id("configuration", "clientbound", "commands") == config_in::Commands);
    CHECK(id("configuration", "serverbound", "accept_code_of_conduct") == config_out::AcceptCodeOfConduct);
    CHECK(id("play", "clientbound", "level_chunk_with_light") == play_in::LevelChunkWithLight);
    CHECK(id("play", "clientbound", "show_dialog") == play_in::ShowDialog);  // (the last of them)
    CHECK(id("play", "serverbound", "custom_click_action") == play_out::CustomClickAction);
}

// AES-128/CFB8 against another implementation, with the text in pieces (the stream goes on where it stopped) and back.
void test_cfb8() {
    const Bytes key = fromHex("2b7e151628aed2a6abf7158809cf4f3c"), iv = fromHex("000102030405060708090a0b0c0d0e0f");
    Bytes plain(70);
    for (std::size_t i = 0; i < plain.size(); ++i) plain[i] = static_cast<std::uint8_t>(i * 37 + 11);
    Cfb8 encrypt, decrypt;
    CHECK(encrypt.init(key.data(), iv.data()));
    CHECK(decrypt.init(key.data(), iv.data()));
    Bytes data = plain;
    encrypt.encrypt(data.data(), 1);
    encrypt.encrypt(data.data() + 1, 33);
    encrypt.encrypt(data.data() + 34, 36);
    CHECK(hexOf(data) == vectors::kCfb8Cipher);
    decrypt.decrypt(data.data(), 20);
    decrypt.decrypt(data.data() + 20, 50);
    CHECK(data == plain);
}

void test_rsa() {
    const Bytes privateKey = base64Decode(vectors::kPrivateKeyBase64);
    CHECK(!privateKey.empty());
    Bytes signature;
    std::string error;
    CHECK(rsaSign(privateKey, bytesOf("a test message that is signed"), signature, error));
    CHECK(hexOf(signature) == vectors::kSignatureHex);  // (PKCS#1 v1.5 signing gives the same bytes every time)
    CHECK(signature.size() == 256);
    {  // a chat message: the bytes the signature covers are put together the way the game does, and signed the same as by another implementation
        std::array<std::uint8_t, 16> sender{}, session{};
        for (std::size_t i = 0; i < 16; ++i) {
            sender[i] = static_cast<std::uint8_t>(i + 1);
            session[i] = static_cast<std::uint8_t>(0x80 + i);
        }
        const Bytes payload = chatSignaturePayload(sender, session, 3, 0x0123456789abcdefLL, 1700000000LL, "héllo ✓", {});
        CHECK(payload.size() == 4 + 16 + 16 + 4 + 8 + 8 + 4 + 10 + 4);  // (the text is 7 characters and 10 bytes)
        CHECK(payload[0] == 0 && payload[3] == 1);
        Bytes chatSignature;
        CHECK(rsaSign(privateKey, payload, chatSignature, error));
        CHECK(hexOf(chatSignature) == vectors::kChatSignatureHex);
        // with two messages of others seen, their signatures are in what is signed
        std::vector<std::array<std::uint8_t, 256>> seen(2);
        for (std::size_t i = 0; i < 256; ++i) {
            seen[0][i] = static_cast<std::uint8_t>(i);
            seen[1][i] = static_cast<std::uint8_t>(255 - i);
        }
        const Bytes withSeen = chatSignaturePayload(sender, session, 3, 0x0123456789abcdefLL, 1700000000LL, "héllo ✓", seen);
        CHECK(withSeen.size() == payload.size() + 2 * 256);
        Bytes seenSignature;
        CHECK(rsaSign(privateKey, withSeen, seenSignature, error));
        CHECK(hexOf(seenSignature) == vectors::kChatSignatureSeenHex);
    }
}

void test_account_texts() {
    CHECK(base64Decode("AQID") == (Bytes{1, 2, 3}));
    CHECK(base64Decode("AQI=") == (Bytes{1, 2}));
    CHECK(base64Decode("AQ I\nD") == (Bytes{1, 2, 3}));  // (whitespace is skipped)
    CHECK(base64Decode("A*ID").empty());
    const std::string pem = "-----BEGIN RSA PRIVATE KEY-----\nAQID\nBAUG\n-----END RSA PRIVATE KEY-----\n";
    CHECK(pemBody(pem) == (Bytes{1, 2, 3, 4, 5, 6}));
    CHECK(parseIsoMillis("1970-01-01T00:00:00Z") == 0);
    CHECK(parseIsoMillis("2020-02-29T12:34:56.789012Z") == 1582979696789LL);
    CHECK(parseIsoMillis("2038-01-19T03:14:08Z") == 2147483648000LL);
    CHECK(parseIsoMillis("not a time") == -1);
    std::array<std::uint8_t, 16> id{};
    CHECK(parseUuid("069a79f4-44e9-4726-a5be-fca90e38aaf5", id));
    CHECK(id[0] == 0x06 && id[15] == 0xf5 && id[7] == 0x26);
    CHECK(uuidWithoutDashes(id) == "069a79f444e94726a5befca90e38aaf5");
    CHECK(!parseUuid("069a79f4-44e9", id));
    CHECK(!parseUuid("zz9a79f444e94726a5befca90e38aaf5", id));
    // the answer of the certificates request
    const std::string body = std::string("{\"keyPair\":{\"privateKey\":\"-----BEGIN RSA PRIVATE KEY-----\\nAQID\\n-----END RSA PRIVATE KEY-----\\n\",") +
                             "\"publicKey\":\"-----BEGIN RSA PUBLIC KEY-----\\nBAUG\\n-----END RSA PUBLIC KEY-----\\n\"}," + "\"publicKeySignature\":\"CQkJ\",\"publicKeySignatureV2\":\"BwgJ\"," +
                             "\"expiresAt\":\"2020-02-29T12:34:56.789012Z\",\"refreshedAfter\":\"2020-02-29T00:00:00Z\"}";
    ChatKeys keys;
    std::string error;
    CHECK(parseChatKeysResponse(body, keys, error));
    CHECK(keys.privateKey == (Bytes{1, 2, 3}) && keys.publicKey == (Bytes{4, 5, 6}));
    CHECK(keys.signature == (Bytes{7, 8, 9}));  // (the one that includes the player's id)
    CHECK(keys.expiresAtMillis == 1582979696789LL);
    CHECK(!parseChatKeysResponse("{}", keys, error));
}

#ifdef _WIN32
// A connection that goes encrypted in the middle: the packet that carries the key is plain, the server says that it starts (apply_options), the answer to that is plain
// still, and everything after it is AES-CFB8 in both directions, each with its own key. A thread on the other end of a
// socket on this machine plays the server with the same cipher (which is checked against another implementation above); no server is needed.
void test_encrypted_connection() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = 0;
    CHECK(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    CHECK(::listen(listener, 1) == 0);
    int length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    const int port = ntohs(address.sin_port);

    StreamKeys keys;
    for (std::uint8_t i = 0; i < 16; ++i) keys.inKey[i] = i, keys.inIv[i] = 20 + i, keys.outKey[i] = 40 + i, keys.outIv[i] = 60 + i;
    bool serverSawKey = false, serverSawApplied = false, serverSawReply = false;
    std::thread server([&] {
        SOCKET c = ::accept(listener, nullptr, nullptr);
        const DWORD timeout = 5000;
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        const auto readExact = [&](std::uint8_t* out, std::size_t n) {
            std::size_t got = 0;
            while (got < n) {
                const int r = ::recv(c, reinterpret_cast<char*>(out + got), static_cast<int>(n - got), 0);
                if (r <= 0) return false;
                got += static_cast<std::size_t>(r);
            }
            return true;
        };
        std::uint8_t frame[64] = {};
        // 1: the key packet, as it is: its length, the id 1, the body
        if (!readExact(frame, 1) || frame[0] != 4 || !readExact(frame + 1, 4)) return;
        serverSawKey = frame[1] == 1 && frame[2] == 0xAA && frame[3] == 0xBB && frame[4] == 0xCC;
        // 2: from here on the server's way is encrypted: it sends a packet (id 5, "hello"), in one go with the one that says so
        Cfb8 send, receive;
        if (!send.init(keys.inKey.data(), keys.inIv.data()) || !receive.init(keys.outKey.data(), keys.outIv.data())) return;
        std::uint8_t out[10] = {2, login_in::ApplyOptions, 1, 6, 5, 'h', 'e', 'l', 'l', 'o'};
        send.encrypt(out + 3, sizeof out - 3);
        ::send(c, reinterpret_cast<const char*>(out), sizeof out, 0);
        std::uint8_t applied[2] = {};
        if (!readExact(applied, sizeof applied)) return;
        serverSawApplied = applied[0] == 1 && applied[1] == login_out::OptionsApplied;
        // ... and reads the answer (id 9, "world")
        std::uint8_t reply[7] = {};
        if (!readExact(reply, sizeof reply)) return;
        receive.decrypt(reply, sizeof reply);
        serverSawReply = reply[0] == 6 && reply[1] == 9 && std::string(reinterpret_cast<char*>(reply + 2), 5) == "world";
        ::closesocket(c);
    });

    Connection connection;
    std::string error;
    CHECK(connection.connect("127.0.0.1", port, error));
    CHECK(connection.sendKeys(1, Bytes{0xAA, 0xBB, 0xCC}, keys));
    Packet packet;
    bool got = false;
    for (int i = 0; i < 500 && !got; ++i) {
        got = connection.poll(packet) && packet.id == 5;
        if (!got) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(got);
    CHECK(std::string(packet.body.begin(), packet.body.end()) == "hello" && connection.encrypted());
    connection.send(9, Bytes{'w', 'o', 'r', 'l', 'd'});
    server.join();
    connection.close();
    ::closesocket(listener);
    CHECK(serverSawKey);    // the key went out as it was, so that the server could read it
    CHECK(serverSawApplied);
    CHECK(serverSawReply);  // and what the client sent after it was encrypted
}
#endif

#ifdef _WIN32
// Old colour codes inside a component's text (Hypixel's team prefixes, "§7[VIP] "): read as styles, as the game's font does.
void test_legacy_codes_in_components() {
    const std::string text = "\xC2\xA7" "7Gray \xC2\xA7" "c\xC2\xA7" "lRed";
    Bytes nbt = {8, 0, static_cast<std::uint8_t>(text.size())};  // a bare string tag
    nbt.insert(nbt.end(), text.begin(), text.end());
    Reader r(nbt);
    const StyledText styled = readComponent(r);
    CHECK(styled.size() == 2);
    CHECK(styled[0].text == "Gray " && styled[0].hasColor && styled[0].rgb == 0xAAAAAA && !styled[0].bold);
    CHECK(styled[1].text == "Red" && styled[1].rgb == 0xFF5555 && styled[1].bold);
}

// Numbers among the arguments of a translated text, as they come in a list of several kinds: each in a compound with an empty name.
void test_numbers_in_components() {
    setComponentTranslator([](const std::string& key) { return key == "give" ? std::string("Gave %s %s") : key; });
    Writer w;
    w.u8(10);
    w.u8(8), w.i16(9), w.raw(bytesOf("translate")), w.i16(4), w.raw(bytesOf("give"));
    w.u8(9), w.i16(4), w.raw(bytesOf("with")), w.u8(10), w.i32(2);
    w.u8(3), w.i16(0), w.i32(5), w.u8(0);
    w.u8(8), w.i16(0), w.i16(5), w.raw(bytesOf("Stone")), w.u8(0);
    w.u8(0);
    Reader r(w.data);
    std::string plain;
    for (const TextSpan& span : readComponent(r)) plain += span.text;
    setComponentTranslator({});
    CHECK(r.ok && plain == "Gave 5 Stone");
}

// A whisper, as its chat type says: grey and slanted, the sender's own colour kept.
void test_chat_types() {
    setComponentTranslator([](const std::string& key) { return key == "whisper" ? std::string("%s whispers to you: %s") : key; });
    NbtTag style = NbtTag::compound();
    style.put("color", NbtTag::ofString("gray")).put("italic", NbtTag::ofBool(true));
    NbtTag chat = NbtTag::compound();
    chat.put("translation_key", NbtTag::ofString("whisper")).put("parameters", NbtTag::ofList({NbtTag::ofString("sender"), NbtTag::ofString("content")})).put("style", std::move(style));
    NbtTag type = NbtTag::compound();
    type.put("chat", std::move(chat));
    const std::vector<ChatDecoration> types = {ChatDecoration{}, chatDecorationOf(type)};
    const auto line = [&](int kind) {
        Writer w;
        w.varint(kind);
        w.u8(8), w.i16(7), w.raw(bytesOf("\xC2\xA7" "cAlex"));
        w.boolean(false);
        Reader r(w.data);
        StyledText text = readBoundChat(r, types, StyledText{TextSpan{"hello"}});
        CHECK(r.ok && r.left() == 0);
        return text;
    };
    const StyledText whisper = line(2);
    CHECK(whisper.size() == 3 && whisper[0].text == "Alex" && whisper[0].rgb == 0xFF5555 && whisper[0].italic);
    if (whisper.size() == 3) CHECK(whisper[1].text == " whispers to you: " && whisper[1].rgb == 0xAAAAAA && whisper[2].text == "hello" && whisper[2].hasColor);
    std::string plain;
    for (const TextSpan& span : line(9)) plain += span.text;  // (a kind this game was not told of)
    setComponentTranslator({});
    CHECK(plain == "<Alex> hello");
}

// A server whose dimension type is 0..256 tall (an old world behind a proxy) sends 16 sections a chunk: they go to the chunk's sections 4..19.
void test_short_dimension_chunk() {
    Bytes section = {0x10, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00};  // 4096 blocks, no fluid; every block state 1; every biome 0
    Bytes packet = {0x00, 0x80, 0x01};  // no heightmaps; the size of the data: 16 times 8
    for (int i = 0; i < 16; ++i) packet.insert(packet.end(), section.begin(), section.end());
    std::string error;
    Reader all(packet);
    CHECK(decodeChunk(all, 30000, error) == nullptr);  // read as 24 sections it does not fit
    Reader r(packet);
    const auto chunk = decodeChunk(r, 30000, error, 4, 16);
    CHECK(chunk != nullptr && !chunk->sections[3] && chunk->sections[4] && chunk->sections[19] && !chunk->sections[20]);
}

// The biomes of a chunk: one for every block (26.4.1), of which the middle of each cell of 4 x 4 x 4 is kept.
void test_chunk_biomes() {
    Writer data;
    for (int s = 0; s < 24; ++s) {
        data.i16(0), data.i16(0);
        data.u8(0), data.varint(0);  // air
        if (s != 5) {
            data.u8(0), data.varint(1);
            continue;
        }
        data.u8(1);                                        // one bit: a palette of two
        data.varint(2), data.varint(1), data.varint(2);
        for (int l = 0; l < 64; ++l) {                     // (64 blocks each: four rows of x)
            const int y = l >> 2;
            data.i64(y >= 4 && y < 8 ? static_cast<std::int64_t>(0xFFF0FFF0FFF0FFF0ull) : 0);  // the second one from y 4 to 7 and x 4 on
        }
    }
    Writer packet;
    packet.varint(0);
    packet.varint(static_cast<std::int32_t>(data.data.size()));
    packet.raw(data.data);
    const std::vector<std::uint8_t> ours = {7, 8, 9};  // the server's numbers to this game's
    std::string error;
    Reader r(packet.data);
    const auto chunk = decodeChunk(r, 30000, error, 0, 24, &ours);
    CHECK(chunk != nullptr && chunk->biomes && r.left() == 0);
    if (!chunk || !chunk->biomes) return;
    const int y0 = -64 + 5 * 16;
    CHECK(chunk->biomes->at(0, y0 - 1, 0) == 8 && chunk->biomes->at(5, y0 + 1, 5) == 8);
    CHECK(chunk->biomes->at(3, y0 + 5, 9) == 8 && chunk->biomes->at(4, y0 + 5, 9) == 9 && chunk->biomes->at(15, y0 + 7, 0) == 9);
    CHECK(chunk->biomes->at(15, y0 + 8, 0) == 8);
}

// The light a server sends with a chunk (ClientboundLightUpdatePacketData): bit i of each set is the section i - 1, what is over the sections sent is in
// full sky, a section of one level all through is kept as that, and a gap under them is not guessed.
void test_chunk_light() {
    const auto packet = [](int skyBits, int emptySky) {
        Writer w;
        for (const int bits : {skyBits, 1 << 5, emptySky, 0}) {
            w.varint(bits == 0 ? 0 : 1);
            if (bits != 0) w.u8(bits);
        }
        w.varint(2);  // the sections 4 and 5: one of 7 all through, one with a 3 in its first block
        for (int k = 0; k < 2; ++k) {
            w.varint(2048);
            for (int i = 0; i < 2048; ++i) w.u8(k == 0 ? 0x77 : i == 0 ? 0xF3 : 0xFF);
        }
        w.varint(1);  // a torch in section 4
        w.varint(2048);
        for (int i = 0; i < 2048; ++i) w.u8(i == 0 ? 0xE0 : 0);
        return w.data;
    };
    const Bytes whole = packet(3 << 5, 31);
    Reader r(whole);
    const auto light = decodeChunkLight(r, 0, 24, true);
    CHECK(light != nullptr && r.left() == 0);
    if (light) {
        CHECK(light->skyAt(0, 0, 0) == 7 && !light->sky[4] && light->skyAt(0, 16, 0) == 3 && light->skyAt(1, 16, 0) == 15);
        CHECK(light->skyAt(0, 40, 0) == 15 && light->skyAt(0, -1, 0) == 0);
        CHECK(light->blockAt(1, 0, 0) == 14 && light->blockAt(0, 0, 0) == 0);
    }
    const Bytes gap = packet(3 << 5, 15);
    Reader g(gap);
    CHECK(decodeChunkLight(g, 0, 24, true) == nullptr);
    Reader nether(gap);
    const auto dark = decodeChunkLight(nether, 0, 24, false);
    CHECK(dark != nullptr && dark->skyAt(0, 40, 0) == 0 && dark->blockAt(1, 0, 0) == 14);
}

// Keep-alives are answered by the connection's reader thread (the game's network thread does it), with nothing polling the queue: a client busy
// with a long queue of chunks is not timed out. The server ends the login (id 2), then asks with a configuration keep-alive (id 4).
void test_keep_alive_answered() {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    CHECK(::listen(listener, 1) == 0);
    int length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    std::uint8_t reply[13] = {};
    std::thread server([&] {
        SOCKET c = ::accept(listener, nullptr, nullptr);
        const DWORD timeout = 5000;
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        const std::uint8_t out[] = {2, 2, 0, 9, 4, 1, 2, 3, 4, 5, 6, 7, 8};  // login finished, no options; keep_alive 0x0102030405060708
        ::send(c, reinterpret_cast<const char*>(out), sizeof out, 0);
        std::size_t got = 0;
        while (got < 12) {
            const int r = ::recv(c, reinterpret_cast<char*>(reply + got), static_cast<int>(12 - got), 0);
            if (r <= 0) break;
            got += static_cast<std::size_t>(r);
        }
        ::closesocket(c);
    });
    Connection connection;
    std::string error;
    CHECK(connection.connect("127.0.0.1", ntohs(address.sin_port), error));
    server.join();  // (no poll: the answer came from the reader)
    CHECK(reply[0] == 1 && reply[1] == login_out::LoginAcknowledged);
    CHECK(reply[2] == 9 && reply[3] == 4 && reply[4] == 1 && reply[11] == 8);
    Packet packet;
    CHECK(connection.poll(packet) && packet.id == 2);  // the login packet is queued as before
    CHECK(!connection.poll(packet));                   // the keep-alive is not
    connection.close();
    ::closesocket(listener);
}

// A player sent on from another server says so in the greeting (intention 3), brings the cookies kept for this one, keeps new ones, answers for one that is
// not there, and is sent on again.
void test_transfer() {
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    CHECK(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
    CHECK(::listen(listener, 1) == 0);
    int length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    Bytes heard;
    std::thread server([&] {
        SOCKET c = ::accept(listener, nullptr, nullptr);
        const DWORD timeout = 1500;
        ::setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof timeout);
        const auto say = [&](int id, const Writer& body) {
            Writer frame;
            frame.varint(static_cast<std::int32_t>(body.data.size()) + 1);
            frame.varint(id);
            frame.raw(body.data);
            ::send(c, reinterpret_cast<const char*>(frame.data.data()), static_cast<int>(frame.data.size()), 0);
        };
        Writer ask, done, store, askNew, askNone, away;
        ask.string("lobby:ticket");
        say(login_in::CookieRequest, ask);
        done.uuid({});
        done.string("Bob");
        done.varint(0);
        say(login_in::LoginFinished, done);
        store.string("lobby:rank");
        store.varint(3);
        store.raw({7, 8, 9});
        say(config_in::StoreCookie, store);
        askNew.string("lobby:rank");
        say(config_in::CookieRequest, askNew);
        askNone.string("lobby:none");
        say(config_in::CookieRequest, askNone);
        away.string("games.example");
        away.varint(25570);
        away.varint(0);
        say(config_in::Transfer, away);
        std::uint8_t part[512];
        for (int r; (r = ::recv(c, reinterpret_cast<char*>(part), sizeof part, 0)) > 0;) heard.insert(heard.end(), part, part + r);
        ::closesocket(c);
    });
    const auto registry = BlockRegistry::makeMinimal();
    MultiplayerClient client(*registry);
    client.carryCookies({{"lobby:ticket", {1, 2}}});
    client.start("127.0.0.1", ntohs(address.sin_port), "Bob");
    std::string to;
    int port = 0;
    RemoteHandler h;
    h.transfer = [&](const std::string& host, int p) { to = host, port = p; };
    for (int i = 0; i < 200 && to.empty(); ++i) {
        client.pump(h);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    server.join();
    CHECK(to == "games.example" && port == 25570);
    CHECK(client.cookies().size() == 2 && client.cookies().at("lobby:rank") == (Bytes{7, 8, 9}));
    const auto said = [&](int id, const char* name, const Bytes& rest) {
        Writer body;
        body.varint(id);
        body.string(name);
        body.raw(rest);
        return std::search(heard.begin(), heard.end(), body.data.begin(), body.data.end()) != heard.end();
    };
    CHECK(!heard.empty() && heard.size() > heard[0] && heard[heard[0]] == 3);  // the greeting's last byte
    CHECK(said(login_out::CookieResponse, "lobby:ticket", {1, 2, 1, 2}));
    CHECK(said(config_out::CookieResponse, "lobby:rank", {1, 3, 7, 8, 9}));
    CHECK(said(config_out::CookieResponse, "lobby:none", {0}));
    ::closesocket(listener);
}

// Joining connects in the background: an address with no one there closes the connection with the reason, one that never answers (a machine that
// is off) holds neither the caller nor close(), and one that is there gets the greeting first.
void test_connect_later() {
    const auto clock = [] { return std::chrono::steady_clock::now(); };
    const auto since = [&](auto from) { return std::chrono::duration<double>(clock() - from).count(); };
    WSADATA data;
    ::WSAStartup(MAKEWORD(2, 2), &data);
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    CHECK(::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0);
    int length = sizeof address;
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length);
    {  // bound, but not listening: refused
        Connection connection;
        connection.connectLater("127.0.0.1", ntohs(address.sin_port), {});
        for (int i = 0; i < 1200 && connection.open(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        CHECK(!connection.open() && connection.closedReason().find("nothing answered") != std::string::npos);
    }
    {  // (203.0.113.0/24 is kept for examples: no machine has it)
        const auto from = clock();
        Connection connection;
        connection.connectLater("203.0.113.1", 25565, {});
        CHECK(since(from) < 0.5);
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        connection.close();
        CHECK(since(from) < 2.0);
    }
    CHECK(::listen(listener, 1) == 0);
    std::uint8_t got[7] = {};
    std::thread server([&] {
        SOCKET c = ::accept(listener, nullptr, nullptr);
        for (int n = 0; n < 7;) {
            const int r = ::recv(c, reinterpret_cast<char*>(got + n), 7 - n, 0);
            if (r <= 0) break;
            n += r;
        }
        ::closesocket(c);
    });
    Connection connection;
    connection.connectLater("127.0.0.1", ntohs(address.sin_port), {{0, Bytes{5, 6}}, {0, Bytes{7}}});
    server.join();
    CHECK(got[0] == 3 && got[1] == 0 && got[2] == 5 && got[3] == 6 && got[4] == 2 && got[5] == 0 && got[6] == 7);
    connection.close();
    ::closesocket(listener);
}
#endif

// Which messages of others were seen (the game's LastSeenMessagesTracker): the ring of twenty, the bits, the checksum of the signatures, the count since the last report.
void test_last_seen() {
    LastSeenTracker tracker;
    LastSeenTracker::Update none = tracker.generateAndApplyUpdate();
    CHECK(none.offset == 0 && none.acknowledged == 0 && none.seen.empty() && none.checksum == 1);  // (the checksum of an empty list is 1)
    MessageSignature first{}, second{};
    first.fill(1);
    second.fill(2);
    CHECK(tracker.addPending(first));
    CHECK(!tracker.addPending(first));  // the same one twice counts once
    CHECK(tracker.offset() == 1);
    LastSeenTracker::Update one = tracker.generateAndApplyUpdate();
    CHECK(one.offset == 1 && one.seen.size() == 1 && one.seen[0] == first);
    CHECK(one.acknowledged == (1u << 19));  // the newest is the last of the twenty places
    CHECK(one.checksum == 32);              // worked out with another implementation (Arrays.hashCode of the bytes, then 31 * 1 + that, the low byte)
    CHECK(tracker.offset() == 0);
    CHECK(tracker.addPending(second));
    LastSeenTracker::Update two = tracker.generateAndApplyUpdate();
    CHECK(two.offset == 1 && two.seen.size() == 2 && two.seen[0] == first && two.seen[1] == second);  // the first stays acknowledged
    CHECK(two.acknowledged == ((1u << 19) | (1u << 18)));
    CHECK(two.checksum == 225);
    // twenty-one messages: the oldest falls out of the window
    LastSeenTracker many;
    for (int i = 0; i < 21; ++i) {
        MessageSignature s{};
        s.fill(static_cast<std::uint8_t>(10 + i));
        CHECK(many.addPending(s));
    }
    const LastSeenTracker::Update window = many.generateAndApplyUpdate();
    CHECK(window.offset == 21 && window.seen.size() == 20 && window.acknowledged == 0xFFFFFu);
    CHECK(window.seen[0][0] == 11 && window.seen[19][0] == 30);  // (the message 10 is gone)
}

// The skin a profile names (only a picture on the game's own texture server is followed), and an old 64x32 skin made into a 64x64 one the way the game does it.
void test_skins() {
    const auto slim = parseTexturesProperty("eyJ0aW1lc3RhbXAiOjEsInByb2ZpbGVJZCI6IngiLCJwcm9maWxlTmFtZSI6InkiLCJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2IiwibWV0YWRhdGEiOnsibW9kZWwiOiJzbGltIn19fX0=");
    CHECK(slim && slim->hash == "abc123def456" && slim->slim);
    const auto wide = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHBzOi8vdGV4dHVyZXMubWluZWNyYWZ0Lm5ldC90ZXh0dXJlLzAxMjM0NTY3ODlhYmNkZWYifX19");
    CHECK(wide && wide->hash == "0123456789abcdef" && !wide->slim);  // (no metadata: the wide model)
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly9ldmlsLmV4YW1wbGUvdGV4dHVyZS9hYmMxMjMifX19"));  // another host
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvLi4vLi4veCJ9fX0="));  // not a hash
    CHECK(!parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJDQVBFIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzIn19fQ=="));  // a cape, not a skin
    CHECK(!parseTexturesProperty("not base64 at all"));
    {  // a cape next to the skin: its hash is kept (only from the game's own texture server)
        const auto caped = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2In0sIkNBUEUiOnsidXJsIjoiaHR0cHM6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvMDEyMzQ1Njc4OWFiY2RlZiJ9fX0=");
        CHECK(caped && caped->hash == "abc123def456" && caped->capeHash == "0123456789abcdef");
        const auto foreign = parseTexturesProperty("eyJ0ZXh0dXJlcyI6eyJTS0lOIjp7InVybCI6Imh0dHA6Ly90ZXh0dXJlcy5taW5lY3JhZnQubmV0L3RleHR1cmUvYWJjMTIzZGVmNDU2In0sIkNBUEUiOnsidXJsIjoiaHR0cDovL2V2aWwuZXhhbXBsZS90ZXh0dXJlL2FiYzEyMyJ9fX0=");
        CHECK(foreign && foreign->capeHash.empty());
        CHECK(slim && slim->capeHash.empty());
    }

    // 64x32: every pixel is (x, y, 7) and half transparent, so that what happens to the pixels shows
    Image old;
    old.width = 64;
    old.height = 32;
    old.rgba.resize(64u * 32u * 4u);
    for (int y = 0; y < 32; ++y) {
        for (int x = 0; x < 64; ++x) {
            unsigned char* p = &old.rgba[(static_cast<std::size_t>(y) * 64u + static_cast<std::size_t>(x)) * 4u];
            p[0] = static_cast<unsigned char>(x);
            p[1] = static_cast<unsigned char>(y);
            p[2] = 7;
            p[3] = 200;
        }
    }
    const auto at = [](const Image& image, int x, int y) { return &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4u]; };
    const Image made = prepareSkin(old);
    CHECK(made.width == 64 && made.height == 64);
    // the right leg's top (4,16) 4x4 goes to (20,48) mirrored: its left edge ends up on the right
    CHECK(at(made, 23, 48)[0] == 4 && at(made, 23, 48)[1] == 16);
    CHECK(at(made, 20, 51)[0] == 7 && at(made, 20, 51)[1] == 19);
    // the right arm's front (44,20) 4x12 goes to (36,52) (offset -8, 32) mirrored
    CHECK(at(made, 39, 52)[0] == 44 && at(made, 39, 52)[1] == 20);
    // the base layers are opaque, the copies too; the hat area (all of it was opaque enough: 200 is not under 128) is made see-through
    CHECK(at(made, 10, 5)[3] == 255 && at(made, 30, 20)[3] == 255 && at(made, 23, 48)[3] == 255 && at(made, 40, 5)[3] == 0);
    // a hat area with a transparent pixel is left alone
    Image hatted = old;
    hatted.rgba[(static_cast<std::size_t>(3) * 64u + 40u) * 4u + 3u] = 50;
    const Image kept = prepareSkin(hatted);
    CHECK(at(kept, 41, 5)[3] == 200 && at(kept, 40, 3)[3] == 50);
    // a modern skin keeps its size and gets only the opaque base layers
    Image modern;
    modern.width = 64;
    modern.height = 64;
    modern.rgba.assign(64u * 64u * 4u, 100);
    const Image same = prepareSkin(modern);
    CHECK(same.height == 64 && at(same, 10, 5)[3] == 255 && at(same, 40, 5)[3] == 100 && at(same, 5, 40)[3] == 100);  // (the second layers keep their alpha)
    Image odd;
    odd.width = 128;
    odd.height = 128;
    odd.rgba.assign(128u * 128u * 4u, 255);
    CHECK(prepareSkin(odd).empty());  // (only the two sizes are known)
}

// The mobs that can be drawn (the table is checked against the game's files by the run that made it; here only what it says).
void test_mob_table() {
    CHECK(MobRenderer::supports("zombie") && MobRenderer::supports("pig") && MobRenderer::supports("sheep") && MobRenderer::supports("spider"));
    CHECK(MobRenderer::supports("arrow") && MobRenderer::supports("oak_boat") && MobRenderer::supports("bamboo_chest_raft"));
    CHECK(!MobRenderer::supports("item") && !MobRenderer::supports("player") && !MobRenderer::supports("painting") && !MobRenderer::supports(""));
    float width = 0.0f, height = 0.0f;
    CHECK(MobRenderer::sizeOf("zombie", width, height) && width == 0.6f && height == 1.95f);
    CHECK(MobRenderer::sizeOf("oak_boat", width, height) && width == 1.375f && height == 0.5625f);
    CHECK(!MobRenderer::sizeOf("item", width, height));
    CHECK(MobRenderer::attackable("zombie") && MobRenderer::attackable("oak_boat") && !MobRenderer::attackable("arrow") && !MobRenderer::attackable("item"));
    const std::vector<std::string> types = MobRenderer::supportedTypes();
    CHECK(types.size() > 40);
    for (std::size_t i = 0; i < types.size(); ++i) {
        for (std::size_t j = i + 1; j < types.size(); ++j) CHECK(types[i] != types[j]);  // (each type once)
    }
}

// A command tree as a server sends it, and which arguments of what is typed are messages to sign.
void test_server_commands() {
    Writer w;
    w.varint(6);
    const auto node = [&](int flags, std::vector<int> children, int redirect, const char* name, int parser) {
        w.u8(flags);
        w.varint(static_cast<std::int32_t>(children.size()));
        for (const int c : children) w.varint(c);
        if (flags & 8) w.varint(redirect);
        if ((flags & 3) != 0) w.string(name);
        if ((flags & 3) == 2) {
            w.varint(parser);
            if (parser == 12) w.u8(0);  // an entity: one or many, players or all
            if (parser == 15) {         // a float with a least and a most
                w.u8(3);
                w.f32(0.0f);
                w.f32(1.0f);
            }
        }
    };
    node(0, {1, 2}, -1, "", -1);           // 0: the root
    node(1, {3}, -1, "msg", -1);            // 1: msg
    node(1, {5}, -1, "say", -1);            // 2: say
    node(2, {4}, -1, "targets", 12);        // 3: <targets> (an entity)
    node(2 | 4 | 16, {}, -1, "message", 33);  // 4: <message>, a message
    w.varint(4);                              // (with words suggested for it)
    w.varint(2);
    w.string("yes");
    w.string("no");
    node(2 | 4, {}, -1, "message", 33);     // 5: <message>
    w.varint(0);                            // the root is node 0
    ServerCommands commands;
    Reader r(w.data);
    CHECK(commands.read(r) && !commands.empty());
    auto args = commands.signableArguments("msg Steve hello world");
    CHECK(args.size() == 1 && args[0].name == "message" && args[0].value == "hello world");
    args = commands.signableArguments("say hi");
    CHECK(args.size() == 1 && args[0].value == "hi");
    args = commands.signableArguments("msg @a[team=red, limit=2] yo");  // a selector with a space in its brackets is one word
    CHECK(args.size() == 1 && args[0].value == "yo");
    CHECK(commands.signableArguments("msg Steve").empty());       // no message yet
    CHECK(commands.signableArguments("gamemode creative").empty());  // not in the tree
    CHECK(commands.signableArguments("").empty());
    // a tree that cannot be read leaves nothing behind
    Writer bad;
    bad.varint(2);
    bad.u8(0);
    bad.varint(1);
    bad.varint(5);  // a child that is not there... and the data ends
    Reader badReader(bad.data);
    ServerCommands none;
    CHECK(!none.read(badReader) && none.empty());
}

// A villager's offer as the network writes it (what it costs, what it gives, how often it was used, what moves the price) and the packet of several.
void test_trade_offers() {
    ComponentIds ids;
    ids.damage = 3;
    Writer w;
    w.varint(5);   // costA: the item,
    w.varint(3);   // how many,
    w.varint(0);   // no condition on its components
    w.varint(2);   // the result: how many (a stack says this first), then the item, and no components added or removed
    w.varint(9);
    w.varint(0);
    w.varint(0);
    w.boolean(true);  // costB
    w.varint(7);
    w.varint(1);
    w.varint(0);
    w.boolean(false);  // not out of stock
    w.i32(1);          // used once
    w.i32(12);         // of twelve
    w.i32(5);          // experience
    w.i32(-2);         // the price of this player
    w.f32(0.05f);
    w.i32(3);          // demand
    w.varint(99);      // something after
    Reader r(w.data);
    TradeOffer offer;
    CHECK(readTradeOffer(r, ids, offer));
    CHECK(static_cast<int>(offer.costA.item) == 5 && offer.costA.count == 3);
    CHECK(static_cast<int>(offer.result.item) == 9 && offer.result.count == 2);
    CHECK(static_cast<int>(offer.costB.item) == 7 && offer.costB.count == 1);
    CHECK(!offer.outOfStock && offer.uses == 1 && offer.maxUses == 12 && offer.xp == 5 && offer.specialPriceDiff == -2 && offer.demand == 3);
    CHECK(offer.priceMultiplier > 0.049f && offer.priceMultiplier < 0.051f);
    CHECK(r.varint() == 99);  // the reader stands right after the offer
    // a trade of one thing, with a condition on a component that can be read (the damage)
    Writer one;
    one.varint(4);
    one.varint(1);
    one.varint(1);  // one condition: the damage is 17
    one.varint(3);
    one.varint(17);
    one.varint(1);  // the result: 1 of item 8
    one.varint(8);
    one.varint(0);
    one.varint(0);
    one.boolean(false);  // no second cost
    one.boolean(true);   // out of stock
    for (int i = 0; i < 4; ++i) one.i32(0);
    one.f32(0.0f);
    one.i32(0);
    Reader oneReader(one.data);
    TradeOffer second;
    CHECK(readTradeOffer(oneReader, ids, second));
    CHECK(second.costB.isEmpty() && second.outOfStock && static_cast<int>(second.result.item) == 8);
    // a cost with a condition that cannot be read is refused (nothing more can be told after it)
    Writer bad;
    bad.varint(4);
    bad.varint(1);
    bad.varint(1);
    bad.varint(77);
    Reader badReader(bad.data);
    TradeOffer none;
    CHECK(!readTradeOffer(badReader, ids, none));
}

// The point of a click on an entity (LpVec3): what is written is read back to within the precision of 15 bits of a scale, nothing at rest is one byte, and a big one has the
// scale's second part.
void test_lp_vec3() {
    const auto roundTrip = [](double x, double y, double z, double& rx, double& ry, double& rz) {
        Writer w;
        writeLpVec3(w, x, y, z);
        Reader r(w.data);
        readLpVec3(r, rx, ry, rz);
        return w.data.size();
    };
    double x = 9, y = 9, z = 9;
    CHECK(roundTrip(0, 0, 0, x, y, z) == 1 && x == 0 && y == 0 && z == 0);
    CHECK(roundTrip(0.25, -0.5, 0.125, x, y, z) == 6);
    CHECK(std::abs(x - 0.25) < 1e-4 && std::abs(y + 0.5) < 1e-4 && std::abs(z - 0.125) < 1e-4);
    CHECK(roundTrip(-0.3, 0.7, -0.9, x, y, z) == 6 && std::abs(x + 0.3) < 1e-4 && std::abs(y - 0.7) < 1e-4 && std::abs(z + 0.9) < 1e-4);
    CHECK(roundTrip(7.5, -3.0, 0.5, x, y, z) > 6);  // scale 8: more than three, so the scale goes on in a VarInt
    CHECK(std::abs(x - 7.5) < 8 * 1e-4 && std::abs(y + 3.0) < 8 * 1e-4 && std::abs(z - 0.5) < 8 * 1e-4);
    // the bytes of a known value: (1, 0, -1) is scale 1 and packs to 32766, 16383 and 0 at bits 3, 18 and 33
    Writer one;
    writeLpVec3(one, 1.0, 0.0, -1.0);
    const std::uint64_t expected = 1ull | (32766ull << 3) | (16383ull << 18) | (0ull << 33);
    CHECK(one.data.size() == 6 && one.data[0] == (expected & 0xFF) && one.data[1] == ((expected >> 8) & 0xFF));  // (then a big-endian int of the bits from the sixteenth up)
    CHECK(one.data[2] == ((expected >> 40) & 0xFF) && one.data[3] == ((expected >> 32) & 0xFF) && one.data[4] == ((expected >> 24) & 0xFF) && one.data[5] == ((expected >> 16) & 0xFF));
}

// The components that come with items from a server: each is read to its end (the reader stands right after the stack, so the next stack in a list is where it should be),
// and the colours that decide how an item looks are kept in the stack. The layouts are the game's codecs, read from its documented layout.
void test_item_components() {
    ComponentIds ids;
    ids.damage = 1;
    ids.kinds[10] = ComponentKind::DyedColor;
    ids.kinds[11] = ComponentKind::Lore;
    ids.kinds[12] = ComponentKind::PotionContents;
    ids.kinds[13] = ComponentKind::ItemTemplateList;
    ids.kinds[14] = ComponentKind::Profile;
    ids.kinds[15] = ComponentKind::AttributeModifiers;
    ids.kinds[16] = ComponentKind::CustomModelData;
    ids.kinds[17] = ComponentKind::Tool;
    ids.kinds[18] = ComponentKind::Equippable;
    ids.kinds[19] = ComponentKind::Consumable;
    ids.kinds[20] = ComponentKind::Identifier;
    const auto text = [](Writer& w, const std::string& s) { w.string(s); };
    const auto component = [&](Writer& w, const std::string& s) {  // a text component on the network: a string tag (type 8) with its text
        w.u8(8);
        w.u8(static_cast<std::uint8_t>(s.size() >> 8));
        w.u8(static_cast<std::uint8_t>(s.size() & 0xFF));
        for (const char c : s) w.u8(static_cast<std::uint8_t>(c));
    };
    {  // dyed leather: the colour is kept
        Writer w;
        w.varint(1); w.varint(7);  // one of item 7
        w.varint(1); w.varint(0);  // one component added
        w.varint(10); w.i32(0x00A06540);
        w.varint(99);              // what follows the stack
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.tintColor == 0xA06540 && r.varint() == 99);
    }
    {  // a potion with a colour of its own, with an effect, and a name; lore; then the next stack is where it should be
        Writer w;
        w.varint(1); w.varint(8);
        w.varint(3); w.varint(0);
        w.varint(12);
        w.boolean(true); w.varint(5);                 // the potion
        w.boolean(true); w.i32(0x112233);             // its own colour
        w.varint(1);                                  // one effect: number, amplifier, duration, three flags, nothing hidden
        w.varint(3); w.varint(0); w.varint(600); w.boolean(false); w.boolean(true); w.boolean(true); w.boolean(false);
        w.boolean(true); text(w, "custom");           // a name
        w.varint(11); w.varint(2); component(w, "line one"); component(w, "line two");  // the lore
        w.varint(20); text(w, "minecraft:thing");     // an item model
        w.varint(99);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.tintColor == 0x112233 && r.varint() == 99);
    }
    {  // items inside an item (a bundle's), a head with a profile, attribute modifiers, custom model data, a tool and an equippable piece
        Writer w;
        w.varint(2); w.varint(9);
        w.varint(6); w.varint(0);  // six components
        w.varint(13); w.varint(1); w.varint(4); w.varint(3); w.varint(1); w.varint(0); w.varint(10); w.i32(0x00FF0000);  // one thing inside: dyed red
        w.varint(14); w.boolean(true); for (int i = 0; i < 16; ++i) w.u8(static_cast<std::uint8_t>(i)); text(w, "Notch"); w.varint(1); text(w, "textures"); text(w, "e30="); w.boolean(false);
        w.boolean(false); w.boolean(false); w.boolean(false); w.boolean(false);  // (no skin pictures of its own, no arm model)
        w.varint(15); w.varint(1); w.varint(3); text(w, "minecraft:base_attack_damage"); w.u8(0x40); for (int i = 0; i < 7; ++i) w.u8(0); w.varint(0); w.varint(1); w.varint(0);
        w.varint(16); w.varint(1); w.u8(0x3F); w.u8(0x80); w.u8(0); w.u8(0); w.varint(0); w.varint(1); text(w, "red"); w.varint(0);
        w.varint(17); w.varint(1); w.varint(2); w.varint(8); w.boolean(true); w.f32(5.0f); w.boolean(false); w.f32(1.0f); w.varint(1); w.boolean(true);
        w.varint(18); w.varint(5); w.varint(3); w.boolean(false); w.boolean(false); w.boolean(false); for (int i = 0; i < 5; ++i) w.boolean(i == 0); w.varint(2);
        w.varint(99);
        Reader r(w.data);
        bool known = true;
        const ItemStack s = readItemStack(r, ids, known);
        CHECK(known && s.count == 2 && r.varint() == 99);
        CHECK(r.ok);
    }
    {  // a type that is not known stops the reading, and says so
        Writer w;
        w.varint(1); w.varint(7);
        w.varint(1); w.varint(0);
        w.varint(77);  // no such type in the table
        Reader r(w.data);
        bool known = true;
        (void)readItemStack(r, ids, known);
        CHECK(!known);
    }
    CHECK(componentKindOf("minecraft:dyed_color") == ComponentKind::DyedColor && componentKindOf("lore") == ComponentKind::Lore && componentKindOf("minecraft:no_such") == ComponentKind::Unknown);
}

}  // namespace

int signInTests();  // test_sign_in.cpp

int main() {
    g_failures += signInTests();
    test_varints();
    test_chunk_light();
#ifdef _WIN32
    test_connect_later();
#endif
    test_reader_runs_out();
    test_item_stacks();
    test_default_skins();
    test_entity_data_skipping();
    test_key_exchange();
    test_packet_ids();
    test_cfb8();
    test_rsa();
    test_account_texts();
    test_last_seen();
    test_skins();
    test_mob_table();
    test_server_commands();
    test_trade_offers();
    test_lp_vec3();
    test_item_components();
#ifdef _WIN32
    test_encrypted_connection();
    test_keep_alive_answered();
    test_transfer();
    test_numbers_in_components();
    test_chat_types();
    test_short_dimension_chunk();
    test_chunk_biomes();
    test_legacy_codes_in_components();
#endif
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "net protocol tests passed\n";
    return 0;
}
