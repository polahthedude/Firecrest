// libctru's socket header and the names of it that src/net uses and it lacks. The two time limits are not the console's: net_3ds.cpp keeps them.
#pragma once
#include_next <sys/socket.h>
#ifndef SO_KEEPALIVE
#define SO_KEEPALIVE 0x0008  // (BSD's number, as the others are; the console may refuse it, and nobody asks whether it did)
#endif
#ifndef SO_SNDTIMEO
#define SO_SNDTIMEO 0x1005
#endif
#ifndef SO_RCVTIMEO
#define SO_RCVTIMEO 0x1006
#endif
