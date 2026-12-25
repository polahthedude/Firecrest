// The SD card's files cannot be mapped (platform/mapped_file.cpp): mmap fails, so the file is read into memory instead.
#pragma once
#include <stddef.h>
#include <sys/types.h>
#define PROT_READ 1
#define MAP_PRIVATE 2
#define MAP_FAILED ((void*)-1)
static inline void* mmap(void*, size_t, int, int, int, off_t) { return MAP_FAILED; }
static inline int munmap(void*, size_t) { return 0; }
