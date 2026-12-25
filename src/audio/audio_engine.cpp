#include "falcon/audio/audio_engine.hpp"
#include "falcon/platform/system_info.hpp"

// The MA_* feature switches come from CMake, shared with miniaudio_impl.cpp.
#include <miniaudio.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <utility>

namespace falcon {
namespace {

constexpr std::size_t kMaxVoices = 64;
constexpr int kMusicChunkFrames = 4096;
#ifdef __3DS__
constexpr std::size_t kFeedFrames = 65536;  // (1.5 s ahead: the card has kept a read waiting for 1 s)
#else
constexpr std::size_t kFeedFrames = 8192;
#endif

void dataCallback(ma_device* device, void* output, const void*, ma_uint32 frameCount) {
    auto* engine = static_cast<AudioEngine*>(device->pUserData);
    engine->render(static_cast<float*>(output), static_cast<int>(frameCount));
}

// Opens (but does not start) a stereo float playback device. `id` is a raw ma_device_id, or null
// for the system default. Returns null and sets `error` on failure.
ma_device* createDevice(AudioEngine* engine, const unsigned char* id, std::string& error) {
    auto device = std::make_unique<ma_device>();
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = 0;  // the device's native rate
    config.dataCallback = dataCallback;
    config.pUserData = engine;
    ma_device_id deviceId;
    if (id != nullptr) {
        std::memcpy(&deviceId, id, sizeof(deviceId));
        config.playback.pDeviceID = &deviceId;
    }
    const ma_result opened = ma_device_init(nullptr, &config, device.get());
    if (opened != MA_SUCCESS) {
        error = std::string("could not open an audio device: ") + ma_result_description(opened);
        return nullptr;
    }
    return device.release();
}

void destroyDevice(ma_device* device) {
    if (device == nullptr) return;
    ma_device_uninit(device);  // returns once the callback has stopped
    delete device;
}

std::string nameOf(ma_device* device) {
    char name[256] = {};
    ma_device_get_name(device, ma_device_type_playback, name, sizeof(name), nullptr);
    return name;
}

}  // namespace

AudioEngine::AudioEngine(Mode mode, int offlineSampleRate) {
    if (mode == Mode::Deferred) {  // opened later by selectDevice()
        sampleRate_ = 48000;
        return;
    }
    if (mode == Mode::Offline) {
        offline_ = true;
        sampleRate_ = offlineSampleRate;
        deviceName_ = "offline";
        available_ = true;
        return;
    }

    ma_device* device = createDevice(this, nullptr, error_);
    if (device == nullptr) return;
    deviceName_ = nameOf(device);
    sampleRate_ = static_cast<int>(device->sampleRate);

    const ma_result started = ma_device_start(device);
    if (started != MA_SUCCESS) {
        error_ = std::string("could not start the audio device: ") + ma_result_description(started);
        destroyDevice(device);
        return;
    }
    device_ = device;
    available_ = true;
}

AudioEngine::~AudioEngine() {
    {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        shuttingDown_ = true;
        wantRefresh_ = false;
        pendingSelect_.reset();
    }
    if (worker_.joinable()) worker_.join();  // a switch in flight finishes first
    destroyDevice(device_);                   // stops the callback before we tear anything down
    {
        const std::lock_guard<std::mutex> lock(feedsMutex_);
        feedsStop_ = true;
    }
    feedsWake_.notify_all();
    if (feeder_.joinable()) feeder_.join();
}

// ---- output devices ---------------------------------------------------------------------

std::string AudioEngine::deviceName() const {
    std::lock_guard<std::mutex> lock(deviceMutex_);
    return deviceName_;
}

std::string AudioEngine::error() const {
    std::lock_guard<std::mutex> lock(deviceMutex_);
    return error_;
}

std::vector<AudioDevice> AudioEngine::devices() const {
    std::lock_guard<std::mutex> lock(deviceMutex_);
    return devices_;
}

void AudioEngine::setDevicesForTest(std::vector<AudioDevice> devices) {
    std::lock_guard<std::mutex> lock(deviceMutex_);
    devices_ = std::move(devices);
    deviceIds_.assign(devices_.size(), {});
    ++deviceListVersion_;
}

void AudioEngine::refreshDevices() {
    // Also fine for an offline (muted) engine: listing outputs opens nothing and plays nothing.
    std::lock_guard<std::mutex> lock(deviceMutex_);
    wantRefresh_ = true;
    startWorkerLocked();
}

void AudioEngine::selectDevice(const std::string& name) {
    if (offline_) {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        deviceName_ = name.empty() ? "offline" : name;
        return;
    }
    std::lock_guard<std::mutex> lock(deviceMutex_);
    pendingSelect_ = name;  // a newer request replaces one that has not started yet
    startWorkerLocked();
}

void AudioEngine::startWorkerLocked() {
    if (workerRunning_ || shuttingDown_) return;
    if (worker_.joinable()) worker_.join();  // the previous run has already finished its loop
    workerRunning_ = true;
    worker_ = std::thread([this] { workerLoop(); });
}

void AudioEngine::workerLoop() {
    for (;;) {
        bool refresh = false;
        std::optional<std::string> select;
        {
            std::lock_guard<std::mutex> lock(deviceMutex_);
            if (shuttingDown_ || (!wantRefresh_ && !pendingSelect_)) {
                workerRunning_ = false;
                return;
            }
            refresh = std::exchange(wantRefresh_, false);
            select = std::move(pendingSelect_);
            pendingSelect_.reset();
        }
        if (refresh) enumerateDevices();
        if (select) switchDevice(*select);
    }
}

void AudioEngine::enumerateDevices() {
    auto context = std::make_unique<ma_context>();
    if (ma_context_init(nullptr, 0, nullptr, context.get()) != MA_SUCCESS) return;

    std::vector<AudioDevice> list;
    std::vector<std::vector<unsigned char>> ids;
    ma_device_info* playback = nullptr;
    ma_uint32 playbackCount = 0;
    ma_device_info* capture = nullptr;
    ma_uint32 captureCount = 0;
    if (ma_context_get_devices(context.get(), &playback, &playbackCount, &capture, &captureCount) ==
        MA_SUCCESS) {
        for (ma_uint32 i = 0; i < playbackCount; ++i) {
            list.push_back({playback[i].name, playback[i].isDefault != 0});
            const auto* raw = reinterpret_cast<const unsigned char*>(&playback[i].id);
            ids.emplace_back(raw, raw + sizeof(ma_device_id));
        }
    }
    ma_context_uninit(context.get());

    std::lock_guard<std::mutex> lock(deviceMutex_);
    deviceIds_ = std::move(ids);
    if (list != devices_) {
        devices_ = std::move(list);
        ++deviceListVersion_;
    }
}

void AudioEngine::switchDevice(const std::string& name) {
    // Find the device's id; an unknown name gets one fresh look at the OS list before we give up.
    std::vector<unsigned char> id;
    const auto find = [&] {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        for (std::size_t i = 0; i < devices_.size(); ++i) {
            if (devices_[i].name == name && i < deviceIds_.size()) {
                id = deviceIds_[i];
                return true;
            }
        }
        return false;
    };
    bool specific = !name.empty();
    if (specific && !find()) {
        enumerateDevices();
        specific = find();  // still missing (unplugged): use the system default instead
    }

    // Open the new device first so a failure leaves the current one playing untouched.
    std::string error;
    ma_device* fresh = createDevice(this, specific ? id.data() : nullptr, error);
    if (fresh == nullptr && specific) fresh = createDevice(this, nullptr, error);
    if (fresh == nullptr) {
        std::lock_guard<std::mutex> lock(deviceMutex_);
        error_ = error;
        return;
    }

    // Stop the old device before touching the mixer (its callback takes mutex_), then carry the
    // playing sounds over, rescaled if the new device runs at another sample rate.
    const int oldRate = sampleRate_.load();
    destroyDevice(std::exchange(device_, nullptr));
    const int newRate = static_cast<int>(fresh->sampleRate);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (oldRate != newRate && newRate > 0) {
            const double scale = static_cast<double>(oldRate) / newRate;
            for (Voice& voice : voices_) voice.step *= scale;
            if (music_) music_->step *= scale;
        }
        sampleRate_ = newRate;
    }

