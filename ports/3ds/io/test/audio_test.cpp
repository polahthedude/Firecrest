// The game's audio engine on the DSP (shim/miniaudio.h): without the firmware, then a tone and two of the player's own sounds. What is checked is
// what was mixed and handed to the DSP, and how fast it took it: nothing here listens.
#define MINIAUDIO_IMPLEMENTATION  // (here and not in miniaudio_impl.cpp: the test looks at the blocks)
#include <miniaudio.h>

#include "check.hpp"
#include "falcon/audio/audio_engine.hpp"

#include <cmath>
#include <numbers>
#include <vector>

namespace {
constexpr const char* kFirmware = "sdmc:/3ds/dspfirm.cdc";

void pass(int ms) {
    for (const double end = nowMillis() + ms; nowMillis() < end;) {
        aptMainLoop();
        svcSleepThread(5000000);
    }
}
// Of the block last written: how much of a channel's sound is at `hertz` (0 to 1), and how strong the channel is.
struct Heard {
    double share, power;
};
Heard hear(int channel, double hertz) {
    std::vector<s16> block(samples, samples + kFrames * 2);  // (block 0; it may be half new: a short click in the worst case, so asked a few times)
    double re = 0, im = 0, power = 0;
    for (int i = 0; i < kFrames; ++i) {
        const double v = block[static_cast<std::size_t>(i * 2 + channel)] / 32767.0, window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / kFrames);
        const double a = 2 * std::numbers::pi * hertz * i / 48000;
        re += v * window * std::cos(a);
        im += v * window * std::sin(a);
        power += v * v * window * window;
    }
    // (a pure tone: |X|^2 = power * the window's own energy ratio * N / 2)
    const double most = power * kFrames / 2 * (0.25 / 0.375);
    return {most > 0 ? (re * re + im * im) / most : 0, power / kFrames};
}
std::shared_ptr<falcon::PcmSound> tone(double hertz, int rate, double seconds) {
    auto s = std::make_shared<falcon::PcmSound>();
    s->sampleRate = rate;
    s->channels = 1;
    for (int i = 0; i < static_cast<int>(rate * seconds); ++i) s->samples.push_back(0.4f * static_cast<float>(std::sin(2 * std::numbers::pi * hertz * i / rate)));
    return s;
}

std::atomic<int> alive{0};
struct PerThread {
    PerThread() { ++alive; }
    ~PerThread() { --alive; }
    int used = 0;
};
}  // namespace

