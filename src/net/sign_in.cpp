#include "falcon/net/sign_in.hpp"

#include "falcon/util/log.hpp"
#include "falcon/util/replace_file.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string_view>
#include <vector>

namespace falcon::net {

using json = nlohmann::json;

namespace {

// Microsoft's sign-in for personal accounts ("consumers": the only ones Minecraft has), with a code the player types on Microsoft's page.
constexpr const char* kDeviceUrl = "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode";
constexpr const char* kTokenUrl = "https://login.microsoftonline.com/consumers/oauth2/v2.0/token";
constexpr const char* kScope = "XboxLive.signin offline_access";

constexpr const char* kXblUrl = "https://user.auth.xboxlive.com/user/authenticate";
constexpr const char* kXstsUrl = "https://xsts.auth.xboxlive.com/xsts/authorize";
constexpr const char* kLoginUrl = "https://api.minecraftservices.com/authentication/login_with_xbox";
constexpr const char* kEntitlementsUrl = "https://api.minecraftservices.com/entitlements/mcstore";
constexpr const char* kProfileUrl = "https://api.minecraftservices.com/minecraft/profile";

// "a=b&c=d" with the values percent-encoded.
std::string formEncode(const std::vector<std::pair<std::string, std::string>>& fields) {
    std::string out;
    const auto put = [&](const std::string& text) {
        for (const char c : text) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || std::string_view("-_.~").find(c) != std::string_view::npos) out += c;
            else out += '%', out += "0123456789ABCDEF"[static_cast<unsigned char>(c) >> 4], out += "0123456789ABCDEF"[c & 15];
        }
    };
    for (const auto& [key, value] : fields) {
        if (!out.empty()) out += '&';
        put(key), out += '=', put(value);
    }
    return out;
}

bool accepted(const HttpAnswer& r) { return r.status >= 200 && r.status < 300; }

json parseJson(const std::string& text) { return json::parse(text, nullptr, /*allow_exceptions=*/false); }

std::string stringOf(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

int intOf(const json& j, const char* key, int fallback) {
    const auto it = j.find(key);
    return it != j.end() && it->is_number() ? it->get<int>() : fallback;
}

// Microsoft saying no: its error's name, and what it says about it (without the numbers for its own logs).
SignInError refused(const HttpAnswer& r) {
    const json j = parseJson(r.body);
    const std::string error = j.is_object() ? stringOf(j, "error") : std::string(), detail = j.is_object() ? stringOf(j, "error_description") : std::string();
    return SignInError{"service", "Microsoft did not accept the sign-in (" + (error.empty() ? "status " + std::to_string(r.status) : error) + ")" + (detail.empty() ? "." : ": " + detail.substr(0, std::min<std::size_t>(200, std::min(detail.find_first_of("\r\n"), detail.find(" Trace ID")))))};
}

SignInError networkError(const HttpAnswer& r, const char* what) {
    if (r.status == 0) return SignInError{"network", std::string("Could not reach ") + what + ": " + r.error};
    return SignInError{"service", std::string(what) + " answered with an error (" + std::to_string(r.status) + ")"};
}

SignInResult<MicrosoftTokens> parseTokens(const HttpAnswer& r) {
    const json j = parseJson(r.body);
    if (j.is_discarded() || !j.is_object()) return SignInResult<MicrosoftTokens>::fail("bad_response", "Microsoft's answer was not understood.");
    MicrosoftTokens t;
    t.accessToken = stringOf(j, "access_token");
    t.refreshToken = stringOf(j, "refresh_token");
    if (t.accessToken.empty()) return SignInResult<MicrosoftTokens>::fail("bad_response", "Microsoft's answer had no access token.");
    return SignInResult<MicrosoftTokens>::success(std::move(t));
}

}  // namespace

SignInResult<DeviceCode> AuthService::startSignIn() const {
    using R = SignInResult<DeviceCode>;
    if (!configured()) return R::fail("not_configured", "This build has no Microsoft application of its own yet, so it cannot sign anyone in.");
    const HttpAnswer r = ask_("POST", kDeviceUrl, {}, formEncode({{"client_id", clientId_}, {"scope", kScope}}), true);
    if (r.status == 0) return R::fail(networkError(r, "Microsoft"));
    if (!accepted(r)) return R::fail(refused(r));
    const json j = parseJson(r.body);
    DeviceCode code;
    if (j.is_object()) code = {stringOf(j, "device_code"), stringOf(j, "user_code"), stringOf(j, "verification_uri"), intOf(j, "expires_in", 900), std::max(1, intOf(j, "interval", 5))};
    if (code.deviceCode.empty() || code.userCode.empty() || code.url.rfind("https://", 0) != 0) return R::fail("bad_response", "Microsoft's answer was not understood.");
    return R::success(std::move(code));
}