    if (ma_device_start(fresh) != MA_SUCCESS) {
        destroyDevice(fresh);
        available_ = false;
        std::lock_guard<std::mutex> lock(deviceMutex_);
        error_ = "could not start the audio device";
        return;
    }
    device_ = fresh;
    available_ = true;
    std::lock_guard<std::mutex> lock(deviceMutex_);
    deviceName_ = nameOf(fresh);
    error_.clear();
}

std::uint64_t AudioEngine::playSound(std::shared_ptr<const PcmSound> sound, float volume,
                                     float pitch, bool loop) {
    if (!sound || sound->frames() == 0) return 0;
    Voice voice;
    const int rate = sound->sampleRate;
    voice.sound = std::move(sound);
    return startVoice(std::move(voice), rate, volume, pitch, loop);
}

std::uint64_t AudioEngine::playSound(std::unique_ptr<OggStream> stream, float volume, float pitch, bool loop) {
    if (!stream) return 0;
    Voice voice;
    const int rate = stream->sampleRate();
    voice.feed = makeFeed(std::move(stream), loop);
    if (!voice.feed) return 0;
    addFeed(voice.feed);
    return startVoice(std::move(voice), rate, volume, pitch, loop);
}

std::uint64_t AudioEngine::playLater(float volume, float pitch, bool loop) { return startVoice(Voice{}, sampleRate_.load(), volume, pitch, loop); }

