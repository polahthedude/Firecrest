// The Wii's stand-in for miniaudio: the few playback calls src/audio/audio_engine.cpp makes, on the Wii's audio interface. Its DMA
// plays 48 kHz 16-bit stereo from memory; a thread of ours (above the game's) mixes the next block through the device's callback
// while one plays (three blocks of 1024 frames, 21 ms each), and the interrupt at each block hands it the next. One output: "Wii".
// (shim/ comes before miniaudio's own folder on the Wii's include path; miniaudio_impl.cpp's MINIAUDIO_IMPLEMENTATION builds this.)
#pragma once

#include <cstddef>

typedef unsigned int ma_uint32;
typedef int ma_result;
enum { MA_SUCCESS = 0, MA_ERROR = -1 };
typedef enum { ma_format_f32 = 5 } ma_format;
typedef enum { ma_device_type_playback = 1 } ma_device_type;

struct ma_device;
typedef void (*ma_device_data_proc)(ma_device* device, void* output, const void* input, ma_uint32 frameCount);
struct ma_device_id {
    int wii;
};
struct ma_device_info {
    ma_device_id id;
    char name[256];
    ma_uint32 isDefault;
};
struct ma_device_config {
    ma_device_type deviceType;
    ma_uint32 sampleRate;
    ma_device_data_proc dataCallback;
    void* pUserData;
    struct {
        ma_format format;
        ma_uint32 channels;
        ma_device_id* pDeviceID;
    } playback;
};
struct ma_device {
    ma_uint32 sampleRate;
    void* pUserData;
    ma_device_data_proc dataCallback;
    bool started;
};
struct ma_context {
    int unused;
};

ma_device_config ma_device_config_init(ma_device_type type);
ma_result ma_device_init(ma_context* context, const ma_device_config* config, ma_device* device);
ma_result ma_device_start(ma_device* device);
void ma_device_uninit(ma_device* device);
ma_result ma_device_get_name(ma_device* device, ma_device_type type, char* name, std::size_t capacity, std::size_t* length);
const char* ma_result_description(ma_result result);
ma_result ma_context_init(const void* backends, ma_uint32 count, const void* config, ma_context* context);
ma_result ma_context_uninit(ma_context* context);
ma_result ma_context_get_devices(ma_context* context, ma_device_info** playback, ma_uint32* playbackCount, ma_device_info** capture, ma_uint32* captureCount);

#ifdef MINIAUDIO_IMPLEMENTATION
#include <gccore.h>
#include <ogc/audio.h>
#include <ogc/lwp.h>
#include <ogc/semaphore.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {
constexpr int kBlocks = 3, kFrames = 1024;
ma_device* playing = nullptr;  // the one device that has the hardware
s16* blocks[kBlocks];
float mixed[kFrames * 2];
volatile int queued = 0;  // the block the DMA was last given
sem_t due;
lwp_t mixer;
volatile bool stopping = false;

// Mixes block `b`: the device's callback in floats, then 16-bit, the channels as the audio interface wants them (right first).
void fill(int b) {
    playing->dataCallback(playing, mixed, nullptr, kFrames);
    s16* out = blocks[b];
    for (int i = 0; i < kFrames; ++i) {
        const auto s16of = [](float v) { return static_cast<s16>(std::clamp(v, -1.0f, 1.0f) * 32767.0f); };
        out[i * 2] = s16of(mixed[i * 2 + 1]);
        out[i * 2 + 1] = s16of(mixed[i * 2]);
    }
    DCFlushRange(out, kFrames * 4);
}
// A block began: the DMA takes the next one after it, and the block after that (the one just played) is mixed again.
void blockStarted() {
    queued = (queued + 1) % kBlocks;
    AUDIO_InitDMA(reinterpret_cast<u32>(blocks[queued]), kFrames * 4);
    LWP_SemPost(due);
}
void* mixLoop(void*) {
    for (;;) {
        LWP_SemWait(due);
        if (stopping) return nullptr;
        fill((queued + 1) % kBlocks);
    }
}
}  // namespace

ma_device_config ma_device_config_init(ma_device_type type) {
    ma_device_config c{};
    c.deviceType = type;
    return c;
}
ma_result ma_device_init(ma_context*, const ma_device_config* config, ma_device* device) {
    device->sampleRate = 48000;
    device->pUserData = config->pUserData;
    device->dataCallback = config->dataCallback;
    device->started = false;
    return MA_SUCCESS;
}
ma_result ma_device_start(ma_device* device) {
    if (playing != nullptr) return MA_ERROR;
    static bool once = false;
    if (!once) {
        once = true;
        AUDIO_Init(nullptr);
        AUDIO_SetDSPSampleRate(AI_SAMPLERATE_48KHZ);
        for (s16*& b : blocks) b = static_cast<s16*>(std::aligned_alloc(32, kFrames * 4));
    }
    playing = device;
    device->started = true;
    for (int b = 0; b < kBlocks; ++b) fill(b);
    stopping = false;
    LWP_SemInit(&due, 0, kBlocks);
    LWP_CreateThread(&mixer, mixLoop, nullptr, nullptr, 64 * 1024, 110);  // (LWP: 127 the highest; the game's threads are about 85)
    queued = 0;
    AUDIO_RegisterDMACallback(blockStarted);
    AUDIO_InitDMA(reinterpret_cast<u32>(blocks[0]), kFrames * 4);
    AUDIO_StartDMA();
    return MA_SUCCESS;
}
void ma_device_uninit(ma_device* device) {
    if (device != playing) return;
    AUDIO_StopDMA();
    AUDIO_RegisterDMACallback(nullptr);
    stopping = true;
    LWP_SemPost(due);
    LWP_JoinThread(mixer, nullptr);
    LWP_SemDestroy(due);
    playing = nullptr;
    device->started = false;
}
ma_result ma_device_get_name(ma_device*, ma_device_type, char* name, std::size_t capacity, std::size_t* length) {
    std::strncpy(name, "Wii", capacity);
    if (length != nullptr) *length = std::strlen(name);
    return MA_SUCCESS;
}
const char* ma_result_description(ma_result result) { return result == MA_SUCCESS ? "no error" : "the Wii's audio is in use"; }
ma_result ma_context_init(const void*, ma_uint32, const void*, ma_context*) { return MA_SUCCESS; }
ma_result ma_context_uninit(ma_context*) { return MA_SUCCESS; }
ma_result ma_context_get_devices(ma_context*, ma_device_info** playback, ma_uint32* playbackCount, ma_device_info** capture, ma_uint32* captureCount) {
    static ma_device_info wii{{0}, "Wii", 1};
    *playback = &wii;
    *playbackCount = 1;
    *capture = nullptr;
    *captureCount = 0;
    return MA_SUCCESS;
}
#endif