SignInResult<MicrosoftTokens> AuthService::finishSignIn(const std::string& deviceCode) const {
    using R = SignInResult<MicrosoftTokens>;
    const HttpAnswer r = ask_("POST", kTokenUrl, {}, formEncode({{"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}, {"client_id", clientId_}, {"device_code", deviceCode}}), true);
    if (r.status == 0) return R::fail(networkError(r, "Microsoft"));
    if (accepted(r)) return parseTokens(r);
    const json j = parseJson(r.body);
    const std::string error = j.is_object() ? stringOf(j, "error") : std::string();
    if (error == "authorization_pending" || error == "slow_down") return R::fail(error, "");
    if (error == "authorization_declined" || error == "access_denied") return R::fail("cancelled", "Cancelled.");
    if (error == "expired_token") return R::fail("expired", "The code ran out. Sign in again for a new one.");
    return R::fail(refused(r));
}

SignInResult<MicrosoftTokens> AuthService::refresh(const std::string& refreshToken) const {
    if (!configured()) return SignInResult<MicrosoftTokens>::fail("not_configured", "No Microsoft application id.");
    const HttpAnswer r = ask_("POST", kTokenUrl, {}, formEncode({{"grant_type", "refresh_token"}, {"client_id", clientId_}, {"refresh_token", refreshToken}, {"scope", kScope}}), true);
    if (r.status == 0) return SignInResult<MicrosoftTokens>::fail(networkError(r, "Microsoft"));
    if (!accepted(r)) {
        const json j = parseJson(r.body);
        const std::string error = j.is_object() ? stringOf(j, "error") : std::string();
        if (error == "invalid_grant" || error == "interaction_required") return SignInResult<MicrosoftTokens>::fail("invalid_grant", "This account's sign-in has expired. Add the account again with Firecrest Builder.");
        return SignInResult<MicrosoftTokens>::fail("service", "Microsoft refused to renew the sign-in (" + std::to_string(r.status) + ").");
    }
    auto tokens = parseTokens(r);
    if (tokens.ok() && tokens->refreshToken.empty()) tokens->refreshToken = refreshToken;  // (kept if Microsoft does not rotate it)
    return tokens;
}

SignInError AuthService::describeXstsError(long long xerr) {
    switch (xerr) {
        case 2148916233LL: return {"xbox_no_account", "This Microsoft account has no Xbox profile yet. Sign in once at xbox.com to create one, then try again."};
        case 2148916235LL: return {"xbox_region", "Xbox Live is not available in this account's country or region."};
        case 2148916236LL:
        case 2148916237LL: return {"xbox_adult", "This account needs adult verification on the Xbox site before it can be used."};
        case 2148916238LL: return {"xbox_child", "This is a child account. An adult has to add it to a Microsoft family before it can play online."};
        default: return {"xbox_denied", "Xbox Live refused this account (error " + std::to_string(xerr) + ")."};
    }
}

SignInResult<GameAccount> AuthService::gameAccount(const std::string& microsoftAccessToken) const {
    using R = SignInResult<GameAccount>;
    // Xbox Live user token ("d=": the token of an application of one's own).
    const json xblBody = {{"Properties", {{"AuthMethod", "RPS"}, {"SiteName", "user.auth.xboxlive.com"}, {"RpsTicket", "d=" + microsoftAccessToken}}},
                          {"RelyingParty", "http://auth.xboxlive.com"},
                          {"TokenType", "JWT"}};
    const HttpAnswer xbl = ask_("POST", kXblUrl, {}, xblBody.dump(), false);
    if (!accepted(xbl)) return R::fail(networkError(xbl, "Xbox Live"));
    const json xblJson = parseJson(xbl.body);
    const std::string xblToken = xblJson.is_object() ? stringOf(xblJson, "Token") : std::string();
    std::string userHash;
    if (xblJson.is_object() && xblJson.contains("DisplayClaims") && xblJson["DisplayClaims"].contains("xui") && xblJson["DisplayClaims"]["xui"].is_array() &&
        !xblJson["DisplayClaims"]["xui"].empty()) {
        userHash = stringOf(xblJson["DisplayClaims"]["xui"][0], "uhs");
    }
    if (xblToken.empty() || userHash.empty()) return R::fail("bad_response", "Xbox Live's answer was not understood.");

    // XSTS token for the reference game service.
    const json xstsBody = {{"Properties", {{"SandboxId", "RETAIL"}, {"UserTokens", json::array({xblToken})}}},
                           {"RelyingParty", "rp://api.minecraftservices.com/"},
                           {"TokenType", "JWT"}};
    const HttpAnswer xsts = ask_("POST", kXstsUrl, {}, xstsBody.dump(), false);
    if (!accepted(xsts)) {
        const json j = parseJson(xsts.body);
        if (xsts.status == 401 && j.is_object() && j.contains("XErr") && j["XErr"].is_number_integer()) return R::fail(describeXstsError(j["XErr"].get<long long>()));
        return R::fail(networkError(xsts, "Xbox Live"));
    }
    const json xstsJson = parseJson(xsts.body);
    const std::string xstsToken = xstsJson.is_object() ? stringOf(xstsJson, "Token") : std::string();
    if (xstsToken.empty()) return R::fail("bad_response", "Xbox Live's answer was not understood.");

    // The game access token.
    const json mcBody = {{"identityToken", "XBL3.0 x=" + userHash + ";" + xstsToken}};
    const HttpAnswer mc = ask_("POST", kLoginUrl, {}, mcBody.dump(), false);
    if (!accepted(mc)) {
        const json j = parseJson(mc.body);
        const std::string detail = j.is_object() ? stringOf(j, "errorMessage") + stringOf(j, "error") : std::string();
        if (mc.status == 403 && detail.find("app registration") != std::string::npos) {
            return R::fail("app_not_approved", "You are signed in, but Mojang has not approved this program for Minecraft accounts yet (https://aka.ms/mce-reviewappid).");
        }
        return R::fail(networkError(mc, "the game service"));
    }
    const json mcJson = parseJson(mc.body);
    GameAccount account;
    account.accessToken = mcJson.is_object() ? stringOf(mcJson, "access_token") : std::string();
    account.expiresInSeconds = mcJson.is_object() ? intOf(mcJson, "expires_in", 86400) : 86400;
    if (account.accessToken.empty()) return R::fail("bad_response", "The game service's answer was not understood.");

    // What the account owns.
    const HttpAnswer ent = ask_("GET", kEntitlementsUrl, account.accessToken, {}, false);
    if (!accepted(ent)) return R::fail(networkError(ent, "the game service"));
    const json entJson = parseJson(ent.body);
    if (entJson.is_object() && entJson.contains("items") && entJson["items"].is_array()) {
        for (const json& item : entJson["items"]) {
            const std::string name = item.is_object() ? stringOf(item, "name") : std::string();
            if (name == "game_minecraft" || name == "product_minecraft") account.ownsGame = true;
        }
    }

    // The profile (a name, an id and the skins). Accounts that own the game but never chose a name have none (404).
    const HttpAnswer profile = ask_("GET", kProfileUrl, account.accessToken, {}, false);
    if (accepted(profile)) {
        const json pj = parseJson(profile.body);
        if (pj.is_object()) {
            account.uuid = stringOf(pj, "id");
            account.name = stringOf(pj, "name");
            account.hasProfile = !account.uuid.empty() && !account.name.empty();
        }
    } else if (profile.status != 404) {
        return R::fail(networkError(profile, "the game service"));
    }
    return R::success(std::move(account));
}

std::string signInClientId() {
    const char* id = std::getenv("FALCON_MS_CLIENT_ID");
    return id != nullptr ? id : kClientId;
}

HttpAnswer askSystem(const std::string& method, const std::string& url, const std::string& bearer, const std::string& body, bool form) {
    const std::size_t host = std::string_view("https://").size(), path = url.find('/', host);
    return httpsRequestPatient(method, url.substr(host, path - host), url.substr(path), bearer, body, 8, form ? "application/x-www-form-urlencoded" : "application/json");
}

namespace {
constexpr const char* kChoiceFile = "playing.txt";  // the uuid of who plays, or "nobody"

bool isId(const std::string& uuid) {  // (32 hex digits: it becomes a file's name)
    return uuid.size() == 32 && uuid.find_first_not_of("0123456789abcdef") == std::string::npos;
}

std::optional<KeptAccount> readAccount(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    const json j = in ? json::parse(in, nullptr, false) : json();
    if (!j.is_object()) return std::nullopt;
    KeptAccount a{stringOf(j, "refreshToken"), stringOf(j, "accessToken"), stringOf(j, "id"), stringOf(j, "name")};
    const auto seconds = [&](const char* key) { return j.contains(key) && j[key].is_number_integer() ? j[key].get<std::int64_t>() : std::int64_t{0}; };
    a.madeAt = seconds("madeAt"), a.goodUntil = seconds("goodUntil");
    if (a.refreshToken.empty() || !isId(a.uuid) || a.name.empty()) return std::nullopt;
    return a;
}

// The whole file or the one before it: a card may be pulled out at any time.
bool writeWhole(const std::filesystem::path& file, const std::string& text) {
    std::filesystem::path fresh = file;
    fresh += ".new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out.good()) return false;
    }
    std::error_code ec;
    replaceFile(fresh, file, ec);
    return !ec;
}

void sortByName(std::vector<KeptAccount>& accounts) {
    std::sort(accounts.begin(), accounts.end(), [](const KeptAccount& a, const KeptAccount& b) { return a.name < b.name; });
}
}  // namespace

Accounts::Accounts(std::filesystem::path folder, std::string clientId, SignInAsk ask, std::function<std::int64_t()> now)
    : folder_(std::move(folder)), service_(std::move(ask), std::move(clientId)), now_(now ? std::move(now) : [] { return static_cast<std::int64_t>(std::time(nullptr)); }) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".json") continue;
        if (auto a = readAccount(it->path())) accounts_.push_back(std::move(*a));
    }
    sortByName(accounts_);
    std::ifstream in(folder_ / kChoiceFile);
    std::getline(in, chosen_);
    if (!chosen_.empty() && chosen_.back() == '\r') chosen_.pop_back();
    if (chosen_ == "nobody") chosen_.clear();
    else if (std::none_of(accounts_.begin(), accounts_.end(), [&](const KeptAccount& a) { return a.uuid == chosen_; })) chosen_ = accounts_.empty() ? "" : accounts_.front().uuid;
}

