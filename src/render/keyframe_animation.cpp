#include "falcon/render/keyframe_animation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <string_view>

namespace falcon {
namespace {

// Mth.catmullrom
float catmullRom(float t, float a, float b, float c, float d) {
    return 0.5f * (2.0f * b + (c - a) * t + (2.0f * a - 5.0f * b + 4.0f * c - d) * t * t + (3.0f * b - a - 3.0f * c + d) * t * t * t);
}

}  // namespace

#define X(name, key) KeyframeAnimation name;
FALCON_KEYFRAME_ANIMATIONS(X)
#undef X

bool loadKeyframeAnimations(const std::filesystem::path& dir) {
    struct Wanted {
        const char* key;
        KeyframeAnimation* into;
    };
    static const Wanted wanted[] = {
#define X(name, key) {key, &name},
        FALCON_KEYFRAME_ANIMATIONS(X)
#undef X
    };
    static std::filesystem::path loadedFrom;
    static bool complete = false;
    if (complete && loadedFrom == dir) return true;
    for (const Wanted& w : wanted) *w.into = {};
    std::ifstream in(dir / "keyframe-animations.txt", std::ios::binary);
    KeyframeAnimation* into = nullptr;
    std::size_t found = 0;
    for (std::string line; std::getline(in, line);) {
        const std::size_t space = line.find(' ');
        if (space == std::string::npos) continue;
        const char* at = line.c_str() + space;
        char* next = nullptr;
        if (line[0] == '@') {  // "@WardenAnimation.WARDEN_DIG 5 0": its seconds, and whether it loops
            into = nullptr;
            for (const Wanted& w : wanted) {
                if (line.compare(1, space - 1, w.key) == 0) into = w.into;
            }
            if (into == nullptr) continue;
            ++found;
            into->length = std::strtof(at, &next);
            into->looping = std::strtol(next, nullptr, 10) != 0;
        } else if (into != nullptr) {  // "body R 0 0 0 0 l 0.5 0 -22.5 0 c": a part's rotation, position or scale, and its keyframes
            KeyframeChannel channel{line.substr(0, space), at[1], {}};
            channel.keys.reserve(static_cast<std::size_t>(std::count(line.begin(), line.end(), ' ') - 1) / 5);
            for (at += 2; *at != '\0' && *at != '\r';) {
                float v[4];
                for (float& f : v) f = std::strtof(at, &next), at = next;
                while (*at == ' ') ++at;
                if (*at != 'c' && *at != 'l') break;  // (not a keyframe: a damaged line)
                channel.keys.push_back({v[0], v[1], v[2], v[3], *at++ == 'c'});
            }
            into->channels.push_back(std::move(channel));
        }
    }
    loadedFrom = dir;
    return complete = found == std::size(wanted);
}

void applyKeyframes(EntityPart& model, const KeyframeAnimation& animation, float seconds, float scale) {
    // (AnimationDefinition / KeyframeAnimations.getElapsedSeconds: a looping one wraps; else it holds at its last frame)
    const float t = animation.looping && animation.length > 0.0f ? std::fmod(seconds, animation.length) : seconds;
    constexpr float kRadians = 3.14159265358979f / 180.0f;
    for (const KeyframeChannel& channel : animation.channels) {
        EntityPart* part = model.findDeep(channel.part);
        const std::vector<Keyframe>& k = channel.keys;
        if (part == nullptr || k.empty()) continue;
        // the keyframes on either side: the first one at or after t, and the one before it
        const int n = static_cast<int>(k.size());
        int after = n;
        for (int i = 0; i < n; ++i) {
            if (t <= k[static_cast<std::size_t>(i)].time) {
                after = i;
                break;
            }
        }
        const int a = std::max(0, after - 1), b = std::min(n - 1, a + 1);
        const float span = k[static_cast<std::size_t>(b)].time - k[static_cast<std::size_t>(a)].time;
        const float alpha = b != a && span > 0.0f ? std::clamp((t - k[static_cast<std::size_t>(a)].time) / span, 0.0f, 1.0f) : 0.0f;
        float v[3];
        const Keyframe& ka = k[static_cast<std::size_t>(a)];
        const Keyframe& kb = k[static_cast<std::size_t>(b)];
        const float va[3] = {ka.x, ka.y, ka.z}, vb[3] = {kb.x, kb.y, kb.z};
        if (kb.catmullRom) {  // (the interpolation is the later keyframe's)
            const Keyframe& k0 = k[static_cast<std::size_t>(std::max(0, a - 1))];
            const Keyframe& k3 = k[static_cast<std::size_t>(std::min(n - 1, b + 1))];
            const float v0[3] = {k0.x, k0.y, k0.z}, v3[3] = {k3.x, k3.y, k3.z};
            for (int i = 0; i < 3; ++i) v[i] = catmullRom(alpha, v0[i], va[i], vb[i], v3[i]);
        } else {
            for (int i = 0; i < 3; ++i) v[i] = va[i] + (vb[i] - va[i]) * alpha;
        }
        if (channel.target == 'S') {
            for (float& c : v) c = 1.0f + (c - 1.0f) * scale;
        } else {
            for (float& c : v) c *= scale;
        }
        if (channel.target == 'R') {  // (degreeVec: degrees to radians)
            for (int i = 0; i < 3; ++i) part->rotation[static_cast<std::size_t>(i)] += v[i] * kRadians;
        } else if (channel.target == 'P') {  // (posVec: (x, -y, z), offsetPos)
            part->offset[0] += v[0];
            part->offset[1] -= v[1];
            part->offset[2] += v[2];
        } else {  // (scaleVec: (x - 1, y - 1, z - 1), offsetScale)
            for (int i = 0; i < 3; ++i) part->scale[static_cast<std::size_t>(i)] += v[i] - 1.0f;
        }
    }
}

}  // namespace falcon
