#pragma once

#include "falcon/assets/resource_manager.hpp"
#include "falcon/audio/audio_engine.hpp"
#include "falcon/audio/sound_registry.hpp"
#include "falcon/audio/sound_source.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/util/priority_pool.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

// The game's sound manager for a client with no world loaded: resolves sound events from
// sounds.json, applies the category / master volume sliders, and plays through the AudioEngine.
class SoundSystem {
public:
    SoundSystem(const ResourceManager& resources, AudioEngine& engine, const GameOptions& options,
                std::uint32_t seed);
    // The same with a registry that was already parsed (e.g. on another thread).
    SoundSystem(const ResourceManager& resources, AudioEngine& engine, const GameOptions& options,
                std::uint32_t seed, SoundRegistry registry);

    // SoundEngine.calculateVolume: clamp(instance volume) * clamp(category * master slider).
    [[nodiscard]] float calculateVolume(float instanceVolume, SoundSource source) const;

    // Plays a non-positional sound event ("relative", no attenuation). `volume` is the instance
    // volume (before the sound entry's own volume). Returns the voice id, 0 if silent/unknown.
    // `remoteMs` (remoteCue): not 0, it belongs to the Wii Remote, which rumbles that long and plays it if its speaker is on (0 is returned then).
    std::uint64_t play(const std::string& event, SoundSource source, float volume = 1.0f,
                       float pitch = 1.0f, bool loop = false, int remoteMs = 0);
    // A playing sound's instance volume changed (a loop fading in or out); the sliders apply as for play.
    void setVolume(std::uint64_t voice, float volume, SoundSource source) { engine_.setSoundVolume(voice, calculateVolume(volume, source)); }
    // The same for a sound of play's: with the volume of its own entry, as it was started.
    void setInstanceVolume(std::uint64_t voice, float volume) {
        for (const Playing& p : playing_) {
            if (p.voice == voice) return engine_.setSoundVolume(voice, calculateVolume(volume * p.entryVolume, p.source));
        }
    }
    void setPitch(std::uint64_t voice, float pitch) { engine_.setSoundPitch(voice, pitch); }
    void setPan(std::uint64_t voice, float pan, float behind = 0.0f) {
        engine_.setDirectional(options_.directionalAudio);
        engine_.setSoundPan(voice, pan, behind);
    }
    void stop(std::uint64_t voice) { engine_.stopSound(voice); }
    [[nodiscard]] bool active(std::uint64_t voice) const { return engine_.isSoundActive(voice); }
    // SoundManager.stop(sound, source) (/stopsound): the playing sounds of an event ("" any) in a source (none: any); music too when it
    // is the music source or any. Returns how many were stopped.
    int stopSounds(const std::string& event, std::optional<SoundSource> source);

    // AbstractWidget.playButtonClickSound: SimpleSoundInstance.forUI(ui.button.click, 1.0F),
    // which has the default UI volume of 0.25.
    void playButtonClick();
    // The console menus' own ("falcon:ui.focus", "falcon:ui.back", "falcon:ui.fail"): silent unless the player's card has them (Falcon Builder).
    void playMenuSound(const char* event);

    enum class MusicStatus { Started, StartedSilently, NotStarted };
    // Picks a track of `event` (e.g. "music.menu") and starts streaming it. The category gain
    // is applied live, so a track started at 0% volume plays silently until it is raised.
    MusicStatus startMusic(const std::string& event);
    void stopMusic();
    [[nodiscard]] bool musicActive() const { return engine_.musicPlaying(); }
    [[nodiscard]] const std::string& currentMusicTrack() const { return musicTrack_; }

    // A volume slider moved: re-applies live gains and, with no world loaded (always, here),
    // plays the category's preview sound (SoundPreviewHandler).
    void onVolumeChanged(SoundSource source, double newValue);

    [[nodiscard]] const SoundRegistry& registry() const { return registry_; }
    [[nodiscard]] AudioEngine& engine() { return engine_; }

    // Resource packs are about to change: `next` is the resource view that will replace the one
    // this system reads from. Adopts a new registry (if the packs changed sounds.json) and forgets
    // each decoded sound whose file the new packs change, so the next play loads the new one.
    // Sounds already playing finish as they are.
    void reloadResources(std::optional<SoundRegistry> registry, const ResourceManager& next);
    void letGo() { cache_.clear(), cacheBytes_ = 0; }  // the decoded sounds, for the room (what plays goes on)

    // Decoded sound effects are kept for the next play, up to this many bytes (64 MB; 4 MB with FALCON_LOW_MEM); past it the ones
    // played longest ago are let go. A sound bigger than a quarter of the budget is never kept, it is decoded again each time it
    // plays. Sounds marked "stream" (the long ambience loops: up to 18 MB each decoded) are never decoded whole or cached. Lowering the budget trims the cache at once.
    void setCacheBudget(std::size_t bytes);
    [[nodiscard]] std::size_t cacheBytes() const { return cacheBytes_; }

    // The event previewed when a category slider moves ("" for categories with no preview).
    [[nodiscard]] static const char* previewEvent(SoundSource source);

private:
    [[nodiscard]] std::shared_ptr<const PcmSound> loadSound(const std::string& name);
    [[nodiscard]] std::shared_ptr<const PcmSound> decode(const std::string& name) const;
    void keep(const std::string& name, const std::shared_ptr<const PcmSound>& sound);  // in the cache
    std::uint64_t playDecoded(const std::string& name, float gain, float rate, bool loop);
    void keepDecoded();  // what the decoder finished goes into the cache
    [[nodiscard]] bool roomAgain(const std::string& name);  // false: it had no room to decode a moment ago
    [[nodiscard]] std::unique_ptr<OggStream> openStream(const std::string& name) const;
    void refreshMusicGain();
    void preview(SoundSource source, float value);

    const ResourceManager& resources_;
    AudioEngine& engine_;
    const GameOptions& options_;
    SoundRegistry registry_;
    std::mt19937 rng_;
    void trimCache();
    struct CachedSound {
        std::shared_ptr<const PcmSound> sound;  // null: the file is missing or does not decode (kept so it is only tried once)
        std::size_t bytes = 0;
        std::uint64_t lastUse = 0;
    };
    std::unordered_map<std::string, CachedSound> cache_;
    std::size_t cacheBytes_ = 0;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> noRoomUntil_;  // sounds that had no room to decode: not tried again before then
    std::size_t cacheBudget_;
    std::uint64_t useClock_ = 0;

    std::string musicTrack_;
    float musicEntryVolume_ = 1.0f;

    struct Playing {
        std::uint64_t voice;
        std::string event;
        SoundSource source;
        float entryVolume = 1.0f;  // (sounds.json's, for that sound)
    };
    std::vector<std::uint64_t> streams_;  // the streamed voices play() started (FALCON_LOW_MEM caps them)
    std::vector<Playing> playing_;  // what play() started, pruned of finished ones as it goes (for stopSounds)

    std::uint64_t previewId_ = 0;
    SoundSource previewSource_ = SoundSource::Master;

    struct Decoded {
        std::string name;
        std::shared_ptr<const PcmSound> sound;
        bool noRoom = false;
    };
    std::mutex decodeMutex_;
    std::unordered_map<std::string, std::vector<std::uint64_t>> waiting_;  // the voices waiting for each sound being decoded (under decodeMutex_)
    std::vector<Decoded> decoded_;                                         // (under decodeMutex_)
    std::unique_ptr<PriorityPool> decoder_;  // (last: its thread uses the rest, and ends first)
};

}  // namespace falcon
