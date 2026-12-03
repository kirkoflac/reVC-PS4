// ps4_platform.h -- the PS4 layer of reVC-PS4 (src/skel/ps4).
#pragma once

#include <stddef.h>
#include <stdint.h>

// Where the game looks for its data (the first one with the files wins), and
// where the log, settings and saves go when no data was found yet.
#ifndef PS4_DATA_DIR
#define PS4_DATA_DIR "/data/reVC"
#endif
// reVC's own files (button icons, updated texts ...), inside the PKG
#ifndef PS4_BUNDLE_DIR
#define PS4_BUNDLE_DIR "/app0/gamefiles"
#endif

#ifdef __cplusplus
extern "C" {
#endif

// ps4_mem.c
int PS4_MemInit(void);
size_t PS4_MemSize(void);
int PS4_MemLastError(void);
int PS4_MemIsFallback(void);
int PS4_MemIsDirect(void);
void PS4_MemFree(size_t *direct, size_t *flexible);
void PS4_MemStats(size_t *total, size_t *used);

// ps4_log.cpp
void PS4_LogOpen(const char *dir);
void PS4_Log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void PS4_LogFlush(void);
int PS4_LogFd(void);	// the log's file descriptor (-1: none), for the crash handler
void PS4_InstallCrashHandler(void);	// ps4_crash.cpp
void PS4_CrashHandlerThisThread(void);

// ps4_fs.cpp
#define PS4_MAX_ROOTS 10
struct PS4RootCheck {
	char root[256];
	int present;		// the folder exists
	int found;		// required files found
	int total;		// required files
	unsigned missingMask;	// bit i: PS4_RequiredFile(i) not found
};
int PS4_NumRequiredFiles(void);
const char *PS4_RequiredFile(int i);	// relative path, e.g. "models/gta3.img"
const char *PS4_RequiredFileDesc(int i);
// checks every candidate folder; returns the index of the one to use (all
// files there) or -1, and fills checks[PS4_MAX_ROOTS]
int PS4_CheckGameRoots(struct PS4RootCheck *checks, int *numChecks);
void PS4_SetGameRoot(const char *root);
const char *PS4_GetGameRoot(void);	// "" before PS4_SetGameRoot
int PS4_FileExistsCI(const char *root, const char *rel);	// case-insensitive
void PS4_MakeDirs(const char *path);

// ps4_gl.cpp (and ps4_glfw.h for librw)
int PS4GL_Init(int *width, int *height);
void PS4GL_SwapBuffers(void);
void PS4GL_ReleaseCurrent(void);
int PS4GL_MakeCurrent(void);
int PS4GL_HaveShaderCompiler(void);
void *PS4GL_GetProcAddress(const char *name);
void PS4GL_ShaderError(const char *what, const char *log);
unsigned PS4GL_PollError(void);	// the first pending GL error (0: none), the rest cleared
void PS4GL_ConfirmConfig(void);	// the Piglet settings worked (ps4_gl.cpp's fallback marker)

// ps4_perf.cpp: frame time in the log every 2 s
enum { PS4_PHASE_PROCESS, PS4_PHASE_AUDIO, PS4_PHASE_RENDERLIST, PS4_PHASE_SCENE,
	PS4_PHASE_EFFECTS, PS4_PHASE_BLUR, PS4_PHASE_2D, PS4_PHASE_MENUS, PS4_PHASE_END,
	PS4_NUM_PHASES };
enum { PS4_GL_TEXIMAGE, PS4_GL_COMPTEXIMAGE, PS4_GL_TEXSTORAGE, PS4_GL_TEXSUBIMAGE,
	PS4_GL_COMPTEXSUBIMAGE, PS4_GL_GENMIPMAP, PS4_GL_BUFFERDATA, PS4_GL_BUFFERSUBDATA,
	PS4_GL_DRAWELEMENTS, PS4_GL_DRAWARRAYS, PS4_GL_COPYTEXSUBIMAGE, PS4_GL_READPIXELS,
	PS4_GL_CLEAR, PS4_GL_GETERROR, PS4_GL_GETINTEGER, PS4_GL_COMPILELINK, PS4_GL_SWAP,
	PS4_NUM_GLSLOTS };
void PS4_PhaseBegin(int phase);
void PS4_PhaseEnd(int phase);
uint64_t PS4_PerfGLBegin(void);
void PS4_PerfGLEnd(int slot, uint64_t start, uint64_t bytes);
void PS4_PerfFrame(void);
void PS4_PerfGPU(double ms);	// a frame's GPU time (ps4_gl.cpp's timer queries)
const char *PS4GL_GetError(void);
const char *PS4GL_GetShaccPathsTried(void);

// ps4_input.cpp
void PS4_PlayIntro(void);	// ps4_intro.cpp: gamefiles/intro.mpg, skippable
void PS4_AudioSelfTest(void);	// ps4_audiotest.cpp (AUDIO_SELFTEST=1)
void PS4_PadInit(void);
// buttons now (ORBIS_PAD_BUTTON_*), 0 without a pad
uint32_t PS4_PadButtons(void);
void PS4_PadRead(void);
void PS4_PadVibrate(int large, int small);

// ps4_ui.cpp
// the start-up screen while the game files or the shader compiler are
// missing; returns 1 when everything is there, 0 when the user quits
int PS4_RunSetupScreen(void);
// an error on screen (or a system dialog if there's no graphics), then exits
void PS4_FatalError(const char *title, const char *message) __attribute__((noreturn));

// ps4.cpp
void PS4_Exit(int code) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif
