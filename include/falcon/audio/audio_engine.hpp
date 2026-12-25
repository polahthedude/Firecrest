#pragma once

#include "falcon/audio/ogg.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct ma_device;  // miniaudio

namespace falcon {

// One audio output the player can pick in Music & Sounds.
struct AudioDevice {
    std::string name;  // as the OS shows it; also what GameOptions::audioDevice stores
    bool isDefault = false;

    bool operator==(const AudioDevice&) const = default;
};

// Software mixer plus an output device. Sound effects are fully decoded PcmSounds played as
// independent voices (linear resampling for pitch); a voice can instead be an Ogg stream decoded a
// few chunks ahead as it plays (the long loops, music discs); music is a single streamed Ogg track.
// Volumes passed in are final gains (0..1); the sound system applies categories and master.
//
// In Offline mode there is no device: tests call render() themselves.
class AudioEngine {
public:
    // Device opens the output now; Offline has no device (tests, muted runs); Deferred has none yet:
    // the first selectDevice() call opens it on the background thread, so start-up does not wait for
    // the OS audio stack (everything is a harmless no-op until it is open).
    enum class Mode { Device, Offline, Deferred };

    explicit AudioEngine(Mode mode = Mode::Device, int offlineSampleRate = 48000);
    ~AudioEngine();
    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // False when no audio device could be opened; every call is then a harmless no-op.
    [[nodiscard]] bool available() const { return available_.load(); }
    [[nodiscard]] int sampleRate() const { return sampleRate_.load(); }
    // The device that is actually playing, and the last device error (both by value: they can be
    // changed by the background thread that switches devices).
    [[nodiscard]] std::string deviceName() const;
    [[nodiscard]] std::string error() const;

    // ---- output devices -------------------------------------------------------------------
    // Asking the OS for its devices and opening one can take a moment, so both happen on a
    // background thread and none of these calls ever waits for it.
    //
    // refreshDevices() starts gathering the list; devices() returns the newest list finished so
    // far (empty until the first refresh completes) and deviceListVersion() changes whenever that
    // list does, so a screen can notice new results cheaply.
    void refreshDevices();
    [[nodiscard]] std::vector<AudioDevice> devices() const;
    [[nodiscard]] unsigned deviceListVersion() const { return deviceListVersion_.load(); }
    // Moves playback to the device called `name` ("" = the system default). Returns immediately;
    // playing sounds carry over. If the device cannot be opened the current one keeps playing; a
    // name that is no longer plugged in falls back to the system default.
    void selectDevice(const std::string& name);
    // Replaces the device list (for tests; a later refreshDevices() replaces it again).
    void setDevicesForTest(std::vector<AudioDevice> devices);

    // Starts a one-shot sound. `pitch` scales playback speed (1 = original). Returns an id for
    // stopSound()/isSoundActive(), or 0 if nothing was started.
    // `loop`: it starts over when it ends, until stopped (the ambience loops).
    std::uint64_t playSound(std::shared_ptr<const PcmSound> sound, float volume, float pitch = 1.0f, bool loop = false);
    // The same, decoded as it plays (a looping one seeks back to its start when it ends).
    std::uint64_t playSound(std::unique_ptr<OggStream> stream, float volume, float pitch = 1.0f, bool loop = false);
    // A sound still being decoded: its voice is there (and can be panned, stopped, ...) but silent until giveSound brings the sound (null: it ends).
    std::uint64_t playLater(float volume, float pitch = 1.0f, bool loop = false);
    void giveSound(std::uint64_t id, std::shared_ptr<const PcmSound> sound);  // (any thread)
    void stopSound(std::uint64_t id);
    void setSoundVolume(std::uint64_t id, float volume);
    void setSoundPitch(std::uint64_t id, float pitch);  // (the same scale as playSound's)
    // Where it is heard: -1 on the left, 0 before or behind (as every sound starts), 1 on the right.
    // `behind`: 0 before the listener, 1 straight behind (only Directional Audio tells them apart).
    void setSoundPan(std::uint64_t id, float pan, float behind = 0.0f);
    // Directional Audio: a panned sound reaches the far ear later and duller, and one behind is duller in both.
    // ponytail: a simple head (a delay and a low-pass an ear), not measured HRTFs as OpenAL has; nothing tells above from below.
    void setDirectional(bool on) { directional_ = on; }
    [[nodiscard]] bool isSoundActive(std::uint64_t id) const;

    // Starts streaming music, replacing whatever music was playing.
    void playMusic(std::unique_ptr<OggStream> stream, float volume);
    void setMusicVolume(float volume);
    void stopMusic();
    [[nodiscard]] bool musicPlaying() const;

    // Mixes `frames` stereo frames (interleaved L/R floats) into `out`.
    void render(float* out, int frames);

    struct Stats {
        std::uint64_t soundsStarted = 0;
        std::uint64_t framesRendered = 0;
    };
    [[nodiscard]] Stats stats() const;
    // Loudest sample mixed since the previous call (0 if silent); for diagnostics and tests.
    [[nodiscard]] float takePeak();

private:
    struct Voice {
        std::uint64_t id = 0;
        std::shared_ptr<const PcmSound> sound;  // a decoded sound, or
        std::unique_ptr<OggStream> stream;      // one decoded as it plays, into `buffer` (interleaved)
        std::vector<float> buffer;
        std::size_t bufferFrames = 0;
        bool endOfStream = false;
        double position = 0.0;  // in source frames (of `buffer` when streamed)
        double step = 1.0;      // source frames per output frame
        float pitch = 1.0f;     // what `step` was made with
        float volume = 1.0f;
        float left = 1.0f, right = 1.0f;  // (setSoundPan)
        // Directional Audio, by ear (left, right): how many output frames later it hears, how much of each new sample it takes in, and what it hears now.
        bool shaped = false;
        float late[2] = {0.0f, 0.0f}, open[2] = {1.0f, 1.0f}, heard[2] = {0.0f, 0.0f};
        bool loop = false;
    };

    std::uint64_t startVoice(Voice voice, int sourceRate, float volume, float pitch, bool loop);
    void mixVoice(Voice& voice, float* out, int frames, bool& finished);
    static void refill(Voice& voice);

    // Device worker: one background thread at a time runs queued refresh/select requests.
    void startWorkerLocked();  // deviceMutex_ must be held
    void workerLoop();
    void enumerateDevices();
    void switchDevice(const std::string& name);

    std::atomic<bool> directional_{false};
    mutable std::mutex mutex_;  // the mixer: voices_, music_ and the steps that depend on the rate
    std::vector<Voice> voices_;
    std::unique_ptr<Voice> music_;  // a streamed voice

    ma_device* device_ = nullptr;  // touched only by the constructor, the worker and the destructor
    bool offline_ = false;
    std::atomic<bool> available_{false};
    std::atomic<int> sampleRate_{48000};

    mutable std::mutex deviceMutex_;  // guards everything below
    std::vector<AudioDevice> devices_;
    std::vector<std::vector<unsigned char>> deviceIds_;  // raw ma_device_id per devices_ entry
    std::string deviceName_;
    std::string error_;
    bool wantRefresh_ = false;
    std::optional<std::string> pendingSelect_;
    bool workerRunning_ = false;
    bool shuttingDown_ = false;
    std::thread worker_;
    std::atomic<unsigned> deviceListVersion_{0};

    std::uint64_t nextVoiceId_ = 1;
    std::atomic<std::uint64_t> soundsStarted_{0};
    std::atomic<std::uint64_t> framesRendered_{0};
    std::atomic<float> peak_{0.0f};
};

}  // namespace falcon
