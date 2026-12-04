#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>

struct SDL_Window;
using SDL_DisplayID = unsigned;
using Uint32 = uint32_t;
using Sint64 = int64_t;
struct SDL_DisplayMode {
    int w, h;
    unsigned format;
    float refresh_rate;
};

extern "C" uint64_t sceKernelGetProcessTime();
inline uint64_t SDL_GetPerformanceCounter() { return sceKernelGetProcessTime(); }
inline uint64_t SDL_GetPerformanceFrequency() { return 1000000; }
inline const char* SDL_GetDisplayName(SDL_DisplayID) { return "PS4 VideoOut"; }

using SDL_IOStream = FILE;
inline SDL_IOStream* SDL_IOFromFile(const char* path, const char* mode) { return fopen(path, mode); }
inline Sint64 SDL_GetIOSize(SDL_IOStream* file)
{
    if (fseek(file, 0, SEEK_END) != 0)
        return -1;
    const long size = ftell(file);
    return fseek(file, 0, SEEK_SET) == 0 ? size : -1;
}
inline size_t SDL_ReadIO(SDL_IOStream* file, void* data, size_t size) { return fread(data, 1, size, file); }
inline size_t SDL_WriteIO(SDL_IOStream* file, const void* data, size_t size) { return fwrite(data, 1, size, file); }
inline void SDL_CloseIO(SDL_IOStream* file) { fclose(file); }
inline char* SDL_GetPrefPath(const char*, const char*) { return strdup("/data/reVC/"); }

#define SDL_snprintf snprintf
#define SDL_free free
#define SDL_Log(...) fprintf(stderr, __VA_ARGS__)
#define SDL_LogError(category, ...) fprintf(stderr, __VA_ARGS__)
