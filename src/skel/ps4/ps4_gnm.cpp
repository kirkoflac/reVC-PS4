// ps4_gnm.cpp -- the GNM build's graphics (make -C ps4 GNM=1): PS4GL_GNM
// (ps4/gnm, a GLES2-style driver straight on GNM) in place of Piglet, so
// reVC can run as a game (param.sfo CATEGORY gd): Piglet only starts in an
// application (gde), its eglGetDisplay gives EGL_NO_DISPLAY in a game.
//
// The same API as ps4_gl.cpp (ps4_platform.h, ps4_glfw.h), selected by the
// Makefile instead of it. Differences:
//  - no modules to load, no EGL: ps4glInit(0) opens the video output at
//    1920x1080 and takes a 1 GiB video memory pool (direct memory);
//  - no shader compiler on the console: glShaderSource is --wrap'ed (the
//    Makefile) to __wrap_glShaderSource below, which looks the source up by
//    its hash among the shader binaries built into the eboot
//    (ps4/gnm/tools/revcshaders.py, from ps4/gnm/revc) and loads it with
//    glShaderBinary. Every caller (librw through glad, the set-up screen,
//    the intro player, the present pass) goes through it. A source without
//    a binary is dumped and receives a stage-compatible fallback after
//    boot (the first multipart RenderWare program must load exactly);
//  - the driver keeps its state in globals (no per-thread context): it is
//    started on the main thread and used by the game thread, one at a time,
//    so the context hand-off is nothing;
//  - the [perf] wrappers time the same calls as ps4_glprocs.inc does on
//    Piglet, calling the driver through the address ps4glGetProcAddress
//    gives (a function the driver doesn't have stays NULL for glad, as
//    eglGetProcAddress would).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>

#include "ps4gl.h"
#include "ps4_platform.h"

#ifndef GL_SHADER_TYPE
#define GL_SHADER_TYPE 0x8B4F
#endif
#define GL_TIME_ELAPSED_EXT_ 0x88BF
#define GL_QUERY_RESULT_EXT_ 0x8866
#define GL_QUERY_RESULT_AVAILABLE_EXT_ 0x8867

static bool s_initDone, s_initOk;
static char s_glError[512];

// the shader binaries (generated: build/<variant>/obj/gnm_shaders.cpp)
struct PS4GnmShaderBlob { uint64_t hash; int stage; const uint8_t *data; size_t size; };
extern "C" const PS4GnmShaderBlob g_PS4GnmShaders[];
extern "C" const int g_PS4GnmNumShaders;

// Driver lines are rare (start-up, warnings, a stats line every 600 frames):
// each one goes to disk at once, so a hang or a kill keeps the last one.
static void
DriverLog(const char *line)
{
	PS4_Log("[ps4gl] %s", line);
	int fd = PS4_LogFd();
	if(fd >= 0) fsync(fd);
}

// Until the first frame is on screen, a heartbeat every 2 s: a log that ends
// with heartbeats is a hang at the last [boot]/[ps4gl] line; one that ends
// without them is the process killed there.
static volatile int s_firstPresentDone;
static void *
StartupHeartbeat(void *)
{
	for(int t = 2; t <= 120 && !s_firstPresentDone; t += 2){
		usleep(2000000);
		if(s_firstPresentDone) break;
		PS4_Log("[alive] %d s, first frame not shown yet", t);
		int fd = PS4_LogFd();
		if(fd >= 0) fsync(fd);
	}
	return NULL;
}

extern "C" const uint64_t g_PS4FallbackWorld, g_PS4FallbackScreen, g_PS4FallbackFlat;
static bool s_loadingFirstCore, s_coreLinked;

extern "C" uint64_t sceKernelGetProcessTime(void);
static const size_t s_videoPoolBytes = (size_t)1 << 30;
static unsigned s_drawCalls, s_uploadCalls;

extern "C" void
PS4_GnmBoot(const char *label)
{
	static unsigned stage;
	PS4_Log("[boot] stage %u %s", ++stage, label);
	int fd = PS4_LogFd();
	if(fd >= 0) fsync(fd);
}

static void LogMissingFunctions(void);

extern "C" int
PS4GL_Init(int *width, int *height)
{
	if(s_initDone){
		if(width) *width = 1920;
		if(height) *height = 1080;
		return s_initOk;
	}
	s_initDone = true;
	ps4glSetLogCallback(DriverLog);
	{
		size_t d, f;
		PS4_MemFree(&d, &f);
		PS4_Log("[gl] PS4GL_GNM: free before ps4glInit: %zu MB direct (largest block), %zu MB flexible", d>>20, f>>20);
	}
	{
		pthread_t hb;
		if(pthread_create(&hb, NULL, StartupHeartbeat, NULL) == 0) pthread_detach(hb);
	}
	PS4_GnmBoot("enter ps4glInit");
	if(!ps4glInit(s_videoPoolBytes)){
		snprintf(s_glError, sizeof(s_glError),
			"The GNM graphics driver (PS4GL_GNM) didn't start: no video output or not 1 GB of video memory. See " PS4_DATA_DIR "/revc.log.");
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	PS4_GnmBoot("video output and GPU pool ready");
	PS4_Log("[gl] GL_VENDOR %s", (const char*)glGetString(GL_VENDOR));
	PS4_Log("[gl] GL_RENDERER %s", (const char*)glGetString(GL_RENDERER));
	PS4_Log("[gl] GL_VERSION %s", (const char*)glGetString(GL_VERSION));
	PS4_Log("[gl] GL_EXTENSIONS %s", (const char*)glGetString(GL_EXTENSIONS));
	PS4_Log("[gl] %d precompiled shaders built in, PS4 Pro mode: %s", g_PS4GnmNumShaders,
		ps4glIsProMode() ? "on" : "off");
	LogMissingFunctions();
	if(width) *width = 1920;
	if(height) *height = 1080;
	s_initOk = true;
	return 1;
}

// PS4GL_GNM has no per-thread context: nothing to hand over
extern "C" void
PS4GL_ReleaseCurrent(void)
{
	PS4_Log("[gl] PS4GL_GNM: no context to release (one renderer thread at a time)");
}

extern "C" int
PS4GL_MakeCurrent(void)
{
	if(!s_initOk)
		return 0;
	PS4_Log("[gl] PS4GL_GNM: rendering from this thread");
	return 1;
}

// ---------------------------------------------------------------------------
// [perf]: the calls ps4_glprocs.inc times on Piglet, through the driver's
// own addresses
// ---------------------------------------------------------------------------

#define TIMED(ret, name, slot, bytes, params, args) \
	typedef ret (*name##_t) params; \
	static name##_t p_##name; \
	static ret w_##name params { uint64_t t0 = PS4_PerfGLBegin(); \
		struct End { uint64_t t0; uint64_t b; ~End(){ PS4_PerfGLEnd(slot, t0, b); } } end = { t0, (uint64_t)(bytes) }; \
		return p_##name args; }

// Direct platform calls and glad pointers enter the same wrapper exactly once.
#define COUNTED(name, slot, counter, increment, params, args) \
	extern "C" void __real_##name params; \
	extern "C" void __wrap_##name params { \
		counter += (increment); \
		uint64_t start = PS4_PerfGLBegin(); \
		__real_##name args; \
		PS4_PerfGLEnd(slot, start, 0); }

COUNTED(glTexImage2D, PS4_GL_TEXIMAGE, s_uploadCalls, pixels != NULL, (GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels), (target, level, internalformat, width, height, border, format, type, pixels))
COUNTED(glCompressedTexImage2D, PS4_GL_COMPTEXIMAGE, s_uploadCalls, data != NULL, (GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const void *data), (target, level, internalformat, width, height, border, imageSize, data))
TIMED(void, glTexStorage2DEXT, PS4_GL_TEXSTORAGE, 0, (GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height), (target, levels, internalformat, width, height))
COUNTED(glTexSubImage2D, PS4_GL_TEXSUBIMAGE, s_uploadCalls, pixels != NULL, (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels), (target, level, xoffset, yoffset, width, height, format, type, pixels))
COUNTED(glCompressedTexSubImage2D, PS4_GL_COMPTEXSUBIMAGE, s_uploadCalls, data != NULL, (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void *data), (target, level, xoffset, yoffset, width, height, format, imageSize, data))
TIMED(void, glGenerateMipmap, PS4_GL_GENMIPMAP, 0, (GLenum target), (target))
TIMED(void, glBufferData, PS4_GL_BUFFERDATA, size, (GLenum target, GLsizeiptr size, const void *data, GLenum usage), (target, size, data, usage))
TIMED(void, glBufferSubData, PS4_GL_BUFFERSUBDATA, size, (GLenum target, GLintptr offset, GLsizeiptr size, const void *data), (target, offset, size, data))
COUNTED(glDrawElements, PS4_GL_DRAWELEMENTS, s_drawCalls, 1, (GLenum mode, GLsizei count, GLenum type, const void *indices), (mode, count, type, indices))
COUNTED(glDrawArrays, PS4_GL_DRAWARRAYS, s_drawCalls, 1, (GLenum mode, GLint first, GLsizei count), (mode, first, count))
TIMED(void, glCopyTexSubImage2D, PS4_GL_COPYTEXSUBIMAGE, 0, (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height), (target, level, xoffset, yoffset, x, y, width, height))
TIMED(void, glReadPixels, PS4_GL_READPIXELS, 0, (GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels), (x, y, width, height, format, type, pixels))
TIMED(void, glClear, PS4_GL_CLEAR, 0, (GLbitfield mask), (mask))
TIMED(GLenum, glGetError, PS4_GL_GETERROR, 0, (void), ())
TIMED(void, glGetIntegerv, PS4_GL_GETINTEGER, 0, (GLenum pname, GLint *data), (pname, data))
TIMED(GLboolean, glIsEnabled, PS4_GL_GETINTEGER, 0, (GLenum cap), (cap))
TIMED(void, glGetVertexAttribiv, PS4_GL_GETINTEGER, 0, (GLuint index, GLenum pname, GLint *params), (index, pname, params))
typedef void (*glLinkProgram_t)(GLuint);
static glLinkProgram_t p_glLinkProgram;
static void w_glLinkProgram(GLuint program)
{
	uint64_t t0 = PS4_PerfGLBegin();
	p_glLinkProgram(program);
	if(s_loadingFirstCore){
		GLint linked = 0;
		glGetProgramiv(program, GL_LINK_STATUS, &linked);
		s_coreLinked = linked != 0;
		if(s_coreLinked) PS4_GnmBoot("first core program linked");
		s_loadingFirstCore = false;
	}
	PS4_PerfGLEnd(PS4_GL_COMPILELINK, t0, 0);
}

extern "C" void __wrap_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length);