void AudioEngine::giveSound(std::uint64_t id, std::shared_ptr<const PcmSound> sound) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto v = std::find_if(voices_.begin(), voices_.end(), [id](const Voice& voice) { return voice.id == id; });
    if (v == voices_.end()) return;  // (stopped meanwhile)
    if (!sound || sound->frames() == 0) {
        voices_.erase(v);
        return;
    }
    v->step = static_cast<double>(v->pitch) * sound->sampleRate / sampleRate_.load();
    v->sound = std::move(sound);
}

void AudioEngine::giveStream(std::uint64_t id, std::unique_ptr<OggStream> stream) {
    const int rate = stream ? stream->sampleRate() : 0;
    const std::shared_ptr<Feed> feed = makeFeed(std::move(stream), false);
    if (feed) addFeed(feed);
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto v = std::find_if(voices_.begin(), voices_.end(), [id](const Voice& voice) { return voice.id == id; });
    if (v == voices_.end()) return;  // (stopped meanwhile)
    if (!feed) {
        voices_.erase(v);
        return;
    }
    feed->loop = v->loop;
    v->step = static_cast<double>(v->pitch) * rate / sampleRate_.load();
    v->feed = feed;
}

std::uint64_t AudioEngine::startVoice(Voice voice, int sourceRate, float volume, float pitch, bool loop) {
    if (!available_ || volume <= 0.0f) return 0;
    voice.volume = volume;
    voice.loop = loop;
    voice.pitch = pitch = std::max(pitch, 0.01f);

    std::lock_guard<std::mutex> lock(mutex_);
    voice.step = static_cast<double>(pitch) * sourceRate / sampleRate_.load();  // rate may change
    voice.id = nextVoiceId_++;
    const std::uint64_t id = voice.id;
    if (voices_.size() >= kMaxVoices) voices_.erase(voices_.begin());  // drop the oldest
    voices_.push_back(std::move(voice));
    ++soundsStarted_;
    return id;
}

