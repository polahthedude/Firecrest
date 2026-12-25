#pragma once

// FALCON_CONSOLE: this build runs on a console (the Wii, the 3DS): little memory, the caches a PC made instead of the game's JSON, controllers.
// What only one of them is keeps its own macro (__wii__, __3DS__). A file that asks for it includes this one: without it the
// compiler says nothing and the file is a PC's.
#if defined(__wii__) || defined(__3DS__)
#define FALCON_CONSOLE 1
#endif

namespace falcon {
// The 3DS: one set of buttons, with its own names, and a picture whose GUI scale is 1. The menus, prompts and tips ask this (a test sets it).
#ifdef __3DS__
inline bool handheld = true;
#else
inline bool handheld = false;
#endif
}  // namespace falcon
