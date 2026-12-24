// Signing in with a Microsoft account (net/sign_in): no network, a table answers. Part of falcon_net_tests.
#include "falcon/net/sign_in.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

using namespace falcon;
using namespace falcon::net;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(condition)                                                                \
    do {                                                                                \
        if (!(condition)) {                                                             \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++g_failures;                                                               \
        }                                                                               \
    } while (0)

// A network that answers from a table.
class FakeNet {
public:
    struct Call {
        std::string method, url, bearer, body;
        bool form = false;
    };
    // The replies for "METHOD url", given out in order; the last one repeats.
    void on(const std::string& method, const std::string& url, std::vector<HttpAnswer> replies) {
        const std::lock_guard<std::mutex> lock(mutex_);
        routes_[method + " " + url] = std::move(replies);
    }
    static HttpAnswer reply(int status, std::string body) {
        HttpAnswer r;
        r.status = status, r.body = std::move(body);
        return r;
    }
    static HttpAnswer unreachable() {
        HttpAnswer r;
        r.error = "no internet";
        return r;
    }
    int count(const std::string& method, const std::string& url) {
        const std::lock_guard<std::mutex> lock(mutex_);
        int n = 0;
        for (const Call& c : calls_) n += c.method == method && c.url == url ? 1 : 0;
        return n;
    }
    Call last(const std::string& method, const std::string& url) {
        const std::lock_guard<std::mutex> lock(mutex_);
        Call found;
        for (const Call& c : calls_) {
            if (c.method == method && c.url == url) found = c;
        }
        return found;
    }
    SignInAsk ask() {
        return [this](const std::string& method, const std::string& url, const std::string& bearer, const std::string& body, bool form) {
            const std::lock_guard<std::mutex> lock(mutex_);
            calls_.push_back({method, url, bearer, body, form});
            auto& replies = routes_[method + " " + url];
            if (replies.empty()) return unreachable();
            HttpAnswer r = replies.front();
            if (replies.size() > 1) replies.erase(replies.begin());
            return r;
        };
    }

private:
    std::mutex mutex_;
    std::map<std::string, std::vector<HttpAnswer>> routes_;
    std::vector<Call> calls_;
};

// ---- the services' answers -----------------------------------------------------------------------------------------------------

const char* kDeviceUrl = "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode";
const char* kTokenUrl = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
const char* kXblUrl = "https://user.auth.xboxlive.com/user/authenticate";
const char* kXstsUrl = "https://xsts.auth.xboxlive.com/xsts/authorize";
const char* kMcLoginUrl = "https://api.minecraftservices.com/authentication/login_with_xbox";
const char* kEntitlementsUrl = "https://api.minecraftservices.com/entitlements/mcstore";
const char* kProfileUrl = "https://api.minecraftservices.com/minecraft/profile";

void serveXboxChain(FakeNet& http, bool owns, bool profile) {
    http.on("POST", kXblUrl, {FakeNet::reply(200, R"({"Token":"xbl-token","DisplayClaims":{"xui":[{"uhs":"user-hash"}]}})")});
    http.on("POST", kXstsUrl, {FakeNet::reply(200, R"({"Token":"xsts-token","DisplayClaims":{"xui":[{"uhs":"user-hash"}]}})")});
    http.on("POST", kMcLoginUrl, {FakeNet::reply(200, R"({"access_token":"mc-token","expires_in":86400})")});
    http.on("GET", kEntitlementsUrl, {FakeNet::reply(200, owns ? R"({"items":[{"name":"product_minecraft"},{"name":"game_minecraft"}]})" : R"({"items":[]})")});
    http.on("GET", kProfileUrl, {profile ? FakeNet::reply(200, R"({"id":"069a79f444e94726a5befca90e38aaf5","name":"Steve"})") : FakeNet::reply(404, R"({"error":"NOT_FOUND"})")});
}

