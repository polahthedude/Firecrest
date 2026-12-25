// libctru's header and the IPv6 address it lacks (the console has no IPv6; src/net/server_pinger.cpp only asks how big one is).
#pragma once
#include_next <netinet/in.h>
#ifndef FALCON_IN6_ADDR
#define FALCON_IN6_ADDR
struct in6_addr {
    unsigned char s6_addr[16];
};
#endif
