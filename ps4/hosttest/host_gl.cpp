// host_gl.cpp -- ps4_gl.cpp's API on the host: an OpenGL ES 2.0 context
// (SDL2/EGL, Mesa) standing in for Piglet, set up the same way: 1920x1080,
// no depth or stencil buffer in the window (librw's PS4 path renders to its
// own FBO), swap interval 0.
//
//   HOST_SHOTS="100,600,..."  frames to save as <HOST_SHOTDIR>/frame_N.ppm
//                             (the default framebuffer, read before the swap:
//                             what the PS4 would show)
//   HOST_FRAMES=N             exit after N frames
//   REVC_SHADERDUMP=dir       also every shader source as it reaches
//                             glShaderSource, as dir/<hash>.vert|.frag: the
//                             exact text the GNM build (ps4/gnm, no run-time
//                             compiler) needs precompiled, under its hash

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <SDL2/SDL.h>
#include <GLES2/gl2.h>

#include "ps4_platform.h"
void HostSaveTest(void);	// host_save.cpp
extern "C" uint64_t sceKernelGetProcessTime(void);

static SDL_Window *s_window;
static SDL_GLContext s_ctx;
static bool s_initDone, s_initOk;
static char s_glError[512];
static long s_frame;

extern "C" int
PS4GL_Init(int *width, int *height)
{
	if(s_initDone){
		if(width) *width = 1920;
		if(height) *height = 1080;
		return s_initOk;
	}
	s_initDone = true;
	if(getenv("HOST_NO_GL")){	// as on a PS4 without Piglet
		snprintf(s_glError, sizeof(s_glError), "The graphics driver (libScePigletv2VSH.sprx) didn't load: 0x80020002");
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	if(SDL_Init(SDL_INIT_VIDEO) != 0){
		snprintf(s_glError, sizeof(s_glError), "SDL_Init: %s", SDL_GetError());
		return 0;
	}
	SDL_SetHint(SDL_HINT_VIDEO_X11_FORCE_EGL, "1");
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
	SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
	SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 8);
	SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
	SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
	SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
	s_window = SDL_CreateWindow("reVC PS4 host test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
		1920, 1080, SDL_WINDOW_OPENGL);
	if(s_window)
		s_ctx = SDL_GL_CreateContext(s_window);
	if(!s_window || !s_ctx){
		snprintf(s_glError, sizeof(s_glError), "SDL GLES2: %s", SDL_GetError());
		PS4_Log("[gl] %s", s_glError);
		return 0;
	}
	SDL_GL_SetSwapInterval(0);
	PS4_Log("[gl] host GLES: %s | %s | %s", glGetString(GL_VERSION), glGetString(GL_RENDERER),
		glGetString(GL_SHADING_LANGUAGE_VERSION));
	if(width) *width = 1920;
	if(height) *height = 1080;
	s_initOk = true;
	return 1;
}

static bool
WantShot(long frame)
{
	const char *s = getenv("HOST_SHOTS");
	while(s && *s){
		char *end;
		long f = strtol(s, &end, 10);
		if(end == s)
			break;
		if(f == frame)
			return true;
		s = *end == ',' ? end + 1 : end;
	}
	return false;
}

static void
SaveShot(long frame)
{
	static unsigned char px[1920*1080*4];
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, 1920, 1080, GL_RGBA, GL_UNSIGNED_BYTE, px);
	const char *dir = getenv("HOST_SHOTDIR");
	char path[512];
	snprintf(path, sizeof(path), "%s/frame_%05ld.ppm", dir ? dir : ".", frame);
	FILE *f = fopen(path, "wb");
	if(!f)
		return;
	fprintf(f, "P6\n1920 1080\n255\n");
	for(int y = 1079; y >= 0; y--)
		for(int x = 0; x < 1920; x++)
			fwrite(&px[(y*1920 + x)*4], 1, 3, f);
	fclose(f);
	PS4_Log("[host] frame %ld saved at %.2f s: %s", frame, sceKernelGetProcessTime()/1e6, path);
}

extern "C" void
PS4GL_ReleaseCurrent(void)
{
	if(s_ctx){
		int r = SDL_GL_MakeCurrent(s_window, NULL);
		PS4_Log("[gl] context released: %d", r);
	}
}

extern "C" int
PS4GL_MakeCurrent(void)
{
	if(!s_ctx)
		return 0;
	int r = SDL_GL_MakeCurrent(s_window, s_ctx);
	PS4_Log("[gl] context made current on this thread: %d", r);
	return r == 0;
}

