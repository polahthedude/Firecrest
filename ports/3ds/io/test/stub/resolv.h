// Only for net_test: src/net/server_pinger.cpp asks glibc's resolver for SRV records until it knows the 3DS as a console (FALCON_CONSOLE), when it
// calls wiiLookupSrv and includes neither of these two headers. Here the resolver never finds anything.
#pragma once
inline int res_query(const char*, int, int, unsigned char*, int) { return -1; }