struct GlProc { const char *name; void **driver; void *wrapper; };
#define DIRECT(name) { #name, NULL, (void*)&__wrap_##name }
#define P(name) { #name, (void**)&p_##name, (void*)&w_##name }
static GlProc s_timed[] = {
	DIRECT(glTexImage2D), DIRECT(glCompressedTexImage2D), P(glTexStorage2DEXT), DIRECT(glTexSubImage2D),
	DIRECT(glCompressedTexSubImage2D), P(glGenerateMipmap), P(glBufferData), P(glBufferSubData),
	DIRECT(glDrawElements), DIRECT(glDrawArrays), P(glCopyTexSubImage2D), P(glReadPixels), P(glClear),
	P(glGetError), P(glGetIntegerv), P(glIsEnabled), P(glGetVertexAttribiv), P(glLinkProgram),
	{ NULL, NULL, NULL }
};
#undef P

extern "C" void *
PS4GL_GetProcAddress(const char *name)
{
	if(strcmp(name, "glShaderSource") == 0)
		return (void*)&__wrap_glShaderSource;
	for(GlProc *p = s_timed; p->name; p++)
		if(strcmp(p->name, name) == 0){
			if(!p->driver) return p->wrapper;
			if(*p->driver == NULL)
				*p->driver = ps4glGetProcAddress(name);
			return *p->driver ? p->wrapper : NULL;
		}
	return ps4glGetProcAddress(name);
}