void AudioEngine::setSoundVolume(std::uint64_t id, float volume) {
    if (id == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    for (Voice& v : voices_) {
        if (v.id == id) v.volume = volume;
    }
}

void AudioEngine::setSoundPitch(std::uint64_t id, float pitch) {
    if (id == 0) return;
    pitch = std::max(pitch, 0.01f);
    std::lock_guard<std::mutex> lock(mutex_);
    for (Voice& v : voices_) {
        if (v.id == id) v.step *= static_cast<double>(pitch) / static_cast<double>(v.pitch), v.pitch = pitch;
    }
}

void AudioEngine::setSoundPan(std::uint64_t id, float pan, float behind) {
    if (id == 0) return;
    pan = std::clamp(pan, -1.0f, 1.0f);
    const float side = pan;
    pan *= 0.8f;  // (the far ear still hears some of it)
    std::lock_guard<std::mutex> lock(mutex_);
    for (Voice& v : voices_) {
        if (v.id != id) continue;
        v.shaped = directional_.load();
        if (v.shaped) {  // (the head is 0.65 ms wide to sound; its shadow takes the high notes)
            pan = side * 0.5f;
            for (int ear = 0; ear < 2; ++ear) {
                const float far = std::max(0.0f, ear == 0 ? side : -side);
                v.late[ear] = far * 0.00065f * static_cast<float>(sampleRate_.load());
                v.open[ear] = (1.0f - 0.75f * far) * (1.0f - 0.45f * std::clamp(behind, 0.0f, 1.0f));
            }
        }
        v.left = std::sqrt(1.0f - pan), v.right = std::sqrt(1.0f + pan);  // (as loud in all, wherever it is)
    }
}

void AudioEngine::stopSound(std::uint64_t id) {
    if (id == 0) return;
    std::lock_guard<std::mutex> lock(mutex_);
    std::erase_if(voices_, [id](const Voice& v) { return v.id == id; });
}

bool AudioEngine::isSoundActive(std::uint64_t id) const {
    if (id == 0) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    return std::any_of(voices_.begin(), voices_.end(), [id](const Voice& v) { return v.id == id; });
}

void AudioEngine::playMusic(std::unique_ptr<OggStream> stream, float volume) {
    if (!available_ || !stream) return;
    auto music = std::make_unique<Voice>();
    music->volume = volume;
    const int rate = stream->sampleRate();
    music->feed = makeFeed(std::move(stream), false);
    if (!music->feed) return;
    addFeed(music->feed);

    std::lock_guard<std::mutex> lock(mutex_);
    music->step = static_cast<double>(rate) / sampleRate_.load();
    music_ = std::move(music);
    musicComing_ = false;
}

std::uint64_t AudioEngine::playMusicLater(float volume) {
    std::lock_guard<std::mutex> lock(mutex_);
    music_.reset();
    musicComing_ = available_;
    musicVolume_ = volume;
    return ++musicTicket_;
}

void AudioEngine::giveMusic(std::uint64_t ticket, std::unique_ptr<OggStream> stream) {
    auto music = std::make_unique<Voice>();
    const int rate = stream ? stream->sampleRate() : 0;
    music->feed = makeFeed(std::move(stream), false);
    if (music->feed) addFeed(music->feed);
    std::lock_guard<std::mutex> lock(mutex_);
    if (!musicComing_ || ticket != musicTicket_) return;  // (stopped, or another one asked for since)
    musicComing_ = false;
    if (!music->feed) return;
    music->volume = musicVolume_;
    music->step = static_cast<double>(rate) / sampleRate_.load();
    music_ = std::move(music);
}

void AudioEngine::setMusicVolume(float volume) {
    std::lock_guard<std::mutex> lock(mutex_);
    musicVolume_ = volume;
    if (music_) music_->volume = volume;
}

void AudioEngine::stopMusic() {
    std::lock_guard<std::mutex> lock(mutex_);
    musicComing_ = false;
    music_.reset();
}

bool AudioEngine::musicPlaying() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return music_ != nullptr || musicComing_;
}

AudioEngine::Stats AudioEngine::stats() const {
    return {soundsStarted_.load(), framesRendered_.load()};
}

float AudioEngine::takePeak() { return peak_.exchange(0.0f); }

