#pragma once

#include <string>

// What the 3DS's files share. The first of them are the graphics': ports/3ds/gfx, or stub/gfx_stub.cpp without it.
namespace falcon::n3ds {
void install();                            // the drawing functions put into the gl:: table, over the ones that do nothing
void startVideo(int& width, int& height);  // (gfxInitDefault has run)
void present();                            // the frame on the screen; waits for the retrace, which is when the other threads of core 0 run
long takeSkippedDraws();                   // since the last call
void takeGpuTime(float& each, float& most, float& below);  // milliseconds a frame, since the last call; below: of each, the bottom screen's
std::string drawFigures();  // of the last frame, for the log
void endGpuPart(const char* name);  // (gfx/c3d_gl.hpp, both)
std::string eyeTimes();
void testDrawing(bool on);  // called every frame: while on, one kind of drawing after the other is left out and the GPU's time without it printed (FALCON_GPU_TEST)
void memoryUse(double& textureMB, double& bufferMB);
void drawOnBottom(bool bottom);            // what is drawn next goes to the bottom screen, or to the top one again
void finishVideo();                        // waits for the GPU: before the program ends
extern volatile bool bottomDrawn;          // the game draws on the bottom screen: no text goes there any more (game.cpp)

bool startNetwork();  // io/net_3ds.cpp: false when there is none (yet)

// Threads of core 0, highest first (a 3DS priority is higher the lower it is, and a thread runs until it waits: nothing takes turns).
constexpr float kEyeMost = 0.03f;  // (gfx/c3d_gl.hpp's)
bool depthWanted();        // (gfx/c3d_gl.hpp)
void shareWithBothEyes(bool begins);  // (the same)
constexpr int kSoundPriority = 0x2C, kMainPriority = 0x30, kAheadPriority = 0x31, kGamePriority = 0x32;

extern volatile unsigned frames;  // (frames begun: game.cpp's watchdog sees the game stop by it)
// Where each thread's work begins on its stack (0: the main thread's frame), for the watchdog to look below; null: no such thread.
constexpr int kThreadsSeen = 24;
extern const void* volatile threadStacks[kThreadsSeen];
extern volatile unsigned soundGaps;  // times the sound chip had played all it was given (io/shim/miniaudio.h)
extern bool sleepAllowed;         // the lid puts the game to sleep (not in a test run)
// This thread's float arithmetic, the mode the console starts a program in: round to nearest, one kind of NaN, denormals flushed to zero. With any
// other the VFP11 hands NaNs and denormals to support code the 3DS does not have: a real New 3DS stops at the first NaN (Azahar does not show it).
void setFloatMode();
}  // namespace falcon::n3ds