// The GL functions reVC's PS4 paths call that the driver doesn't have
// (glad leaves them NULL: calling one crashes). Logged once at the start.
static void
LogMissingFunctions(void)
{
	static const char *const used[] = {
		"glActiveTexture", "glAttachShader", "glBindAttribLocation", "glBindBuffer",
		"glBindFramebuffer", "glBindRenderbuffer", "glBindTexture", "glBlendEquation",
		"glBlendFunc", "glBlendFuncSeparate", "glBufferData", "glBufferSubData",
		"glCheckFramebufferStatus", "glClear", "glClearColor", "glClearDepthf",
		"glColorMask", "glCompileShader", "glCompressedTexImage2D", "glCompressedTexSubImage2D",
		"glCopyTexSubImage2D", "glCreateProgram", "glCreateShader", "glCullFace",
		"glDeleteBuffers", "glDeleteFramebuffers", "glDeleteProgram", "glDeleteRenderbuffers",
		"glDeleteShader", "glDeleteTextures", "glDepthFunc", "glDepthMask", "glDepthRangef",
		"glDisable", "glDisableVertexAttribArray", "glDrawArrays", "glDrawElements",
		"glEnable", "glEnableVertexAttribArray", "glFramebufferRenderbuffer",
		"glFramebufferTexture2D", "glFrontFace", "glGenBuffers", "glGenFramebuffers",
		"glGenRenderbuffers", "glGenTextures", "glGenerateMipmap", "glGetError",
		"glGetFloatv", "glGetIntegerv", "glGetProgramInfoLog", "glGetProgramiv",
		"glGetShaderInfoLog", "glGetShaderiv", "glGetString", "glGetUniformLocation",
		"glGetVertexAttribPointerv", "glGetVertexAttribfv", "glGetVertexAttribiv",
		"glIsEnabled", "glLinkProgram", "glPixelStorei", "glPolygonOffset", "glReadPixels",
		"glRenderbufferStorage", "glScissor", "glShaderBinary", "glTexImage2D",
		"glTexParameteri", "glTexStorage2DEXT", "glTexSubImage2D", "glUniform1f",
		"glUniform1i", "glUniform2f", "glUniform4fv", "glUniform4iv", "glUniformMatrix4fv",
		"glUseProgram", "glVertexAttrib4f", "glVertexAttribPointer", "glViewport",
		NULL
	};
	char line[1024];
	int len = 0, n = 0;
	line[0] = '\0';
	for(int i = 0; used[i]; i++)
		if(ps4glGetProcAddress(used[i]) == NULL){
			n++;
			if(len < (int)sizeof(line) - 1)
				len += snprintf(line + len, sizeof(line) - len, " %s", used[i]);
		}
	PS4_Log("[gl] functions reVC uses that the driver lacks: %s", n ? line : " none");
}

// ---------------------------------------------------------------------------
// Shaders: the precompiled binary for the exact source text
// ---------------------------------------------------------------------------

// FNV-1a 64 of the parts, concatenated (as ps4/gnm/tools/revcshaders.py and
// the host test's REVC_SHADERDUMP)
static uint64_t
SourceHash(GLsizei count, const GLchar *const *string, const GLint *length)
{
	uint64_t h = 0xcbf29ce484222325ULL;
	for(GLsizei i = 0; i < count; i++){
		if(string[i] == NULL) continue;
		size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
		for(size_t k = 0; k < n; k++){
			h ^= (unsigned char)string[i][k];
			h *= 0x100000001b3ULL;
		}
	}
	return h;
}

static const PS4GnmShaderBlob *
FindShader(uint64_t hash, int stage)
{
	int lo = 0, hi = g_PS4GnmNumShaders - 1;
	while(lo <= hi){
		int mid = (lo + hi) / 2;
		const PS4GnmShaderBlob *b = &g_PS4GnmShaders[mid];
		if(b->hash == hash && b->stage == stage)
			return b;
		if(b->hash < hash || (b->hash == hash && b->stage < stage))
			lo = mid + 1;
		else
			hi = mid - 1;
	}
	return NULL;
}

// the first line that says what the shader is (not #version/precision/#define)
static void
SourceExcerpt(char *out, size_t size, GLsizei count, const GLchar *const *string, const GLint *length)
{
	size_t len = 0;
	out[0] = '\0';
	for(GLsizei i = 0; i < count && len + 1 < size; i++){
		if(string[i] == NULL) continue;
		size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
		for(size_t k = 0; k < n && len + 1 < size; k++)
			out[len++] = string[i][k] == '\n' ? ' ' : string[i][k];
	}
	out[len] = '\0';
}

static void
DumpMissing(uint64_t hash, GLsizei count, const GLchar *const *parts, const GLint *length)
{
	char path[128];
	snprintf(path, sizeof(path), PS4_DATA_DIR "/missing_%016llx.glsl", (unsigned long long)hash);
	FILE *file = fopen(path, "wb");
	bool ok = file != NULL;
	if(file){
		for(int i = 0; ok && i < count; i++){
			if(!parts[i]) continue;
			size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(parts[i]);
			ok = fwrite(parts[i], 1, n, file) == n;
		}
		if(fflush(file) || fsync(fileno(file))) ok = false;
		if(fclose(file)) ok = false;
	}
	PS4_Log("[shader-miss] source=%s dump=%s", path, ok ? "ok" : "failed");
}

static bool s_inShaderError;

