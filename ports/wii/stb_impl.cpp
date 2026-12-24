// stb_image for the Wii build: nbt.cpp reuses its zlib decoder (structure templates are gzipped NBT).
#define STBI_NO_STDIO
#define STBI_NO_THREAD_LOCALS  // (the Wii build defines thread_local away: libogc threads have no TLS)
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
