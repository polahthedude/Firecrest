#include "falcon/util/frame_parts.hpp"
#include "falcon/util/slow_part.hpp"
#include "falcon/audio/sound_system.hpp"

#include "falcon/platform/control_schemes.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <filesystem>
#include <new>

namespace falcon {
namespace {

constexpr float kButtonClickVolume = 0.25f;  // SimpleSoundInstance.forUI(event, pitch) default volume
constexpr float kPitchMin = 0.5f;            // SoundEngine.PITCH_MIN / PITCH_MAX
constexpr float kPitchMax = 2.0f;
constexpr std::size_t kCacheBudget = 64u * 1024u * 1024u;
#ifdef __3DS__
constexpr std::size_t kLowMemCacheBudget = 4u * 1024u * 1024u;  // (1 MB was full after three minutes and its sounds decoded again; the heap has 50 MB to spare)
#else
constexpr std::size_t kLowMemCacheBudget = 1u * 1024u * 1024u;  // FALCON_LOW_MEM (the Wii; 16-bit there: the sounds 2 MB of float held)
#endif

bool gamesOwn(const ResourceManager& resources, const ResourceLocation& loc) {  // no resource pack has a file of its own for it
    const auto packs = resources.packs();
    return std::none_of(packs.begin(), packs.end(), [&](const auto& p) { return p->contains(loc); });
}

}  // namespace

SoundSystem::SoundSystem(const ResourceManager& resources, AudioEngine& engine,
                         const GameOptions& options, std::uint32_t seed)
    : SoundSystem(resources, engine, options, seed, SoundRegistry::load(resources)) {}

SoundSystem::SoundSystem(const ResourceManager& resources, AudioEngine& engine,
                         const GameOptions& options, std::uint32_t seed, SoundRegistry registry)
    : resources_(resources),
      engine_(engine),
      options_(options),
      registry_(std::move(registry)),
      rng_(seed),
      cacheBudget_(std::getenv("FALCON_LOW_MEM") != nullptr ? kLowMemCacheBudget : kCacheBudget) {
    if (std::getenv("FALCON_LOW_MEM") != nullptr) decoder_ = std::make_unique<PriorityPool>(1, true, true);  // (now: in play the heap may have no room for a stack)
}

void SoundSystem::reloadResources(std::optional<SoundRegistry> registry, const ResourceManager& next) {
    if (decoder_) decoder_->waitIdle();  // (it reads the old view)
    keepDecoded();
    if (registry) registry_ = std::move(*registry);
    for (auto it = cache_.begin(); it != cache_.end();) {
        const ResourceLocation file("minecraft", "sounds/" + it->first + ".ogg");
        const bool changed = !it->second.sound || resources_.providers(file) != next.providers(file);
        if (changed) cacheBytes_ -= it->second.bytes;
        it = changed ? cache_.erase(it) : std::next(it);  // misses are forgotten too: they may exist now
    }
}

float SoundSystem::calculateVolume(float instanceVolume, SoundSource source) const {
    const float category = std::clamp(static_cast<float>(options_.finalVolume(source)), 0.0f, 1.0f);
    return std::clamp(instanceVolume, 0.0f, 1.0f) * category;
}

std::shared_ptr<const PcmSound> SoundSystem::loadSound(const std::string& name) {
    if (const auto it = cache_.find(name); it != cache_.end()) {
        it->second.lastUse = ++useClock_;
        return it->second.sound;
    }
    if (!roomAgain(name)) return nullptr;
    const FramePart part(FramePart::kSound);  // (read and decoded here, on the main thread)
    std::shared_ptr<const PcmSound> sound;
    try {
        sound = decode(name);
    } catch (const std::bad_alloc&) {
        // No room to decode it (the Wii, near its limit: lighting a portal ended the game here). The sound is skipped, not remembered
        // as missing, and the kept sounds are let go so the next one has room. It is not tried again for 30 s: in the Nether one
        // was asked for hundreds of times, each try emptying the cache for every other sound.
        cache_.clear();
        cacheBytes_ = 0;
        noRoomUntil_[name] = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        return nullptr;
    }
    keep(name, sound);
    return sound;
}

bool SoundSystem::roomAgain(const std::string& name) {
    const auto it = noRoomUntil_.find(name);
    if (it == noRoomUntil_.end()) return true;
    if (std::chrono::steady_clock::now() < it->second) return false;
    noRoomUntil_.erase(it);
    return true;
}

void SoundSystem::keep(const std::string& name, const std::shared_ptr<const PcmSound>& sound) {
    const std::size_t size = sound ? sound->samples.size() * sizeof(float) + sound->samples16.size() * sizeof(std::int16_t) : 0;
    if (size > cacheBudget_ / 4) return;  // too big to keep: decoded again next time
    cache_.emplace(name, CachedSound{sound, size, ++useClock_});  // cache misses too, so a missing file is only tried once
    cacheBytes_ += size;
    trimCache();
}

// (any thread) The file read and decoded; null when it is missing or does not decode.
std::shared_ptr<const PcmSound> SoundSystem::decode(const std::string& name) const {
    std::shared_ptr<const PcmSound> sound;
    auto bytes = resources_.readBytes(ResourceLocation("minecraft", "sounds/" + name + ".ogg"));
    if (bytes && std::getenv("FALCON_LOW_MEM") != nullptr) {
        // Decoded a piece at a time straight into 16-bit samples of the length the file gives: a whole decode to float wanted a
        // block twice the size and then a second one, which the Wii's heap in pieces often did not have.
        if (auto stream = OggStream::open(std::move(*bytes))) {
            PcmSound pcm;
            pcm.sampleRate = stream->sampleRate();
            pcm.channels = stream->channels();
            pcm.samples16.reserve(static_cast<std::size_t>(std::lround(stream->durationSeconds() * pcm.sampleRate)) * static_cast<std::size_t>(pcm.channels));
            float piece[1024 * 2];
            const int frames = 2048 / std::max(1, pcm.channels);
            while (const int got = stream->read(piece, frames)) {
                for (int i = 0; i < got * pcm.channels; ++i)
                    pcm.samples16.push_back(static_cast<std::int16_t>(std::lround(std::clamp(piece[i], -1.0f, 1.0f) * 32767.0f)));
            }
            if (!pcm.samples16.empty()) sound = std::make_shared<PcmSound>(std::move(pcm));
        }
    } else if (bytes) {
        if (auto decoded = decodeOgg(*bytes)) sound = std::make_shared<PcmSound>(std::move(*decoded));
    }
    return sound;
}

// (FALCON_LOW_MEM) A sound that is not decoded yet is decoded beside the game, and its voice waits for it: on the main thread one stopped the picture
// for 60 to 130 ms on the real Wii, several times a minute with mobs about. Another play of it meanwhile waits for the same one.
std::uint64_t SoundSystem::playDecoded(const std::string& name, float gain, float rate, bool loop) {
    const std::uint64_t voice = engine_.playLater(gain, rate, loop);
    if (voice == 0) return 0;
    {
        const std::lock_guard<std::mutex> lock(decodeMutex_);
        std::vector<std::uint64_t>& voices = waiting_[name];
        voices.push_back(voice);
        if (voices.size() > 1) return voice;
    }
    decoder_->submit(0.0f, [this, name] {
        std::shared_ptr<const PcmSound> sound;
        bool noRoom = false;
        try {
            sound = decode(name);
        } catch (const std::bad_alloc&) {
            noRoom = true;
        }
        const std::lock_guard<std::mutex> lock(decodeMutex_);
        for (const std::uint64_t v : waiting_[name]) engine_.giveSound(v, sound);
        waiting_.erase(name);
        decoded_.push_back({name, std::move(sound), noRoom});
    });
    return voice;
}

void SoundSystem::keepDecoded() {
    std::vector<Decoded> done;
    {
        const std::lock_guard<std::mutex> lock(decodeMutex_);
        done.swap(decoded_);
    }
    for (const Decoded& d : done) {
        if (d.noRoom) {  // (as in loadSound)
            cache_.clear();
            cacheBytes_ = 0;
            noRoomUntil_[d.name] = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        } else if (!cache_.contains(d.name)) {
            keep(d.name, d.sound);
        }
    }
}

void SoundSystem::setCacheBudget(std::size_t bytes) {
    cacheBudget_ = bytes;
    trimCache();
}

// Lets go of the sounds played longest ago until the cache fits its budget. A sound still playing is not cut off: its voice holds
// its own reference. ponytail: a linear scan per eviction; the cache holds a few hundred sounds at most, an LRU list if that grows.
void SoundSystem::trimCache() {
    while (cacheBytes_ > cacheBudget_) {
        auto oldest = cache_.end();
        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (it->second.bytes > 0 && (oldest == cache_.end() || it->second.lastUse < oldest->second.lastUse)) oldest = it;
        }
        if (oldest == cache_.end()) return;
        cacheBytes_ -= oldest->second.bytes;
        cache_.erase(oldest);
    }
}