void AudioEngine::mixVoice(Voice& voice, float* out, int frames, bool& finished) {
    finished = false;
    if (voice.feed) return mixFeed(voice, out, frames, finished);
    if (!voice.sound) return;  // (not decoded yet: playLater)
    const bool stereo = voice.sound->channels == 2;
    const float gainLeft = voice.volume * voice.left, gainRight = voice.volume * voice.right;

    for (int i = 0; i < frames; ++i) {
        const std::size_t total = voice.sound->frames();
        const float* f = voice.sound->samples.empty() ? nullptr : voice.sound->samples.data();
        const std::int16_t* q = f != nullptr ? nullptr : voice.sound->samples16.data();
        const auto s = [f, q](std::size_t k) { return f != nullptr ? f[k] : static_cast<float>(q[k]) * (1.0f / 32768.0f); };
        if (voice.loop && voice.position >= static_cast<double>(total)) voice.position -= static_cast<double>(total);
        const auto i0 = static_cast<std::size_t>(voice.position);
        if (i0 >= total) {
            finished = true;
            return;
        }
        const std::size_t i1 = std::min(i0 + 1, total - 1);
        const auto frac = static_cast<float>(voice.position - static_cast<double>(i0));
        float left;
        float right;
        if (stereo) {
            left = s(i0 * 2) + (s(i1 * 2) - s(i0 * 2)) * frac;
            right = s(i0 * 2 + 1) + (s(i1 * 2 + 1) - s(i0 * 2 + 1)) * frac;
        } else {
            left = right = s(i0) + (s(i1) - s(i0)) * frac;
            if (voice.shaped) {
                for (int ear = 0; ear < 2; ++ear) {
                    const double back = voice.position - static_cast<double>(voice.late[ear]) * voice.step;
                    const float now = voice.late[ear] == 0.0f ? left : back < 0.0 ? 0.0f : s(static_cast<std::size_t>(back));
                    voice.heard[ear] += (now - voice.heard[ear]) * voice.open[ear];
                }
                left = voice.heard[0], right = voice.heard[1];
            }
        }
        out[i * 2] += left * gainLeft;
        out[i * 2 + 1] += right * gainRight;
        voice.position += voice.step;
    }
}

// The same for one decoded as it plays. What is not decoded in time is silent, and the voice goes on from there.
void AudioEngine::mixFeed(Voice& voice, float* out, int frames, bool& finished) {
    Feed& feed = *voice.feed;
    const float gain = voice.volume / kFeedOne, gainLeft = gain * voice.left, gainRight = gain * voice.right;
    const bool ended = feed.end.load(std::memory_order_acquire);  // (before `written`: the last frames came before it)
    const std::size_t from = feed.read.load(std::memory_order_relaxed), waiting = feed.written.load(std::memory_order_acquire) - from;
    const std::size_t right = feed.channels == 2 ? 1 : 0;
    for (int i = 0; i < frames; ++i) {
        const auto i0 = static_cast<std::size_t>(voice.position);
        if (i0 + 1 >= waiting && (!ended || i0 >= waiting)) {
            finished = ended;
            if (!ended && from > 0) ++Feed::s_late;
            break;
        }
        const FeedSample *a = feed.frame(from + i0), *b = feed.frame(from + std::min(i0 + 1, waiting - 1));
        const auto frac = static_cast<float>(voice.position - static_cast<double>(i0));
        out[i * 2] += (static_cast<float>(a[0]) + static_cast<float>(b[0] - a[0]) * frac) * gainLeft;
        out[i * 2 + 1] += (static_cast<float>(a[right]) + static_cast<float>(b[right] - a[right]) * frac) * gainRight;
        voice.position += voice.step;
    }
    const std::size_t taken = std::min(static_cast<std::size_t>(voice.position), waiting);
    feed.read.store(from + taken, std::memory_order_release);
    voice.position -= static_cast<double>(taken);
}

