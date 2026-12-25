/* Included before every source of the game (CMakeLists.txt): what newlib and libctru lack of the Linux names it uses, as no-ops. */
#pragma once
#include <signal.h>
#ifndef SA_RESETHAND
#define SA_RESETHAND 0
#endif