std::uint64_t SoundSystem::play(const std::string& event, SoundSource source, float volume,
                                float pitch, bool loop, int remoteMs) {
    const SlowPart slow("sounds: play");
    keepDecoded();
    if (remoteMs > 0 && remoteRumble != nullptr) remoteRumble(remoteMs);  // (with the volume down too)
    auto picked = registry_.pick(event, rng_);
    if (!picked) return 0;
    // ponytail: two of the rain's eight sounds under FALCON_LOW_MEM. All eight are 1.5 MB decoded, more than the cache: each was decoded again
    // at every play (60 ms on the main thread, three times a second in the test Dolphin).
    if (std::getenv("FALCON_LOW_MEM") != nullptr && picked->name.starts_with("ambient/weather/rain"))
        picked->name.back() = static_cast<char>('1' + (picked->name.back() - '1') % 2);
    const float gain = calculateVolume(volume * picked->volume, source);
    if (gain <= 0.0f) return 0;  // silent sounds are not started
    const float rate = std::clamp(pitch * picked->pitch, kPitchMin, kPitchMax);
    std::uint64_t voice = 0;
    // FALCON_LOW_MEM: a long sound (the Nether's moods and additions, 200+ KB of file, several MB decoded) is streamed too: decoded whole
    // it did not fit in the Wii's memory in the Nether, and was skipped. ponytail: by file size (48 KB, ~1 MB decoded), looked up once a name;
    // and the conduit's by name: 4 s from a small file, 400 KB decoded, never kept in the cache and two or three going at once.
    // Beside the game a sound met for the first time is looked up there and played from its file, long or not: finding a file on a 3DS's card
    // may stand the game still for a fifth of a second.
    static std::unordered_map<std::string, bool> longSound;  // (under decodeMutex_)
    const auto isLong = [this](const std::string& name) {
        std::error_code ec;
        const auto size = std::filesystem::file_size(resources_.resolve(ResourceLocation("minecraft", "sounds/" + name + ".ogg")), ec);
        const bool result = !ec && (size > 48u * 1024u || name.starts_with("block/conduit/"));
        const std::lock_guard<std::mutex> lock(decodeMutex_);
        return longSound[name] = result;
    };
    bool streamIt = picked->stream, met = true;
    if (!streamIt && std::getenv("FALCON_LOW_MEM") != nullptr) {
        {
            const std::lock_guard<std::mutex> lock(decodeMutex_);
            const auto it = longSound.find(picked->name);
            met = it != longSound.end();
            streamIt = met && it->second;
        }
        if (!met && (!decoder_ || remoteMs != 0)) streamIt = isLong(picked->name), met = true;
    }
    if (!met) {
        voice = engine_.playLater(gain, rate, loop);
        if (voice != 0) {
            decoder_->submit(0.0f, [this, voice, isLong, name = picked->name] {
                (void)isLong(name);
                engine_.giveStream(voice, openStream(name));
            });
            streams_.push_back(voice);
        }
    } else if (streamIt) {  // "stream" (the ambience loops, music discs): decoded as it plays, from the file kept compressed (a few hundred KB)
        // FALCON_LOW_MEM: 4 at once at most, a loop always (each has a decoder of ~100 KB: the Nether's mobs had 16 going, 1.7 MB).
        std::erase_if(streams_, [this](std::uint64_t v) { return !engine_.isSoundActive(v); });
        if (loop || streams_.size() < 4 || std::getenv("FALCON_LOW_MEM") == nullptr) {
            if (decoder_) {  // (opened beside the game: finding a file's length and making its tables stood the Nether still for 0.6 to 1 s on a New 3DS, every few seconds)
                voice = engine_.playLater(gain, rate, loop);
                if (voice != 0) decoder_->submit(0.0f, [this, voice, name = picked->name] { engine_.giveStream(voice, openStream(name)); });
            } else if (auto stream = openStream(picked->name)) {
                voice = engine_.playSound(std::move(stream), gain, rate, loop);
            }
            if (voice != 0) streams_.push_back(voice);
        }
    } else if (decoder_ && remoteMs == 0 && !cache_.contains(picked->name) && roomAgain(picked->name)) {
        voice = playDecoded(picked->name, gain, rate, loop);
    } else if (const auto sound = loadSound(picked->name)) {
        if (remoteMs > 0 && remoteSpeaker != nullptr && remoteSpeaker(*sound, gain, rate)) return 0;
        voice = engine_.playSound(sound, gain, rate, loop);
    }
    std::erase_if(playing_, [this](const Playing& p) { return !engine_.isSoundActive(p.voice); });
    if (voice != 0) playing_.push_back({voice, event, source, picked->volume});
    return voice;
}