void test_sign_in() {
    FakeNet http;
    CHECK(AuthService(http.ask(), "").startSignIn().error.code == "not_configured" && http.count("POST", kDeviceUrl) == 0);

    AuthService auth(http.ask(), "our-id");
    http.on("POST", kDeviceUrl, {FakeNet::reply(200, R"({"device_code":"dev","user_code":"ABCD1234","verification_uri":"https://www.microsoft.com/link","expires_in":900,"interval":5})")});
    const auto code = auth.startSignIn();
    CHECK(code.ok() && code->deviceCode == "dev" && code->userCode == "ABCD1234" && code->url == "https://www.microsoft.com/link" && code->intervalSeconds == 5 && code->expiresInSeconds == 900);
    CHECK(http.last("POST", kDeviceUrl).form && http.last("POST", kDeviceUrl).body == "client_id=our-id&scope=XboxLive.signin%20offline_access");
    http.on("POST", kDeviceUrl, {FakeNet::reply(200, R"({"device_code":"dev","user_code":"A","verification_uri":"file:///c:/x"})")});  // (opened in the browser: https only)
    CHECK(auth.startSignIn().error.code == "bad_response");
    http.on("POST", kDeviceUrl, {FakeNet::reply(400, "{\"error\":\"unauthorized_client\",\"error_description\":\"AADSTS700016: no such application. Trace ID: 1\"}")});
    const auto unknown = auth.startSignIn();
    CHECK(unknown.error.code == "service" && unknown.error.message.ends_with("(unauthorized_client): AADSTS700016: no such application."));
    http.on("POST", kDeviceUrl, {FakeNet::unreachable()});
    CHECK(auth.startSignIn().error.code == "network");

    // while the player is on Microsoft's page, and how it can end
    const std::pair<const char*, const char*> answers[] = {{"authorization_pending", "authorization_pending"}, {"slow_down", "slow_down"}, {"authorization_declined", "cancelled"}, {"expired_token", "expired"}, {"invalid_client", "service"}};
    for (const auto& [error, expected] : answers) {
        http.on("POST", kTokenUrl, {FakeNet::reply(400, std::string(R"({"error":")") + error + "\"}")});
        CHECK(auth.finishSignIn("dev").error.code == expected);
    }
    http.on("POST", kTokenUrl, {FakeNet::unreachable()});
    CHECK(auth.finishSignIn("dev").error.code == "network");
    http.on("POST", kTokenUrl, {FakeNet::reply(200, "not json")});
    CHECK(auth.finishSignIn("dev").error.code == "bad_response");
    http.on("POST", kTokenUrl, {FakeNet::reply(200, R"({"access_token":"ms-access","refresh_token":"ms-refresh","expires_in":3600})")});
    const auto tokens = auth.finishSignIn("dev");
    CHECK(tokens.ok() && tokens->accessToken == "ms-access" && tokens->refreshToken == "ms-refresh");
    CHECK(http.last("POST", kTokenUrl).body == "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Adevice_code&client_id=our-id&device_code=dev");
}

void test_refresh() {
    FakeNet http;
    AuthService auth(http.ask(), "our-id");
    http.on("POST", kTokenUrl, {FakeNet::reply(200, R"({"access_token":"new-access","expires_in":3600})")});
    const auto kept = auth.refresh("old-refresh");  // Microsoft did not rotate the refresh token: the old one stays
    CHECK(kept.ok() && kept->accessToken == "new-access" && kept->refreshToken == "old-refresh");
    const std::string sent = http.last("POST", kTokenUrl).body;
    CHECK(sent.find("grant_type=refresh_token") != std::string::npos && sent.find("refresh_token=old-refresh") != std::string::npos && sent.find("client_id=our-id") != std::string::npos);
    http.on("POST", kTokenUrl, {FakeNet::reply(200, R"({"access_token":"a2","refresh_token":"rotated"})")});
    CHECK(auth.refresh("old-refresh")->refreshToken == "rotated");
    http.on("POST", kTokenUrl, {FakeNet::reply(400, R"({"error":"invalid_grant"})")});
    CHECK(auth.refresh("revoked").error.code == "invalid_grant");
    http.on("POST", kTokenUrl, {FakeNet::unreachable()});
    CHECK(auth.refresh("x").error.code == "network");
}

void test_minecraft_account() {
    {  // an owner with a profile, and exactly what is sent along the chain
        FakeNet http;
        serveXboxChain(http, true, true);
        AuthService auth(http.ask(), "client-id");
        const auto account = auth.gameAccount("ms-access");
        CHECK(account.ok() && account->ownsGame && account->hasProfile && account->name == "Steve" && account->uuid == "069a79f444e94726a5befca90e38aaf5" && account->accessToken == "mc-token");
        CHECK(!http.last("POST", kXblUrl).form);
        const json xbl = json::parse(http.last("POST", kXblUrl).body);
        CHECK(xbl["Properties"]["RpsTicket"] == "d=ms-access" && xbl["RelyingParty"] == "http://auth.xboxlive.com");
        const json xsts = json::parse(http.last("POST", kXstsUrl).body);
        CHECK(xsts["Properties"]["UserTokens"][0] == "xbl-token" && xsts["RelyingParty"] == "rp://api.minecraftservices.com/");
        CHECK(json::parse(http.last("POST", kMcLoginUrl).body)["identityToken"] == "XBL3.0 x=user-hash;xsts-token");
        CHECK(http.last("GET", kEntitlementsUrl).bearer == "mc-token");
    }
    {  // an account that owns nothing: not a failure, the UI explains it
        FakeNet http;
        serveXboxChain(http, false, false);
        const auto account = AuthService(http.ask(), "c").gameAccount("t");
        CHECK(account.ok() && !account->ownsGame && !account->hasProfile);
    }
    {  // owns the game (Game Pass shows only game_minecraft) but never chose a name
        FakeNet http;
        serveXboxChain(http, true, false);
        http.on("GET", kEntitlementsUrl, {FakeNet::reply(200, R"({"items":[{"name":"game_minecraft"}]})")});
        const auto account = AuthService(http.ask(), "c").gameAccount("t");
        CHECK(account.ok() && account->ownsGame && !account->hasProfile);
    }
    // what Xbox says when the account cannot be used
    const std::pair<long long, const char*> xerrors[] = {{2148916233LL, "xbox_no_account"}, {2148916235LL, "xbox_region"}, {2148916236LL, "xbox_adult"}, {2148916237LL, "xbox_adult"},
                                                         {2148916238LL, "xbox_child"}, {1234LL, "xbox_denied"}};
    for (const auto& [xerr, code] : xerrors) {
        FakeNet http;
        serveXboxChain(http, true, true);
        http.on("POST", kXstsUrl, {FakeNet::reply(401, "{\"Identity\":\"0\",\"XErr\":" + std::to_string(xerr) + "}")});
        CHECK(AuthService(http.ask(), "c").gameAccount("t").error.code == code);
    }
    {  // the platform vendor has not approved the application
        FakeNet http;
        serveXboxChain(http, true, true);
        http.on("POST", kMcLoginUrl, {FakeNet::reply(403, R"({"path":"/authentication/login_with_xbox","errorMessage":"Invalid app registration, see https://aka.ms/AppRegInfo for more information"})")});
        CHECK(AuthService(http.ask(), "c").gameAccount("t").error.code == "app_not_approved");
    }
    {  // services down / garbage
        FakeNet http;
        serveXboxChain(http, true, true);
        http.on("POST", kXblUrl, {FakeNet::unreachable()});
        CHECK(AuthService(http.ask(), "c").gameAccount("t").error.code == "network");
        http.on("POST", kXblUrl, {FakeNet::reply(200, R"({"Token":"x"})")});  // no user hash
        CHECK(AuthService(http.ask(), "c").gameAccount("t").error.code == "bad_response");
        serveXboxChain(http, true, true);
        http.on("GET", kProfileUrl, {FakeNet::reply(500, "{}")});
        CHECK(!AuthService(http.ask(), "c").gameAccount("t").ok());
    }
}

// The whole way with a thread, the folder and a clock: add accounts, start again, renew, choose, be taken back, remove.
void test_accounts() {
    const std::string kSteve = "069a79f444e94726a5befca90e38aaf5", kAlex = "853c80ef3c3749fdaa49938b674adae6";
    const fs::path dir = fs::temp_directory_path() / "falcon_sign_in_test", folder = dir / "accounts";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    FakeNet http;
    std::atomic<std::int64_t> clock{1'000'000};
    const auto open = [&] { return std::make_shared<Accounts>(folder, "our-id", http.ask(), [&] { return clock.load(); }); };
    const auto until = [](Accounts& a, Accounts::Phase phase) {
        for (int i = 0; i < 1000 && a.progress().phase != phase; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return a.progress().phase == phase;
    };
    const auto begin = [](Accounts& a) {  // (the last one may be at its end still)
        for (int i = 0; i < 300; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(10))) {
            if (a.begin()) return true;
        }
        return false;
    };
    serveXboxChain(http, true, true);
    http.on("POST", kDeviceUrl, {FakeNet::reply(200, R"({"device_code":"dev","user_code":"ABCD1234","verification_uri":"https://www.microsoft.com/link","expires_in":900,"interval":1})")});
    http.on("POST", kTokenUrl, {FakeNet::reply(400, R"({"error":"authorization_pending"})"), FakeNet::reply(200, R"({"access_token":"ms","refresh_token":"r1","expires_in":3600})")});
    {  // the builder adds two
        const auto a = open();
        CHECK(!a->current() && a->list().empty() && a->token().error.code == "no_account");
        CHECK(a->begin() && !a->begin());
        CHECK(until(*a, Accounts::Phase::Code) && a->progress().code == "ABCD1234" && a->progress().codeGoodUntil == clock + 900);
        CHECK(until(*a, Accounts::Phase::Done) && a->current() && a->current()->name == "Steve" && a->current()->accessToken.empty());
        http.on("GET", kProfileUrl, {FakeNet::reply(200, "{\"id\":\"" + kAlex + "\",\"name\":\"Alex\"}")});
        http.on("POST", kTokenUrl, {FakeNet::reply(200, R"({"access_token":"ms","refresh_token":"alex1"})")});
        CHECK(begin(*a) && until(*a, Accounts::Phase::Done) && a->list().size() == 2 && a->current()->name == "Alex");
    }
    {  // the game: a token is made at the first need, then kept, by this machine's clock
        const auto a = open();
        const auto who = a->list();
        CHECK(who.size() == 2 && who[0].name == "Alex" && who[1].name == "Steve" && a->current()->uuid == kAlex);
        const int asked = http.count("POST", kTokenUrl);
        CHECK(a->token().value == "mc-token" && a->token().value == "mc-token" && http.count("POST", kTokenUrl) == asked + 1);
        http.on("POST", kMcLoginUrl, {FakeNet::reply(200, R"({"access_token":"mc-token-2","expires_in":86400})")});
        clock += 86400;
        CHECK(a->token().value == "mc-token-2" && http.count("POST", kTokenUrl) == asked + 2);
        clock -= 200000;  // the clock was set back: renewed, to be sure
        CHECK(a->token().ok() && http.count("POST", kTokenUrl) == asked + 3);
        a->choose(kSteve);
        CHECK(a->current()->name == "Steve" && a->current()->refreshToken == "r1");
        // the refresh token is kept even when what follows fails, and the account stays
        http.on("POST", kTokenUrl, {FakeNet::reply(200, R"({"access_token":"ms3","refresh_token":"r3"})")});
        http.on("POST", kXblUrl, {FakeNet::unreachable()});
        CHECK(a->token().error.code == "network");
    }
    {
        auto a = open();
        CHECK(a->current() && a->current()->uuid == kSteve && a->current()->refreshToken == "r3");
        a->choose("");
        CHECK(!a->current() && !open()->current() && a->list().size() == 2);  // (nobody is a choice too, and is remembered)
        a->choose(kSteve);
        http.on("POST", kTokenUrl, {FakeNet::reply(400, R"({"error":"invalid_grant"})")});
        CHECK(a->token().error.code == "invalid_grant" && a->current());
        a->remove(kSteve);
        CHECK(!a->current() && a->list().size() == 1 && !fs::exists(folder / (kSteve + ".json")) && fs::exists(folder / (kAlex + ".json")) && !open()->current());
        fs::remove(folder / "playing.txt");
        CHECK(open()->current()->uuid == kAlex);  // (no choice made: the first one)
    }
    {  // given up while Microsoft waits: nothing is added, and it can begin again
        const auto a = open();
        http.on("POST", kTokenUrl, {FakeNet::reply(400, R"({"error":"authorization_pending"})")});
        CHECK(a->begin() && until(*a, Accounts::Phase::Code));
        a->cancel();
        CHECK(a->progress().phase == Accounts::Phase::Idle);
        CHECK(begin(*a) && until(*a, Accounts::Phase::Code) && a->list().size() == 1);
        a->cancel();
    }
    {  // an account without the game is told so
        serveXboxChain(http, false, false);
        http.on("POST", kTokenUrl, {FakeNet::reply(200, R"({"access_token":"ms","refresh_token":"r"})")});
        const auto a = open();
        CHECK(a->begin() && until(*a, Accounts::Phase::Failed) && a->progress().message.find("does not own") != std::string::npos && a->list().size() == 1);
    }
    std::ofstream(folder / "broken.json") << "{broken";
    std::ofstream(folder / "bad.json") << R"({"refreshToken":"r","id":"../../x","name":"X"})";
    CHECK(open()->list().size() == 1);
    fs::remove_all(dir, ec);
}

}  // namespace

int signInTests() {
    test_sign_in();
    test_refresh();
    test_minecraft_account();
    test_accounts();
    return g_failures;
}