// Null: no stream, or no room for the ring (the Wii): it is not played.
std::shared_ptr<AudioEngine::Feed> AudioEngine::makeFeed(std::unique_ptr<OggStream> stream, bool loop) {
    if (!stream) return nullptr;
    try {
        auto feed = std::make_shared<Feed>();
        feed->channels = static_cast<std::size_t>(stream->channels());
        feed->capacity = kFeedFrames;
        feed->ring.resize(feed->capacity * feed->channels);
        feed->loop = loop;
        feed->stream = std::move(stream);
        return feed;
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void AudioEngine::addFeed(const std::shared_ptr<Feed>& feed) {
    const std::lock_guard<std::mutex> lock(feedsMutex_);
    feeds_.push_back(feed);
#ifdef __3DS__
    if (!feeder_.joinable()) {
        nextThreadMakesChunks(0);  // (on the core a New 3DS leaves to the game, before the chunks made there)
        feeder_ = std::thread([this] { feedLoop(); });
    }
#endif
    feedsWake_.notify_one();
}

// A looping one rewinds at the end and decodes on from its start: the ring runs straight across the seam.
bool AudioEngine::decodeSome(Feed& feed) {
    if (feed.end) return false;
    const std::size_t at = feed.written.load(std::memory_order_relaxed), used = at - feed.read.load(std::memory_order_acquire);
    if (feed.capacity - used < static_cast<std::size_t>(kMusicChunkFrames)) return false;
    const std::size_t place = at & (feed.capacity - 1);
    const int room = static_cast<int>(std::min(feed.capacity - place, static_cast<std::size_t>(kMusicChunkFrames)));
    if (decoded_.empty()) decoded_.resize(static_cast<std::size_t>(kMusicChunkFrames) * 2);
    float* const to = decoded_.data();
    int got = feed.stream->read(to, room);
    if (got <= 0 && feed.loop && feed.stream->rewind()) got = feed.stream->read(to, room);  // (an empty one ends)
    for (std::size_t i = 0; got > 0 && i < static_cast<std::size_t>(got) * feed.channels; ++i)
        feed.ring[place * feed.channels + i] = static_cast<FeedSample>(kFeedOne == 1.0f ? to[i] : std::clamp(to[i] * kFeedOne, -kFeedOne, kFeedOne - 1.0f));
    if (got > 0) feed.written.store(at + static_cast<std::size_t>(got), std::memory_order_release);
    else feed.end.store(true, std::memory_order_release);
    return got > 0;
}

// Every feed its turn, a chunk each, until all are full.
void AudioEngine::feedAll() {
    for (bool more = true; more;) {
        more = false;
        for (std::size_t i = 0;; ++i) {
            std::shared_ptr<Feed> feed, gone;
            {
                const std::lock_guard<std::mutex> lock(feedsMutex_);
                if (feedsStop_ || i >= feeds_.size()) break;
                if (feeds_[i].use_count() == 1) {  // (no voice has it any more)
                    gone = std::move(feeds_[i]);
                    feeds_.erase(feeds_.begin() + static_cast<std::ptrdiff_t>(i--));
                } else {
                    feed = feeds_[i];
                }
            }
            if (feed && decodeSome(*feed)) more = true;
        }
    }
}

void AudioEngine::feedLoop() {
    runAheadOfWorkers(true);
    for (;;) {
        feedAll();
        std::unique_lock<std::mutex> lock(feedsMutex_);
        if (feedsStop_) return;
        if (feeds_.empty()) feedsWake_.wait(lock, [this] { return feedsStop_ || !feeds_.empty(); });
        else feedsWake_.wait_for(lock, std::chrono::milliseconds(30));
    }
}

void AudioEngine::render(float* out, int frames) {
#ifndef __3DS__
    for (constexpr int kMost = 400; frames > kMost; out += kMost * 2, frames -= kMost) render(out, kMost);  // (the feeds have 4,096 frames at least: a sound of 192 kHz at twice its pitch takes 3,200)
    feedAll();
#endif
    std::fill(out, out + static_cast<std::ptrdiff_t>(frames) * 2, 0.0f);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (std::size_t i = 0; i < voices_.size();) {
            bool finished = false;
            mixVoice(voices_[i], out, frames, finished);
            if (finished) {
                voices_.erase(voices_.begin() + static_cast<std::ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
        bool finished = false;
        if (music_) mixVoice(*music_, out, frames, finished);
        if (finished) music_.reset();  // the track has ended
    }

    float peak = 0.0f;
    for (int i = 0; i < frames * 2; ++i) {
        out[i] = std::clamp(out[i], -1.0f, 1.0f);
        peak = std::max(peak, std::fabs(out[i]));
    }
    float seen = peak_.load();
    while (peak > seen && !peak_.compare_exchange_weak(seen, peak)) {
    }
    framesRendered_ += static_cast<std::uint64_t>(frames);
}

}  // namespace falcon
