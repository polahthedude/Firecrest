// The game's OpenGL drawn with the 3DS's GPU (c3d_gl.cpp).
#pragma once

#include <string>

namespace falcon::n3ds {

void install();                            // the drawing functions put into the gl:: table, over the ones that do nothing
void startVideo(int& width, int& height);  // the top screen, 400 x 240 (gfxInitDefault has run). The thread that calls it is the one that draws.
void present();                            // the frame goes to the screen
long takeSkippedDraws();                   // draws no set-up here does, since the last call
void takeGpuTime(float& each, float& most, float& below);  // milliseconds a frame, since the last call; below: of each, the bottom screen's
std::string drawFigures();  // of the last frame, for the log
void testDrawing(bool on);  // called every frame: while on, one kind of drawing after the other is left out and the GPU's time without it printed (FALCON_GPU_TEST)
void memoryUse(double& textureMB, double& bufferMB);

// The bottom screen, 320 x 240: between drawOn(Screen::Bottom) and drawOn(Screen::Top) the game's draws land there, its picture made (300 KB of
// VRAM + as much depth) at the first call. A frame without them leaves it as it is.
enum class Screen { Top, Bottom };
void drawOn(Screen screen);
void drawOnBottom(bool bottom);
extern volatile bool bottomDrawn;          // the picture is made: the text console must not write there any more
bool depthWanted();                        // the 3D slider is up
void shareWithBothEyes(bool begins);       // begins: the far world is drawn next; not: it is done, and what the frame has drawn on the top screen so far is
                                           // one picture for both eyes, 8 pixels apart
constexpr float kEyeMost = 0.03f;          // how far each eye's picture is moved with the 3D slider up, as a part of half the screen's width
void finishVideo();                        // waits for the GPU: before the program ends

constexpr int kPresentPriority = 0x2B;     // the thread that has the GPU draw: above all of the game's

struct FrameFigures {
    int draws = 0, vertices = 0;     // given to the GPU
    int ownPictureDraws = 0;         // of them, quads drawn with a picture of their own (merged faces, water, glass)
    int shared = 0;                  // of the corners, those drawn once for both eyes (3D)
    float commands = 0.0f;           // of the command buffer, 0..1
    int scratchBytes = 0;            // of linear memory: this frame's lists
};
void endGpuPart(const char* name);         // what the top screen has been drawn so far is one part, for eyeTimes()
std::string eyeTimes();                    // for the log: the GPU's time for each part of the frames in 3D, since the last call
FrameFigures lastFrame();                  // of the frame last presented

}  // namespace falcon::n3ds
