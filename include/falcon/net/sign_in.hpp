#pragma once

#include "falcon/platform/http.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Signing in with a Microsoft account (no password ever touches Firecrest). Firecrest Builder does it and puts the account on the card; the game only renews it:
//   1. Microsoft gives a short code (startSignIn); the player enters it on Microsoft's page, on a phone or a computer, and signs in there;
//   2. finishSignIn, asked every few seconds, then gives a Microsoft token, which is traded for an Xbox Live token, that for an XSTS token,
//      and that for a Minecraft one (gameAccount);
//   3. Minecraft's service is asked what the account owns (entitlements) and for its profile.
// With the refresh token kept (Accounts), step 1 happens once.
namespace falcon::net {

// Firecrest's own application at Microsoft (public, not a secret; how it is made and approved: launcher/README.md, "Sign-in"). Empty until there is
// one: then nobody can sign in. FALCON_MS_CLIENT_ID=<id> (a line of the Wii's args.txt) is used instead of it, to try one without a new build.
inline constexpr const char* kClientId = "";
[[nodiscard]] std::string signInClientId();
// Whether anyone can sign in: without an id neither the game nor the builder offers accounts (Ty, 2026-12-23).
[[nodiscard]] inline bool signInOffered() { return !signInClientId().empty(); }

struct SignInError {
    std::string code;     // short and stable: "network", "invalid_grant", ...
    std::string message;  // fit to show
};
template <class T>
struct SignInResult {
    std::optional<T> value;
    SignInError error;
    [[nodiscard]] bool ok() const { return value.has_value(); }
    const T* operator->() const { return &*value; }
    T* operator->() { return &*value; }
    [[nodiscard]] static SignInResult success(T v) { return {std::move(v), {}}; }
    [[nodiscard]] static SignInResult fail(std::string code, std::string message) { return {std::nullopt, {std::move(code), std::move(message)}}; }
    [[nodiscard]] static SignInResult fail(SignInError e) { return {std::nullopt, std::move(e)}; }
};

struct MicrosoftTokens {
    std::string accessToken;
    std::string refreshToken;
};
// The Minecraft side of an account: whether it owns Java Edition, and the profile the game would use.
struct GameAccount {
    std::string accessToken;
    int expiresInSeconds = 0;
    bool ownsGame = false;    // the entitlements list "game_minecraft" or "product_minecraft"
    bool hasProfile = false;
    std::string uuid;         // 32 hex digits, no dashes
    std::string name;
};
// What the player types on Microsoft's page, and what the game asks with meanwhile whether that is done.
struct DeviceCode {
    std::string deviceCode, userCode, url;
    int expiresInSeconds = 0, intervalSeconds = 5;
};

// One request: how the network is reached (httpsRequest; the tests answer from a table). `form`: the body is a form, not JSON.
using SignInAsk = std::function<HttpAnswer(const std::string& method, const std::string& url, const std::string& bearer, const std::string& body, bool form)>;
[[nodiscard]] HttpAnswer askSystem(const std::string& method, const std::string& url, const std::string& bearer, const std::string& body, bool form);

class AuthService {
public:
    AuthService(SignInAsk ask, std::string clientId) : ask_(std::move(ask)), clientId_(std::move(clientId)) {}

    [[nodiscard]] bool configured() const { return !clientId_.empty(); }
    [[nodiscard]] SignInResult<DeviceCode> startSignIn() const;
    // Code "authorization_pending" while the player is not done, "slow_down" when asked too often.
    [[nodiscard]] SignInResult<MicrosoftTokens> finishSignIn(const std::string& deviceCode) const;
    // A new access token from the saved refresh token (code "invalid_grant" when it has expired or been revoked: sign in again).
    [[nodiscard]] SignInResult<MicrosoftTokens> refresh(const std::string& refreshToken) const;
    // Steps 2 and 3. Succeeds for an account that owns nothing too (ownsGame is false).
    [[nodiscard]] SignInResult<GameAccount> gameAccount(const std::string& microsoftAccessToken) const;

    // What the services say when something is wrong with the Xbox account (XSTS "XErr" codes).
    [[nodiscard]] static SignInError describeXstsError(long long xerr);

private:
    SignInAsk ask_;
    std::string clientId_;
};

// The accounts put on this card (Firecrest Builder does it, on a PC), a file each in one folder, and which of them plays. Whoever has such a file can
// play as the account until its player takes that back at Microsoft: it is never logged and never copied. Safe from any thread. Made with
// std::make_shared: a thread that waits for an answer keeps it alive, so closing the game never waits for a server.
struct KeptAccount {
    std::string refreshToken, accessToken, uuid, name;
    std::int64_t madeAt = 0, goodUntil = 0;  // of the access token, by this machine's clock (seconds)
};
class Accounts : public std::enable_shared_from_this<Accounts> {
public:
    explicit Accounts(std::filesystem::path folder, std::string clientId = signInClientId(), SignInAsk ask = askSystem, std::function<std::int64_t()> now = {});
    ~Accounts();
    Accounts(const Accounts&) = delete;
    Accounts& operator=(const Accounts&) = delete;

    struct Who {
        std::string uuid, name;
    };
    [[nodiscard]] std::vector<Who> list() const;  // by name
    [[nodiscard]] std::optional<KeptAccount> current() const;
    void choose(const std::string& uuid);         // who plays from now on; "": nobody (only servers that check no accounts)
    void remove(const std::string& uuid);         // its file is deleted
    // An access token of the current account that is still good, asking for a new one when the kept one (about a day) is not: seconds, so not on
    // the screen's thread.
    [[nodiscard]] SignInResult<std::string> token();
    void renewSoon();  // the same on a thread of its own, if it is needed: before the player picks a server

    // Adds an account: a sign-in on a thread of its own (the builder's), which looks at progress() meanwhile. What it keeps has no access token: the
    // machine that plays has another clock, and makes its own.
    enum class Phase { Idle, Asking, Code, Checking, Done, Failed };
    struct Progress {
        Phase phase = Phase::Idle;
        std::string code, url, message;  // (message: why it failed)
        std::int64_t codeGoodUntil = 0;
    };
    // False while the last one, given up, still waits for an answer: try again in a moment.
    [[nodiscard]] bool begin();
    void cancel();
    [[nodiscard]] Progress progress() const;
    [[nodiscard]] std::int64_t now() const { return now_(); }

private:
    [[nodiscard]] SignInResult<KeptAccount> finish(const MicrosoftTokens& tokens);
    [[nodiscard]] bool good(const KeptAccount& a) const;
    void start(std::function<void()> work);
    void run();
    void report(Progress p);
    bool save(const KeptAccount& a, bool renewed);  // (`renewed`: only if that account is still there)
    void saveChoice() const;

    const std::filesystem::path folder_;
    const AuthService service_;
    const std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;  // accounts_, chosen_, progress_
    std::mutex renewing_;       // (one renewal at a time: the second to ask gets the first one's token)
    std::vector<KeptAccount> accounts_;
    std::string chosen_;  // the uuid; empty: nobody
    Progress progress_;
    std::thread thread_;
    std::atomic<bool> cancelled_{false}, running_{false};
};

}  // namespace falcon::net
