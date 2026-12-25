// The 3DS's stand-in for miniaudio: the few playback calls src/audio/audio_engine.cpp makes, on the DSP (libctru's ndsp). One stereo channel plays
// 48 kHz 16-bit sound from three blocks of 1024 frames (21 ms each) in linear memory; a thread of ours, above the game's, mixes a block
// through the device's callback as soon as the DSP is done with it. One output: "3DS".
//
// The DSP needs its firmware, which the player dumps once (sdmc:/3ds/dspfirm.cdc). Without it no device opens and the engine stays without
// one: the game runs, silent. In the HOME Menu and in sleep libctru stops the DSP by itself; no block is done then, so nothing is mixed
// either, and the sound goes on where it was.
// (shim/ comes before miniaudio's own folder on the include path; miniaudio_impl.cpp's MINIAUDIO_IMPLEMENTATION builds this.)
#pragma once

#include <cstddef>

typedef unsigned int ma_uint32;
typedef int ma_result;
enum { MA_SUCCESS = 0, MA_ERROR = -1, MA_NO_FIRMWARE = -2 };
typedef enum { ma_format_f32 = 5 } ma_format;
typedef enum { ma_device_type_playback = 1 } ma_device_type;

struct ma_device;
typedef void (*ma_device_data_proc)(ma_device* device, void* output, const void* input, ma_uint32 frameCount);
struct ma_device_id {
    int n3ds;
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
#include "../../platform_3ds.hpp"
#include "../../thread_exit.hpp"

#include <3ds.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr int kBlocks = 3, kFrames = 1024, kChannel = 0;
constexpr std::size_t kBlockBytes = kFrames * 2 * sizeof(s16);
constexpr int kStuckFrames = 60;  // (of the DSP's, 4.9 ms each: 0.3 s without a block done, when one takes 21 ms)
ma_device* playing = nullptr;     // the one device that has the channel
s16* samples = nullptr;           // the blocks, one after another
ndspWaveBuf waves[kBlocks];
float mixed[kFrames * 2];
LightEvent dspFrame;  // the DSP did another frame: a block may be done
Thread mixer = nullptr;
volatile bool stopping = false;
volatile u32 blocksWritten = 0, restarts = 0;

// Mixes block `b` (the device's callback in floats, then 16-bit, left first) and queues it.
void fill(int b) {
    playing->dataCallback(playing, mixed, nullptr, kFrames);
    s16* out = samples + b * kFrames * 2;
    for (int i = 0; i < kFrames * 2; ++i) out[i] = static_cast<s16>(std::clamp(mixed[i], -1.0f, 1.0f) * 32767.0f);
    DSP_FlushDataCache(out, kBlockBytes);
    ndspChnWaveBufAdd(kChannel, &waves[b]);
    blocksWritten = blocksWritten + 1;
}
void mixLoop(void*) {
    int next = 0, idle = 0;
    while (!stopping) {
        LightEvent_Wait(&dspFrame);
        ++idle;
        if (blocksWritten > kBlocks && std::all_of(waves, waves + kBlocks, [](const ndspWaveBuf& w) { return w.status == NDSP_WBUF_DONE; })) falcon::n3ds::soundGaps = falcon::n3ds::soundGaps + 1;
        for (int n = 0; n < kBlocks && !stopping && (waves[next].status == NDSP_WBUF_DONE || waves[next].status == NDSP_WBUF_FREE); ++n) {
            fill(next);
            next = (next + 1) % kBlocks;
            idle = 0;
        }
        if (idle > kStuckFrames) {  // (the DSP runs but has lost the queue, as it might coming back from sleep: from the start)
            ndspChnWaveBufClear(kChannel);
            for (ndspWaveBuf& w : waves) w.status = NDSP_WBUF_FREE;
            restarts = restarts + 1;
            idle = 0;
        }
    }
    runThreadDestructors();
}
void setUpChannel() {
    ndspChnReset(kChannel);
    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnSetInterp(kChannel, NDSP_INTERP_POLYPHASE);  // (48 kHz down to the DSP's own 32.7)
    ndspChnSetRate(kChannel, 48000.0f);
    ndspChnSetFormat(kChannel, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = {1.0f, 1.0f};
    ndspChnSetMix(kChannel, mix);
}
}  // namespace

ma_device_config ma_device_config_init(ma_device_type type) {
    ma_device_config c{};
    c.deviceType = type;
    return c;
}
// (libctru counts the ndspInit calls: the engine opens the next device before it closes the last)
ma_result ma_device_init(ma_context*, const ma_device_config* config, ma_device* device) {
    if (R_FAILED(ndspInit())) return MA_NO_FIRMWARE;
    device->sampleRate = 48000;
    device->pUserData = config->pUserData;
    device->dataCallback = config->dataCallback;
    device->started = false;
    return MA_SUCCESS;
}
ma_result ma_device_start(ma_device* device) {
    if (playing != nullptr) return MA_ERROR;
    samples = static_cast<s16*>(linearAlloc(kBlocks * kBlockBytes));
    if (samples == nullptr) return MA_ERROR;
    std::memset(waves, 0, sizeof waves);
    for (int b = 0; b < kBlocks; ++b) {
        waves[b].data_vaddr = samples + b * kFrames * 2;
        waves[b].nsamples = kFrames;
    }
    playing = device;
    stopping = false;
    setUpChannel();
    LightEvent_Init(&dspFrame, RESET_ONESHOT);
    ndspSetCallback([](void*) { LightEvent_Signal(&dspFrame); }, nullptr);
    // Core 0, above the main thread (0x30; a lower number goes first) and under libctru's own DSP thread (0x18). The stack is for stb_vorbis.
    mixer = threadCreate(mixLoop, nullptr, 64 * 1024, 0x28, 0, false);
    if (mixer == nullptr) {
        ndspSetCallback(nullptr, nullptr);
        linearFree(samples);
        samples = nullptr;
        playing = nullptr;
        return MA_ERROR;
    }
    device->started = true;
    return MA_SUCCESS;
}
void ma_device_uninit(ma_device* device) {
    if (device == playing) {
        stopping = true;
        LightEvent_Signal(&dspFrame);
        threadJoin(mixer, U64_MAX);
        threadFree(mixer);
        mixer = nullptr;
        ndspSetCallback(nullptr, nullptr);
        ndspChnWaveBufClear(kChannel);
        svcSleepThread(10000000);  // (two frames of the DSP: it reads the blocks until it has seen that they are gone)
        linearFree(samples);
        samples = nullptr;
        playing = nullptr;
    }
    device->started = false;
    ndspExit();
}
ma_result ma_device_get_name(ma_device*, ma_device_type, char* name, std::size_t capacity, std::size_t* length) {
    std::strncpy(name, "3DS", capacity);
    if (length != nullptr) *length = std::strlen(name);
    return MA_SUCCESS;
}
const char* ma_result_description(ma_result result) {
    if (result == MA_NO_FIRMWARE) return "the sound chip did not start (is its firmware there: sdmc:/3ds/dspfirm.cdc?)";
    return result == MA_SUCCESS ? "no error" : "the 3DS's sound is in use, or out of memory";
}
ma_result ma_context_init(const void*, ma_uint32, const void*, ma_context*) { return MA_SUCCESS; }
ma_result ma_context_uninit(ma_context*) { return MA_SUCCESS; }
ma_result ma_context_get_devices(ma_context*, ma_device_info** playback, ma_uint32* playbackCount, ma_device_info** capture, ma_uint32* captureCount) {
    static ma_device_info only{{0}, "3DS", 1};
    *playback = &only;
    *playbackCount = 1;
    *capture = nullptr;
    *captureCount = 0;
    return MA_SUCCESS;
}
#endif