int main() {
    begin("audio_test");
    // run.mjs puts a file there when the firmware is to be "present"; the first part runs without it whatever the card has.
    const char* aside = "sdmc:/3ds/dspfirm.aside";
    const bool have = std::rename(kFirmware, aside) == 0;
    for (int i = 0; i < 2; ++i) {
        falcon::AudioEngine engine;
        check(!engine.available() && !engine.error().empty(), "no firmware: no device, and the reason is said: " + engine.error());
        check(engine.playSound(tone(440, 44100, 0.1), 1.0f) == 0 && !engine.musicPlaying(), "no firmware: a sound is a no-op");
        engine.selectDevice("");
        pass(100);
        check(!engine.available(), "no firmware: asking again does not stop the game");
    }
    if (have) std::rename(aside, kFirmware);
    else say("no %s on this card: the rest cannot run\n", kFirmware);

    {
        falcon::AudioEngine engine;
        if (!check(engine.available(), "the DSP opens " + engine.error())) return finish();
        check(engine.deviceName() == "3DS" && engine.sampleRate() == 48000, "the device is \"3DS\" at 48 kHz");
        const u32 before = blocksWritten;
        const double from = nowMillis();
        const auto id = engine.playSound(tone(440, 44100, 0.5), 0.5f, 1.0f, true);
        pass(3000);
        const double rate = (blocksWritten - before) * kFrames / (nowMillis() - from) * 1000;
        check(std::fabs(rate - 48000) < 1500, "the DSP takes " + std::to_string(static_cast<int>(rate)) + " frames a second (48000)");
        check(restarts == 0, "the queue never ran dry");
        Heard best{};
        for (int i = 0; i < 10; ++i, pass(23)) {
            const Heard h = hear(0, 440);
            if (h.share > best.share) best = h;
        }
        check(best.share > 0.98, "the tone written is 440 Hz (" + std::to_string(best.share) + " of it)");
        check(std::fabs(std::sqrt(best.power) - 0.2 / std::sqrt(2.0) * std::sqrt(0.375)) < 0.01, "and as loud as asked (" + std::to_string(std::sqrt(best.power)) + ")");
        check(hear(0, 880).share < 0.02, "and not 880 Hz");
        engine.setSoundPan(id, -1.0f);
        pass(200);
        const double left = hear(0, 440).power, right = hear(1, 440).power;
        check(left > right * 5, "panned left, the left channel (the first) is the loud one");
        check(ndspChnIsPlaying(kChannel) && ndspChnGetWaveBufSeq(kChannel) != 0, "the channel is playing");

        // The DSP loses its queue, as it may over a sleep: the thread starts it again.
        ndspChnWaveBufClear(kChannel);
        for (ndspWaveBuf& w : waves) w.status = NDSP_WBUF_QUEUED;
        const u32 lost = blocksWritten;
        pass(1500);
        check(restarts == 1 && blocksWritten > lost + 30, "a lost queue is started again (" + std::to_string(blocksWritten - lost) + " blocks since)");
        engine.stopSound(id);
        pass(200);
        check(hear(0, 440).power == 0, "stopped: silence is written");

        for (const char* file : {"sdmc:/3ds/falcon/test_sound.ogg", "sdmc:/3ds/falcon/test_music.ogg"}) {
            auto stream = falcon::OggStream::openFile(file);
            if (!check(stream != nullptr, std::string(file) + " opens")) continue;
            say("      %d Hz, %d channels, %.1f s\n", stream->sampleRate(), stream->channels(), stream->durationSeconds());
            const double seconds = stream->durationSeconds();
            (void)engine.takePeak();
            const u32 at = blocksWritten;
            const double start = nowMillis();
            engine.playMusic(std::move(stream), 1.0f);
            float peak = 0;
            while (engine.musicPlaying() && nowMillis() - start < 12000) pass(100), peak = std::max(peak, engine.takePeak());
            const double took = (nowMillis() - start) / 1000, fps = (blocksWritten - at) * kFrames / took;
            check(peak > 0.01f, "it is heard (peak " + std::to_string(peak) + ")");
            check(std::fabs(fps - 48000) < 1500, "the DSP is kept fed meanwhile (" + std::to_string(static_cast<int>(fps)) + " frames a second)");
            if (seconds < 11) check(std::fabs(took - seconds) < 0.5, "it ends when it should (" + std::to_string(took) + " s)");
            engine.stopMusic();
        }
        engine.selectDevice("3DS");  // (opens a second time while the first plays, then closes the first)
        pass(500);
        const u32 again = blocksWritten;
        pass(500);
        check(engine.available() && blocksWritten > again + 15, "the device can be changed while it plays");
        check(restarts == 1, "no other restart");
    }
    check(playing == nullptr && samples == nullptr, "closed: the blocks are given back");

    {  // (a callback with a thread_local, as stb_vorbis's users may have)
        ma_device_config config = ma_device_config_init(ma_device_type_playback);
        config.dataCallback = [](ma_device*, void* out, const void*, ma_uint32 n) {
            thread_local PerThread mine;
            ++mine.used;
            std::memset(out, 0, n * 8);
        };
        ma_device device;
        check(ma_device_init(nullptr, &config, &device) == MA_SUCCESS && ma_device_start(&device) == MA_SUCCESS, "opens again");
        pass(200);
        const int during = alive;
        ma_device_uninit(&device);
        check(during == 1 && alive == 0, "the mixing thread destroys its thread_local objects");
    }
    return finish();
}