extern "C" void
PS4GL_SwapBuffers(void)
{
	s_frame++;
	// HOST_SHOTEVERY=seconds: a frame every so often (process time)
	static double nextShot = -1;
	const char *every = getenv("HOST_SHOTEVERY");
	double now = sceKernelGetProcessTime() / 1e6;
	if(WantShot(s_frame) || (every && now >= nextShot)){
		if(every)
			nextShot = now + atof(every);
		SaveShot(s_frame);
	}
	static double nextMem = 5;
	if(now >= nextMem){
		nextMem = now + 5;
		size_t peak = 0, used = 0;
		PS4_MemStats(&peak, &used);
		PS4_Log("[host] %.0f s: heap in use %zu MB, peak %zu MB", now, used>>20, peak>>20);
	}
	const char *maxT = getenv("HOST_SECONDS");
	if(maxT && now >= atof(maxT)){
		PS4_Log("[host] %.1f s, %ld frames, GL error 0x%x: done", now, s_frame, glGetError());
		PS4_LogFlush();
		_exit(0);
	}
	// HOST_SAVEAT=seconds: the game saved to slot 1 then (as the save menu)
	static bool saved;
	const char *saveAt = getenv("HOST_SAVEAT");
	if(saveAt && !saved && now >= atof(saveAt)){
		saved = true;
		HostSaveTest();
	}
	SDL_Event e;
	while(SDL_PollEvent(&e)) {}
	SDL_GL_SwapWindow(s_window);
	PS4_PerfFrame();
	const char *max = getenv("HOST_FRAMES");
	if(max && s_frame >= atol(max)){
		PS4_Log("[host] %ld frames, GL error 0x%x: done", s_frame, glGetError());
		PS4_LogFlush();
		_exit(0);
	}
}

extern "C" void PS4GL_ConfirmConfig(void) {}

extern "C" unsigned
PS4GL_PollError(void)
{
	GLenum first = glGetError(), e;
	int n = 0;
	if(first != GL_NO_ERROR)
		while((e = glGetError()) != GL_NO_ERROR && ++n < 64);
	return first;
}

extern "C" int PS4GL_HaveShaderCompiler(void) { return s_initOk && !getenv("HOST_NO_SHACC"); }
const char *PS4GL_GetError(void) { return s_glError; }
const char *PS4GL_GetShaccPathsTried(void) { return "/data/self/system/common/lib/libSceShaccVSH.sprx"; }

// glShaderSource is --wrap'ed (Makefile): every caller, glad's pointer too
extern "C" void __real_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length);
extern "C" void
__wrap_glShaderSource(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length)
{
	const char *dir = getenv("REVC_SHADERDUMP");
	if(dir && string){
		// the same hash as src/skel/ps4/ps4_gnm.cpp and ps4/gnm/tools/revcshaders.py:
		// FNV-1a 64 of the parts, concatenated
		uint64_t h = 0xcbf29ce484222325ULL;
		for(GLsizei i = 0; i < count; i++){
			if(string[i] == NULL) continue;
			size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
			for(size_t k = 0; k < n; k++){
				h ^= (unsigned char)string[i][k];
				h *= 0x100000001b3ULL;
			}
		}
		GLint type = 0;
		glGetShaderiv(shader, GL_SHADER_TYPE, &type);
		char path[512];
		snprintf(path, sizeof(path), "%s/%016llx.%s", dir, (unsigned long long)h,
			type == GL_FRAGMENT_SHADER ? "frag" : "vert");
		if(FILE *f = fopen(path, "wb")){
			for(GLsizei i = 0; i < count; i++){
				if(string[i] == NULL) continue;
				size_t n = length && length[i] >= 0 ? (size_t)length[i] : strlen(string[i]);
				fwrite(string[i], 1, n, f);
			}
			fclose(f);
		}
	}
	__real_glShaderSource(shader, count, string, length);
}

extern "C" void *
PS4GL_GetProcAddress(const char *name)
{
	if(strcmp(name, "glShaderSource") == 0)
		return (void*)&__wrap_glShaderSource;
	return SDL_GL_GetProcAddress(name);
}

extern "C" void
PS4GL_ShaderError(const char *what, const char *log)
{
	PS4_Log("[gl] shader error (%s): %s", what, log ? log : "");
	char msg[2048];
	snprintf(msg, sizeof(msg), "A shader failed to compile (%s).\n\n%s", what, log ? log : "");
	PS4_FatalError("Graphics error", msg);
}