extern "C" void
__wrap_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length)
{
	if(string == NULL || count <= 0)
		return;
	uint64_t t0 = PS4_PerfGLBegin();
	GLint type = 0;
	glGetShaderiv(shader, GL_SHADER_TYPE, &type);
	int stage = type == GL_FRAGMENT_SHADER ? 1 : 0;
	const char *stageName = stage ? "fragment" : "vertex";
	uint64_t hash = SourceHash(count, string, length);
	const PS4GnmShaderBlob *b = FindShader(hash, stage);
	// Shader::create compiles both multipart stages and links synchronously
	// through glad. Single-string setup, movie and present programs are optional.
	bool core = count > 1;
	if(core && !s_coreLinked) s_loadingFirstCore = true;
	if(!b){
		DumpMissing(hash, count, string, length);
		uint64_t substitute = stage ? g_PS4FallbackFlat : core ? g_PS4FallbackWorld : g_PS4FallbackScreen;
		bool fatal = core && !s_coreLinked;
		PS4_Log("[shader-miss] hash=%016llx stage=%s action=%s fallback=%016llx",
			(unsigned long long)hash, stageName, fatal ? "fatal-first-core" : "substitute",
			(unsigned long long)(fatal ? 0 : substitute));
		if(!fatal)
			b = FindShader(substitute, stage);
	}
	char why[160];
	why[0] = '\0';
	if(b){
		glShaderBinary(1, &shader, 0, b->data, (GLsizei)b->size);
		GLint ok = 0;
		glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
		PS4_Log("[gl] shader %016llx.%s: %zu bytes%s", (unsigned long long)hash, stage ? "frag" : "vert",
			b->size, ok ? "" : ": REJECTED by the driver");
		if(ok){
			PS4_PerfGLEnd(PS4_GL_COMPILELINK, t0, 0);
			return;
		}
		snprintf(why, sizeof(why), "The driver rejected its precompiled binary");
	}else
		snprintf(why, sizeof(why), "No precompiled binary for this source in this build");
	char excerpt[400], log[1024];
	SourceExcerpt(excerpt, sizeof(excerpt), count, string, length);
	snprintf(log, sizeof(log),
		"%s %s shader %016llx.%s (ps4/gnm/revc/src).\n"
		"Its source changed or is new: dump it with the host test (REVC_SHADERDUMP) and rebuild, see ps4/gnm/README.md.\n\n"
		"%.300s", why, stageName, (unsigned long long)hash, stage ? "frag" : "vert", excerpt);
	PS4_Log("[gl] shader %016llx.%s: %s", (unsigned long long)hash, stage ? "frag" : "vert", why);
	PS4_PerfGLEnd(PS4_GL_COMPILELINK, t0, 0);
	// the error screen draws with a shader too: if that one is missing it
	// falls back to the system dialog instead of coming back here
	if(s_inShaderError)
		return;
	s_inShaderError = true;
	PS4GL_ShaderError(stage ? "fragment shader" : "vertex shader", log);
}

