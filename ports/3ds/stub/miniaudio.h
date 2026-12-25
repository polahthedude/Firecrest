// miniaudio's few playback calls with no sound behind them: no device opens, and the game goes on silent. Used until ports/3ds/io has its own
// (CMakeLists.txt); the same declarations as ports/wii/shim/miniaudio.h.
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
    int unused;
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
};
struct ma_context {
    int unused;
};

inline ma_device_config ma_device_config_init(ma_device_type type) {
    ma_device_config c{};
    c.deviceType = type;
    return c;
}
inline ma_result ma_device_init(ma_context*, const ma_device_config*, ma_device*) { return MA_ERROR; }
inline ma_result ma_device_start(ma_device*) { return MA_ERROR; }
inline void ma_device_uninit(ma_device*) {}
inline ma_result ma_device_get_name(ma_device*, ma_device_type, char*, std::size_t, std::size_t*) { return MA_ERROR; }
inline const char* ma_result_description(ma_result) { return "there is no sound on the 3DS yet"; }
inline ma_result ma_context_init(const void*, ma_uint32, const void*, ma_context*) { return MA_ERROR; }
inline ma_result ma_context_uninit(ma_context*) { return MA_SUCCESS; }
inline ma_result ma_context_get_devices(ma_context*, ma_device_info**, ma_uint32*, ma_device_info**, ma_uint32*) { return MA_ERROR; }
