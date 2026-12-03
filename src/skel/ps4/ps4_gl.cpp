// ps4_gl.cpp -- Piglet (Sony's GLES 2.0 + EGL driver) for librw and the
// start-up screen.
//
// From ioQuake3-PS4 (hardware verified on FW 9.00, GoldHEN):
//  - libScePigletv2VSH.sprx is loaded from /data/self/system/common/lib, the
//    firmware's sandbox /common/lib, or the PKG; the shader compiler
//    libSceShaccVSH.sprx isn't in retail firmware: it comes from the user
//    (the same file RetroArch uses), without it glCompileShader can't work;
//  - scePigletSetConfigurationVSH once per process (a second call crashes),
//    eglTerminate never (Piglet can't be set up again);
//  - the EGL native window is exactly 16 bytes { id, w, h, pad } (anything
//    else freezes eglSwapBuffers), 1920x1080, eglSwapInterval(0);
//  - no EGL config has a depth buffer (librw renders to an FBO for that).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <orbis/Pigletv2VSH.h>
#include <orbis/libkernel.h>

#include "ps4_platform.h"

static bool s_initDone, s_initOk;
static int s_pigletModule = -1, s_shaccModule = -1;
static EGLDisplay s_display = EGL_NO_DISPLAY;
static EGLSurface s_surface = EGL_NO_SURFACE;
static EGLContext s_context = EGL_NO_CONTEXT;
static int s_width = 1920, s_height = 1080;
static char s_glError[512];
static char s_shaccTried[1024];

static int
LoadModule(const char *path, char *triedLog, size_t triedSize)
{
	int ret = 0;
	int handle = sceKernelLoadStartModule(path, 0, NULL, 0, NULL, &ret);
	PS4_Log("[gl] load %s: 0x%08x", path, (unsigned)handle);
	if(triedLog){
		size_t len = strlen(triedLog);
		snprintf(triedLog + len, triedSize - len, "%s%s (0x%08X)", len ? "\n" : "", path, (unsigned)handle);
	}
	return handle;
}

// the module from the first of these paths that loads
static int
LoadFromPaths(const char *name, char *triedLog, size_t triedSize)
{
	char path[512];
	const char *root = PS4_GetGameRoot();
	int h;

	snprintf(path, sizeof(path), "/data/self/system/common/lib/%s", name);
	if((h = LoadModule(path, triedLog, triedSize)) >= 0) return h;
	snprintf(path, sizeof(path), "%s/%s", PS4_DATA_DIR "/modules", name);
	if((h = LoadModule(path, triedLog, triedSize)) >= 0) return h;
	if(root[0] && strcmp(root, PS4_DATA_DIR) != 0){
		snprintf(path, sizeof(path), "%s/modules/%s", root, name);
		if((h = LoadModule(path, triedLog, triedSize)) >= 0) return h;
	}
	const char *sw = sceKernelGetFsSandboxRandomWord();
	if(sw){
		snprintf(path, sizeof(path), "/%s/common/lib/%s", sw, name);
		if((h = LoadModule(path, triedLog, triedSize)) >= 0) return h;
	}
	snprintf(path, sizeof(path), "/system/common/lib/%s", name);
	if((h = LoadModule(path, triedLog, triedSize)) >= 0) return h;
	snprintf(path, sizeof(path), "/app0/sce_module/%s", name);
	return LoadModule(path, triedLog, triedSize);
}

#define PIGLET_MARKER PS4_DATA_DIR "/piglet_config_failed.txt"
extern "C" const char *g_PS4_BUILD;
static bool s_cfgUsed;

// The configurations tried, best first. Each start writes a marker with the
// one it tries (and this build); if Piglet doesn't start with it, or the game
// crashes there, the next start takes the next one.
enum { CFG_BIG_COMMANDS, CFG_SMALL_COMMANDS, CFG_DEFAULTS };
static int s_cfgLevel;

// the level that failed at the last start of this build, -1: none
static int
PigletMarkerLevel(void)
{
	char line[512], build[512], level[64];
	FILE *f = fopen(PIGLET_MARKER, "rb");
	if(f == NULL)
		return -1;
	build[0] = level[0] = '\0';
	if(fgets(line, sizeof(line), f) == NULL || fgets(build, sizeof(build), f) == NULL ||
	   fgets(level, sizeof(level), f) == NULL)
		build[0] = '\0';
	fclose(f);
	build[strcspn(build, "\r\n")] = '\0';
	if(strcmp(build, g_PS4_BUILD) != 0)
		return -1;
	return atoi(level);
}