int SoundSystem::stopSounds(const std::string& event, std::optional<SoundSource> source) {
    int stopped = 0;
    std::erase_if(playing_, [&](const Playing& p) {
        if ((source && p.source != *source) || (!event.empty() && p.event != event)) return false;
        if (engine_.isSoundActive(p.voice)) ++stopped;
        engine_.stopSound(p.voice);
        return true;
    });
    if ((!source || *source == SoundSource::Music) && engine_.musicPlaying()) {  // (the track's event is not kept: any music event stops it)
        stopMusic();
        ++stopped;
    }
    return stopped;
}

// A sound decoded as it plays. Under FALCON_LOW_MEM it is read from its file as it goes (a track is 2 to 5 MB, too much to hold on the
// Wii) when no resource pack has its own; otherwise the file is read whole and kept compressed.
std::unique_ptr<OggStream> SoundSystem::openStream(const std::string& name) const {
    const ResourceLocation loc("minecraft", "sounds/" + name + ".ogg");
    if (std::getenv("FALCON_LOW_MEM") != nullptr && gamesOwn(resources_, loc)) {
        if (auto stream = OggStream::openFile(resources_.resolve(loc).string())) return stream;
    }
    try {  // (the whole file at once: a long loop or a track may find no room on the Wii; it is then not played, the game goes on)
        auto bytes = resources_.readBytes(loc);
        return bytes ? OggStream::open(std::move(*bytes)) : nullptr;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void SoundSystem::playMenuSound(const char* event) { play(event, SoundSource::Ui, kButtonClickVolume); }

void SoundSystem::playButtonClick() {
    play(registry_.find("falcon:ui.press") != nullptr ? "falcon:ui.press" : "ui.button.click", SoundSource::Ui, kButtonClickVolume, 1.0f, false, remoteCue("ui.button.click", true, false));
}

SoundSystem::MusicStatus SoundSystem::startMusic(const std::string& event) {
    const auto picked = registry_.pick(event, rng_);
    if (!picked) return MusicStatus::NotStarted;

    const float gain = calculateVolume(picked->volume, SoundSource::Music);
    if (decoder_) {  // (opened beside the game, as the long sounds are: 0.1 s and more of a frame on a New 3DS)
        const std::uint64_t ticket = engine_.playMusicLater(gain);
        decoder_->submit(0.0f, [this, ticket, name = picked->name] { engine_.giveMusic(ticket, openStream(name)); });
    } else {
        auto stream = openStream(picked->name);
        if (!stream) return MusicStatus::NotStarted;
        engine_.playMusic(std::move(stream), gain);
    }
    musicTrack_ = picked->name;
    musicEntryVolume_ = picked->volume;
    return gain > 0.0f ? MusicStatus::Started : MusicStatus::StartedSilently;
}

void SoundSystem::stopMusic() {
    engine_.stopMusic();
    musicTrack_.clear();
}

void SoundSystem::refreshMusicGain() {
    if (engine_.musicPlaying()) {
        engine_.setMusicVolume(calculateVolume(musicEntryVolume_, SoundSource::Music));
    }
}

const char* SoundSystem::previewEvent(SoundSource source) {
    switch (source) {
        case SoundSource::Records: return "block.note_block.guitar";
        case SoundSource::Weather: return "entity.lightning_bolt.thunder";
        case SoundSource::Blocks: return "block.grass.place";
        case SoundSource::Hostile: return "entity.zombie.ambient";
        case SoundSource::Neutral: return "entity.cow.ambient";
        case SoundSource::Players: return "entity.generic.eat";
        case SoundSource::Ambient: return "ambient.cave";
        case SoundSource::Ui: return "ui.button.click";
        default: return "";  // master, music and voice have no preview
    }
}

void SoundSystem::preview(SoundSource source, float value) {
    // SoundPreviewHandler.preview: moving to another category stops the running preview; a new
    // one only starts when none is playing.
    if (source != previewSource_ && previewId_ != 0) engine_.stopSound(previewId_);
    previewSource_ = source;
    if (previewId_ != 0 && engine_.isSoundActive(previewId_)) return;

    const std::string event = previewEvent(source);
    if (event.empty()) return;
    // The preview is a UI sound whose instance volume is the slider's new value.
    previewId_ = play(event, SoundSource::Ui, value, 1.0f);
}

void SoundSystem::onVolumeChanged(SoundSource source, double newValue) {
    if (source == SoundSource::Master || source == SoundSource::Music) refreshMusicGain();
    preview(source, static_cast<float>(newValue));
}

}  // namespace falcon