Accounts::~Accounts() {
    if (!thread_.joinable()) return;
    if (thread_.get_id() == std::this_thread::get_id()) thread_.detach();  // (it was the last to hold this)
    else thread_.join();                                                   // (at its end already: while it works, it holds this)
}

std::vector<Accounts::Who> Accounts::list() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Who> out;
    for (const KeptAccount& a : accounts_) out.push_back({a.uuid, a.name});
    return out;
}

std::optional<KeptAccount> Accounts::current() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (const KeptAccount& a : accounts_) {
        if (a.uuid == chosen_) return a;
    }
    return std::nullopt;
}

void Accounts::saveChoice() const {
    if (!writeWhole(folder_ / kChoiceFile, (chosen_.empty() ? "nobody" : chosen_) + "\n")) falcon::log::line("accounts: who plays could not be saved\n");
}

void Accounts::choose(const std::string& uuid) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (chosen_ == uuid) return;
    chosen_ = uuid;
    saveChoice();
}

void Accounts::remove(const std::string& uuid) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (std::erase_if(accounts_, [&](const KeptAccount& a) { return a.uuid == uuid; }) == 0) return;
    std::error_code ec;
    std::filesystem::remove(folder_ / (uuid + ".json"), ec);
    if (ec) falcon::log::line("accounts: a file could not be deleted\n");
    if (chosen_ == uuid) chosen_.clear(), saveChoice();
}