static void
PigletMarker(bool set, int level)
{
	if(!set){
		remove(PIGLET_MARKER);
		return;
	}
	PS4_MakeDirs(PS4_DATA_DIR);
	FILE *f = fopen(PIGLET_MARKER, "wb");
	if(f){
		fputs("Piglet didn't start with these memory settings: the next start of this build tries the next ones. Delete this file to start over.\n", f);
		fprintf(f, "%s\n%d\n", g_PS4_BUILD, level);
		fclose(f);
	}
}

extern "C" int
PS4GL_Init(int *width, int *height)
{
	if(s_initDone){
		if(width) *width = s_width;
		if(height) *height = s_height;
		return s_initOk;
	}
	s_initDone = true;

	s_pigletModule = LoadFromPaths("libScePigletv2VSH.sprx", NULL, 0);
	if(s_pigletModule < 0){
		snprintf(s_glError, sizeof(s_glError), "The graphics driver (libScePigletv2VSH.sprx) didn't load: 0x%08X", (unsigned)s_pigletModule);
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	s_shaccTried[0] = '\0';
	s_shaccModule = LoadFromPaths("libSceShaccVSH.sprx", s_shaccTried, sizeof(s_shaccTried));
	PS4_Log("[gl] shader compiler: %s", s_shaccModule >= 0 ? "loaded" : "NOT FOUND");

	OrbisPglConfig cfg;
	memset(&cfg, 0, sizeof(cfg));
	cfg.size = sizeof(cfg);
	cfg.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
	cfg.processOrder = 1;
	// ioQuake3-PS4's values (a 3D game on hardware: room for textures)
	// Piglet's defaults are far too small for the game (GL_OUT_OF_MEMORY from
	// the loading screen on, the world's buffers missing). ioQuake3-PS4's
	// 250 + 512 MB didn't fit in the 512 MB of direct memory left (EGL then
	// had no display); this does, with room to spare, beside the 128 MB heap.
	cfg.systemSharedMemorySize = 64ULL*1024*1024;
	cfg.videoSharedMemorySize = 256ULL*1024*1024;
	cfg.maxMappedFlexibleMemory = 128ULL*1024*1024;
	// the command and resource buffers: 1 MB each (ioQuake3-PS4) gave ~15 us
	// a draw and ~100 us a client-array draw on hardware, as if Piglet
	// waited for room; the game makes 300-1400 draws a frame
	s_cfgLevel = PigletMarkerLevel() + 1;	// after the one that failed
	if(!PS4_PIGLET_CONFIG)
		s_cfgLevel = CFG_DEFAULTS;
	if(s_cfgLevel == CFG_BIG_COMMANDS){
		cfg.drawCommandBufferSize = 4*1024*1024;
		cfg.lcueResourceBufferSize = 8*1024*1024;
	}else{
		// what ran on hardware (build 40da58e6 on)
		cfg.drawCommandBufferSize = 1*1024*1024;
		cfg.lcueResourceBufferSize = 1*1024*1024;
	}
	cfg.dbgPosCmd_0x40 = s_width;
	cfg.dbgPosCmd_0x44 = s_height;
	cfg.dbgPosCmd_0x48 = 0;
	cfg.dbgPosCmd_0x4C = 0;
	cfg.unk_0x5C = 2;
	// A marker of this build is written before, removed once EGL works: if
	// Piglet doesn't start (or crashes) with this configuration, the next
	// start uses Piglet's own defaults (sm64-port's way).
	if(s_cfgLevel < CFG_DEFAULTS){
		PigletMarker(true, s_cfgLevel);
		s_cfgUsed = true;
		bool cfgOk = scePigletSetConfigurationVSH(&cfg);
		PS4_Log("[gl] scePigletSetConfigurationVSH (%u + %u MB, flexible %u MB, commands %u + %u MB): %s",
			(unsigned)(cfg.systemSharedMemorySize>>20), (unsigned)(cfg.videoSharedMemorySize>>20),
			(unsigned)(cfg.maxMappedFlexibleMemory>>20), (unsigned)(cfg.drawCommandBufferSize>>20),
			(unsigned)(cfg.lcueResourceBufferSize>>20), cfgOk ? "ok" : "FAILED (going on)");
	}else
		PS4_Log("[gl] scePigletSetConfigurationVSH: not called (Piglet's defaults%s)",
			PS4_PIGLET_CONFIG ? ": the others failed at the last starts, " PIGLET_MARKER : "");
	if(s_cfgLevel > CFG_BIG_COMMANDS && s_cfgLevel < CFG_DEFAULTS)
		PS4_Log("[gl] (the bigger command buffers failed at the last start: the ones that worked before)");

	{
		size_t d, f;
		PS4_MemFree(&d, &f);
		PS4_Log("[gl] free before EGL: %zu MB direct (largest block), %zu MB flexible", d>>20, f>>20);
	}
	EGLint major = 0, minor = 0;
	s_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	PS4_Log("[gl] eglGetDisplay: %p", (void*)s_display);
	if(s_display == EGL_NO_DISPLAY){
		snprintf(s_glError, sizeof(s_glError), "eglGetDisplay failed: 0x%X", eglGetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	if(!eglInitialize(s_display, &major, &minor)){
		snprintf(s_glError, sizeof(s_glError), "eglInitialize failed: 0x%X", eglGetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	PS4_Log("[gl] EGL %d.%d", major, minor);
	eglBindAPI(EGL_OPENGL_ES_API);

	const EGLint configAttribs[] = {
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_DEPTH_SIZE, 0,
		EGL_STENCIL_SIZE, 0,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_NONE
	};
	EGLConfig config;
	EGLint numConfigs = 0;
	if(!eglChooseConfig(s_display, configAttribs, &config, 1, &numConfigs) || numConfigs < 1){
		snprintf(s_glError, sizeof(s_glError), "eglChooseConfig failed: 0x%X", eglGetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}

	static struct { uint32_t id, w, h, pad; } window;
	window.id = 0;
	window.w = s_width;
	window.h = s_height;
	window.pad = 0;
	const EGLint windowAttribs[] = { EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE };
	s_surface = eglCreateWindowSurface(s_display, config, (EGLNativeWindowType)&window, windowAttribs);
	if(s_surface == EGL_NO_SURFACE){
		snprintf(s_glError, sizeof(s_glError), "eglCreateWindowSurface failed: 0x%X", eglGetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	const EGLint contextAttribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	s_context = eglCreateContext(s_display, config, EGL_NO_CONTEXT, contextAttribs);
	if(s_context == EGL_NO_CONTEXT){
		snprintf(s_glError, sizeof(s_glError), "eglCreateContext failed: 0x%X", eglGetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	if(!eglMakeCurrent(s_display, s_surface, s_surface, s_context)){
		snprintf(s_glError, sizeof(s_glError), "eglMakeCurrent failed: 0x%X", eglGetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	eglSwapInterval(s_display, 0);

	PS4_Log("[gl] GL_VENDOR %s", (const char*)glGetString(GL_VENDOR));
	PS4_Log("[gl] GL_RENDERER %s", (const char*)glGetString(GL_RENDERER));
	PS4_Log("[gl] GL_VERSION %s", (const char*)glGetString(GL_VERSION));
	PS4_Log("[gl] GL_EXTENSIONS %s", (const char*)glGetString(GL_EXTENSIONS));

	if(width) *width = s_width;
	if(height) *height = s_height;
	s_initOk = true;
	// (the marker stays until the game is running: a crash before that, in
	// the first frames, counts as this configuration failing too)
	return 1;
}

// The context is made on the main thread (as ioQuake3-PS4 and RetroArch do),
// then handed to the game thread.
extern "C" void
PS4GL_ReleaseCurrent(void)
{
	if(s_display != EGL_NO_DISPLAY){
		EGLBoolean ok = eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
		PS4_Log("[gl] context released: %s (0x%X)", ok ? "ok" : "FAILED", eglGetError());
	}
}

extern "C" int
PS4GL_MakeCurrent(void)
{
	if(s_display == EGL_NO_DISPLAY || s_context == EGL_NO_CONTEXT)
		return 0;
	EGLBoolean ok = eglMakeCurrent(s_display, s_surface, s_surface, s_context);
	PS4_Log("[gl] context made current on this thread: %s (0x%X)", ok ? "ok" : "FAILED", eglGetError());
	return ok ? 1 : 0;
}

// The GPU's time per frame (GL_EXT_disjoint_timer_query), for the [perf]
// lines: is a slow frame the CPU's or the GPU's? A query from swap to swap,
// read back a few frames later when it's done (never waited for).
#define GPU_QUERIES 4
static GLuint s_gpuQuery[GPU_QUERIES];
static bool s_gpuPending[GPU_QUERIES];
static int s_gpuCurrent = -1;
static int s_gpuTimer = -1;	// -1: not set up yet, 0: no timer queries

static void
GpuTimerFrame(void)
{
	if(s_gpuTimer < 0){
		const char *exts = (const char*)glGetString(GL_EXTENSIONS);
		s_gpuTimer = exts && strstr(exts, "GL_EXT_disjoint_timer_query") ? 1 : 0;
		if(s_gpuTimer)
			glGenQueriesEXT(GPU_QUERIES, s_gpuQuery);
		PS4_Log("[gl] GPU frame timer: %s", s_gpuTimer ? "yes" : "no");
	}
	if(!s_gpuTimer)
		return;
	if(s_gpuCurrent >= 0){
		glEndQueryEXT(GL_TIME_ELAPSED_EXT);
		s_gpuPending[s_gpuCurrent] = true;
	}
	for(int i = 0; i < GPU_QUERIES; i++){
		if(!s_gpuPending[i])
			continue;
		GLuint available = 0;
		glGetQueryObjectuivEXT(s_gpuQuery[i], GL_QUERY_RESULT_AVAILABLE_EXT, &available);
		if(available){
			GLuint64 ns = 0;
			glGetQueryObjectui64vEXT(s_gpuQuery[i], GL_QUERY_RESULT_EXT, &ns);
			PS4_PerfGPU(ns / 1e6);
			s_gpuPending[i] = false;
		}
	}
	int next = (s_gpuCurrent + 1) % GPU_QUERIES;
	if(s_gpuPending[next])
		s_gpuCurrent = -1;	// all still in flight: this frame isn't measured
	else{
		glBeginQueryEXT(GL_TIME_ELAPSED_EXT, s_gpuQuery[next]);
		s_gpuCurrent = next;
	}
}

extern "C" void
PS4GL_SwapBuffers(void)
{
	if(s_display != EGL_NO_DISPLAY && s_surface != EGL_NO_SURFACE){
		GpuTimerFrame();
		uint64_t t0 = PS4_PerfGLBegin();
		eglSwapBuffers(s_display, s_surface);
		PS4_PerfGLEnd(PS4_GL_SWAP, t0, 0);
	}
	PS4_PerfFrame();
}

// frames have run for a while with this configuration: it works
extern "C" void
PS4GL_ConfirmConfig(void)
{
	static bool done;
	if(done || !s_cfgUsed)
		return;
	done = true;
	PigletMarker(false, 0);
	PS4_Log("[gl] Piglet settings %d confirmed", s_cfgLevel);
}

extern "C" unsigned
PS4GL_PollError(void)
{
	GLenum first = glGetError(), e;
	int n = 0;
	if(first != GL_NO_ERROR)
		while((e = glGetError()) != GL_NO_ERROR && ++n < 64);
	return first;
}

extern "C" int
PS4GL_HaveShaderCompiler(void)
{
	return s_shaccModule >= 0;
}

const char *
PS4GL_GetError(void)
{
	// with reVC's memory settings: the next start goes without them
	static char withNote[1024];
	if(s_cfgUsed && !s_initOk){
		snprintf(withNote, sizeof(withNote), "%s\n\nStart reVC again: it then tries the graphics with other memory settings.", s_glError);
		return withNote;
	}
	return s_glError;
}

const char *
PS4GL_GetShaccPathsTried(void)
{
	return s_shaccTried;
}

// glad's loader: wrappers of the functions the Piglet stub exports (called
// through the PLT, as other PS4 homebrew calls Piglet), then eglGetProcAddress
#include "ps4_glprocs.inc"
struct GlProc { const char *name; void *addr; };
static const GlProc s_glProcs[] = {
	PS4_GLPROCS
	{ NULL, NULL }
};

extern "C" void *
PS4GL_GetProcAddress(const char *name)
{
	for(const GlProc *p = s_glProcs; p->name; p++)
		if(strcmp(p->name, name) == 0)
			return p->addr;
	return (void*)eglGetProcAddress(name);
}

extern "C" void
PS4GL_ShaderError(const char *what, const char *log)
{
	PS4_Log("[gl] shader error (%s): %s", what, log ? log : "");
	char msg[2048];
	snprintf(msg, sizeof(msg), "A shader failed to compile (%s).\n\n%s", what, log ? log : "");
	PS4_FatalError("Graphics error", msg);
}