extern "C" void
PS4GL_ShaderError(const char *what, const char *log)
{
	PS4_Log("[gl] shader error (%s): %s", what, log ? log : "");
	char msg[2048];
	snprintf(msg, sizeof(msg), "A shader couldn't be loaded (%s).\n\n%s", what, log ? log : "");
	s_inShaderError = true;
	PS4_FatalError("Graphics error", msg);
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

// The GPU's time per frame (GL_EXT_disjoint_timer_query) for the [perf]
// lines, as ps4_gl.cpp: only if the driver has the extension's functions.
typedef void (*GenQueries_t)(GLsizei, GLuint *);
typedef void (*BeginQuery_t)(GLenum, GLuint);
typedef void (*EndQuery_t)(GLenum);
typedef void (*GetQueryuiv_t)(GLuint, GLenum, GLuint *);
typedef void (*GetQueryui64v_t)(GLuint, GLenum, uint64_t *);
static GenQueries_t p_genQueries;
static BeginQuery_t p_beginQuery;
static EndQuery_t p_endQuery;
static GetQueryuiv_t p_getQueryuiv;
static GetQueryui64v_t p_getQueryui64v;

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
		p_genQueries = (GenQueries_t)ps4glGetProcAddress("glGenQueriesEXT");
		p_beginQuery = (BeginQuery_t)ps4glGetProcAddress("glBeginQueryEXT");
		p_endQuery = (EndQuery_t)ps4glGetProcAddress("glEndQueryEXT");
		p_getQueryuiv = (GetQueryuiv_t)ps4glGetProcAddress("glGetQueryObjectuivEXT");
		p_getQueryui64v = (GetQueryui64v_t)ps4glGetProcAddress("glGetQueryObjectui64vEXT");
		s_gpuTimer = exts && strstr(exts, "GL_EXT_disjoint_timer_query") && p_genQueries && p_beginQuery &&
			p_endQuery && p_getQueryuiv && p_getQueryui64v ? 1 : 0;
		if(s_gpuTimer)
			p_genQueries(GPU_QUERIES, s_gpuQuery);
		PS4_Log("[gl] GPU frame timer: %s", s_gpuTimer ? "yes" : "no");
	}
	if(!s_gpuTimer)
		return;
	if(s_gpuCurrent >= 0){
		p_endQuery(GL_TIME_ELAPSED_EXT_);
		s_gpuPending[s_gpuCurrent] = true;
	}
	for(int i = 0; i < GPU_QUERIES; i++){
		if(!s_gpuPending[i])
			continue;
		GLuint available = 0;
		p_getQueryuiv(s_gpuQuery[i], GL_QUERY_RESULT_AVAILABLE_EXT_, &available);
		if(available){
			uint64_t ns = 0;
			p_getQueryui64v(s_gpuQuery[i], GL_QUERY_RESULT_EXT_, &ns);
			PS4_PerfGPU(ns / 1e6);
			s_gpuPending[i] = false;
		}
	}
	int next = (s_gpuCurrent + 1) % GPU_QUERIES;
	if(s_gpuPending[next])
		s_gpuCurrent = -1;
	else{
		p_beginQuery(GL_TIME_ELAPSED_EXT_, s_gpuQuery[next]);
		s_gpuCurrent = next;
	}
}

// Completed presents, measured swap-to-swap. Allocations are the game's
// direct GPU pool and its direct or flexible CPU heap, in MiB.
static void
FrameStats(void)
{
	static uint64_t start, last, longest;
	static unsigned frames;
	uint64_t now = sceKernelGetProcessTime();
	if(last){
		uint64_t dt = now - last;
		if(dt > longest) longest = dt;
		frames++;
	}else{
		start = now;
		s_drawCalls = s_uploadCalls = 0;
	}
	last = now;
	uint64_t elapsed = now - start;
	if(elapsed < 1000000 || !frames) return;
	size_t heap, used, freeDirect, freeFlex;
	PS4_MemStats(&heap, &used);
	PS4_MemFree(&freeDirect, &freeFlex);
	bool directHeap = PS4_MemIsDirect() != 0;
	PS4_Log("[stats] fps=%.1f avg_ms=%.2f max_ms=%.2f draws=%u uploads=%u "
		"direct_reserved_MiB=%zu flexible_reserved_MiB=%zu heap_used_MiB=%zu "
		"direct_largest_free_MiB=%zu flexible_free_MiB=%zu",
		frames * 1e6 / elapsed, elapsed / (1000.0 * frames), longest / 1000.0,
		s_drawCalls, s_uploadCalls, (s_videoPoolBytes + (directHeap ? heap : 0)) >> 20,
		(directHeap ? 0 : heap) >> 20, used >> 20, freeDirect >> 20, freeFlex >> 20);
	start = now;
	frames = longest = s_drawCalls = s_uploadCalls = 0;
}

extern "C" void
PS4GL_SwapBuffers(void)
{
	if(s_initOk){
		GpuTimerFrame();
		uint64_t t0 = PS4_PerfGLBegin();
		static bool presented;
		if(!presented) PS4_GnmBoot("enter first present");
		ps4glSwapBuffers();
		PS4_PerfGLEnd(PS4_GL_SWAP, t0, 0);
		if(!presented){
			PS4_GnmBoot("first present returned");
			s_firstPresentDone = 1;
			presented = true;
		}
		FrameStats();
	}
	PS4_PerfFrame();
}

// (ps4_gl.cpp: Piglet's memory settings fallback; nothing to confirm here)
extern "C" void
PS4GL_ConfirmConfig(void)
{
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

// shaders come precompiled: always there
extern "C" int
PS4GL_HaveShaderCompiler(void)
{
	return 1;
}

const char *
PS4GL_GetError(void)
{
	return s_glError;
}

const char *
PS4GL_GetShaccPathsTried(void)
{
	return "";
}