bool Accounts::save(const KeptAccount& a, bool renewed) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto known = std::find_if(accounts_.begin(), accounts_.end(), [&](const KeptAccount& b) { return b.uuid == a.uuid; });
    if (renewed && known == accounts_.end()) return false;  // (removed meanwhile)
    const json j = {{"refreshToken", a.refreshToken}, {"accessToken", a.accessToken}, {"id", a.uuid}, {"name", a.name}, {"madeAt", a.madeAt}, {"goodUntil", a.goodUntil}};
    std::error_code ec;
    std::filesystem::create_directories(folder_, ec);
    const bool written = writeWhole(folder_ / (a.uuid + ".json"), j.dump());
    if (!written) falcon::log::line("accounts: one could not be saved\n");
    if (!written && !renewed) return false;
    if (known != accounts_.end()) *known = a;
    else accounts_.push_back(a);
    sortByName(accounts_);
    if (!renewed) chosen_ = a.uuid, saveChoice();  // (the one just added plays)
    return true;
}

SignInResult<KeptAccount> Accounts::finish(const MicrosoftTokens& tokens) {
    using R = SignInResult<KeptAccount>;
    const auto got = service_.gameAccount(tokens.accessToken);
    if (!got.ok()) return R::fail(got.error);
    if (!got->ownsGame) return R::fail("not_owned", "This account does not own Minecraft: Java Edition.");
    if (!isId(got->uuid) && got->hasProfile) return R::fail("bad_response", "The game service's answer was not understood.");
    if (!got->hasProfile) return R::fail("no_profile", "This account has no player name yet. Choose one at minecraft.net, then sign in again.");
    const std::int64_t made = now_();
    return R::success({tokens.refreshToken, got->accessToken, got->uuid, got->name, made, made + got->expiresInSeconds});
}

