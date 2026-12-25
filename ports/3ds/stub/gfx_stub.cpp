// Nothing drawn: every OpenGL call stays platform_3ds.cpp's do-nothing one, and a frame is a wait for the screen. Used until ports/3ds/gfx
// has its own (CMakeLists.txt).
#include "../platform_3ds.hpp"

#include <3ds.h>

namespace falcon::n3ds {
void install() {}
void startVideo(int& width, int& height) { width = 400, height = 240; }
void present() { gspWaitForVBlank(); }
long takeSkippedDraws() { return 0; }
void takeGpuTime(float& each, float& most, float& below) { each = most = below = 0.0f; }
std::string drawFigures() { return {}; }
void testDrawing(bool) {}
void drawOnBottom(bool) {}
void finishVideo() {}
volatile bool bottomDrawn = false;
void memoryUse(double& textureMB, double& bufferMB) { textureMB = bufferMB = 0.0; }
}  // namespace falcon::n3ds
