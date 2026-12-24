#include "falcon/platform/ownership.hpp"

#include "falcon/platform/http.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <string>

namespace falcon {

namespace {

std::string normalizedId(std::string id) {
    id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
    for (char& c : id) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return id;
}

}  // namespace

bool entitlementsListGame(const std::string& body) {
    const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (!j.is_object() || !j.contains("items") || !j["items"].is_array()) return false;
    for (const nlohmann::json& item : j["items"]) {
        if (!item.is_object() || !item.contains("name") || !item["name"].is_string()) continue;
        const std::string name = item["name"].get<std::string>();
        if (name == "game_minecraft" || name == "product_minecraft") return true;
    }
    return false;
}

bool profileMatches(const std::string& body, const std::string& uuid, const std::string& name, std::string& why) {
    const nlohmann::json j = nlohmann::json::parse(body, nullptr, false);
    if (!j.is_object() || !j.contains("id") || !j["id"].is_string()) {
        why = "The game sent no profile for this account";
        return false;
    }
    if (!uuid.empty() && normalizedId(j["id"].get<std::string>()) != normalizedId(uuid)) {
        why = "the account that is signed in is not the player Firecrest was started for";
        return false;
    }
    if (!name.empty() && j.contains("name") && j["name"].is_string() && j["name"].get<std::string>() != name) {
        why = "the name of the account does not match";
        return false;
    }
    return true;
}

OwnershipCheck verifyGameOwnership(const std::string& accessToken, const std::string& uuid, const std::string& name) {
    OwnershipCheck result;
    if (accessToken.empty()) {
        result.message = "Firecrest has to be started from the launcher: it needs the game account you are signed in with.";
        return result;
    }
    const auto expired = [](int status) { return status == 401 || status == 403; };
    const auto busy = [](int status) { return status == 429 || status >= 500; };
    const HttpAnswer entitlements = httpsRequestPatient("GET", "api.minecraftservices.com", "/entitlements/mcstore", accessToken);
    if (entitlements.status == 0) {
        result.message = "Firecrest could not reach the game's servers to check that you own the game (" + entitlements.error + "). Check your internet connection and start it again.";
        return result;
    }
    if (expired(entitlements.status)) {
        result.message = "Your game sign-in has expired. Start Firecrest from the launcher again.";
        return result;
    }
    if (busy(entitlements.status)) {  // (not an answer about the account: Falcon asked too often, or the reference game is busy)
        result.message = "Firecrest cannot check that you own the game right now: " + busyAnswerWords(entitlements) + ".";
        return result;
    }
    if (entitlements.status != 200 || !entitlementsListGame(entitlements.body)) {
        result.message = "This account does not own the game, so Firecrest cannot be played with it.";
        return result;
    }
    const HttpAnswer profile = httpsRequestPatient("GET", "api.minecraftservices.com", "/minecraft/profile", accessToken);
    if (profile.status == 0) {
        result.message = "Firecrest could not reach the game's servers to check your profile (" + profile.error + ").";
        return result;
    }
    if (busy(profile.status)) {
        result.message = "Firecrest cannot check your profile right now: " + busyAnswerWords(profile) + ".";
        return result;
    }
    if (profile.status != 200) {
        result.message = expired(profile.status) ? "Your game sign-in has expired. Start Firecrest from the launcher again."
                                                 : "This account has no game profile, so Firecrest cannot be played with it.";
        return result;
    }
    std::string why;
    if (!profileMatches(profile.body, uuid, name, why)) {
        result.message = "Firecrest cannot be played like this: " + why + ".";
        return result;
    }
    result.ok = true;
    return result;
}

}  // namespace falcon