// (a clock from before the token was made was set back: whether the token is still good cannot be told)
bool Accounts::good(const KeptAccount& a) const { return !a.accessToken.empty() && now_() >= a.madeAt && now_() < a.goodUntil - 300; }

SignInResult<std::string> Accounts::token() {
    using R = SignInResult<std::string>;
    const std::lock_guard<std::mutex> one(renewing_);
    auto kept = current();
    if (!kept) return R::fail("no_account", "No account is chosen.");
    if (good(*kept)) return R::success(kept->accessToken);
    const auto tokens = service_.refresh(kept->refreshToken);
    if (!tokens.ok()) return R::fail(tokens.error);
    kept->refreshToken = tokens->refreshToken, kept->goodUntil = 0;  // (kept at once: Microsoft may take the old one back, and what follows can fail)
    if (!save(*kept, true)) return R::fail("no_account", "No account is chosen.");
    const auto fresh = finish(*tokens.value);
    if (!fresh.ok()) return R::fail(fresh.error);
    if (!save(*fresh.value, true)) return R::fail("no_account", "No account is chosen.");
    falcon::log::line("sign-in: renewed\n");
    return R::success(fresh->accessToken);
}

// `work` on the thread (nothing runs on it now).
void Accounts::start(std::function<void()> work) {
    if (thread_.joinable()) thread_.join();
    running_ = true;
    try {
        thread_ = std::thread([self = shared_from_this(), work = std::move(work)] {
            try {
                work();
            } catch (const std::exception&) {  // (out of memory, on the Wii)
                self->report({Phase::Failed, {}, {}, "There was not enough memory to sign in."});
            }
            self->running_ = false;
        });
    } catch (const std::exception&) {
        running_ = false;
        report({Phase::Failed, {}, {}, "The sign-in could not start."});
    }
}

bool Accounts::begin() {
    if (running_) return false;
    cancelled_ = false;
    report({Phase::Asking});
    start([this] { run(); });
    return true;
}

void Accounts::renewSoon() {
    const auto kept = current();
    if (running_ || !kept || good(*kept)) return;
    cancelled_ = true;  // (nothing of this shows on the screen)
    start([this] {
        if (const auto r = token(); !r.ok()) falcon::log::line("sign-in: not renewed (%s)\n", r.error.code.c_str());
    });
}

void Accounts::cancel() {
    cancelled_ = true;
    const std::lock_guard<std::mutex> lock(mutex_);
    progress_ = {};
}

Accounts::Progress Accounts::progress() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return progress_;
}

void Accounts::report(Progress p) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (!cancelled_) progress_ = std::move(p);
}

void Accounts::run() {
    const auto failed = [&](const SignInError& e) {
        falcon::log::line("sign-in: failed (%s): %s\n", e.code.c_str(), e.message.c_str());
        report({Phase::Failed, {}, {}, e.message});
    };
    const auto code = service_.startSignIn();
    if (!code.ok()) return failed(code.error);
    const std::int64_t until = now_() + code->expiresInSeconds;
    report({Phase::Code, code->userCode, code->url, {}, until});
    int wait = code->intervalSeconds, misses = 0;
    for (;;) {
        for (int i = 0; i < wait * 10 && !cancelled_; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (cancelled_) return;
        const auto tokens = service_.finishSignIn(code->deviceCode);
        if (cancelled_) return;
        if (tokens.ok()) {
            report({Phase::Checking});
            const auto account = finish(*tokens.value);
            if (cancelled_) return;
            if (!account.ok()) return failed(account.error);
            KeptAccount kept = *account.value;
            kept.accessToken.clear(), kept.madeAt = kept.goodUntil = 0;
            if (!save(kept, false)) return failed({"card", "The account could not be written. Is the card locked, or full?"});
            falcon::log::line("sign-in: done\n");
            return report({Phase::Done});
        }
        if (now_() >= until) return failed({"expired", "The code ran out. Sign in again for a new one."});
        if (tokens.error.code == "slow_down") wait += 5;
        else if (tokens.error.code == "network" && ++misses < 5) continue;  // (a Wi-Fi that dropped for a moment)
        else if (tokens.error.code != "authorization_pending") return failed(tokens.error);
        else misses = 0;
    }
}

}  // namespace falcon::net
