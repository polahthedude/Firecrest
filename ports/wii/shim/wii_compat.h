/* Included before every source of the Wii game (CMakeLists.txt): the few POSIX names newlib and libogc lack, as no-ops.
   miniaudio's thread priorities (libogc threads keep the priority they are made with) and util/log.cpp's one-shot signal handler. */
#pragma once
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#ifndef PTHREAD_EXPLICIT_SCHED
#define PTHREAD_EXPLICIT_SCHED 2
#endif
#ifndef SA_RESETHAND
#define SA_RESETHAND 0
#endif
static inline int pthread_attr_setschedpolicy(pthread_attr_t* a, int p) { (void)a; (void)p; return -1; }
static inline int pthread_attr_setinheritsched(pthread_attr_t* a, int i) { (void)a; (void)i; return 0; }
static inline int sched_get_priority_min(int p) { (void)p; return 0; }
static inline int sched_get_priority_max(int p) { (void)p; return 0; }
