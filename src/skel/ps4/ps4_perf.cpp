// ps4_perf.cpp -- where the frame time goes, in the log every 2 seconds:
// frames per second, the time of each part of the game's frame (PS4_PhaseBegin
// / PS4_PhaseEnd in core/main.cpp), and the calls into the GL driver that can
// be slow on Piglet (texture and buffer allocation, uploads, draws), counted
// and timed by the GL wrappers (ps4_gl.cpp), plus the streaming memory.

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "common.h"
#include "Renderer.h"
#include "Streaming.h"
#include "ps4_platform.h"

#if defined(__FreeBSD__)
extern "C" uint64_t sceKernelReadTsc(void);
extern "C" uint64_t sceKernelGetTscFrequency(void);
static uint64_t Ticks(void) { return sceKernelReadTsc(); }
static double TicksPerMs(void)
{
	static double f;
	if(f == 0.0) f = sceKernelGetTscFrequency() / 1000.0;
	return f;
}
#else
static uint64_t Ticks(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec*1000000000ull + ts.tv_nsec;
}
static double TicksPerMs(void) { return 1e6; }
#endif

static const char *s_phaseNames[PS4_NUM_PHASES] = {
	"process", "audio", "renderlist", "scene", "effects", "blur", "2d", "menus+fade", "end"
};
static const char *s_glNames[PS4_NUM_GLSLOTS] = {
	"TexImage", "CompTexImage", "TexStorage", "TexSubImage", "CompTexSubImage", "GenMipmap",
	"BufferData", "BufferSubData", "DrawElements", "DrawArrays", "CopyTexSubImage",
	"ReadPixels", "Clear", "GetError", "GetInteger", "Compile+Link", "Swap"
};

static uint64_t s_phaseStart[PS4_NUM_PHASES];
static uint64_t s_phaseTicks[PS4_NUM_PHASES];
static uint64_t s_glTicks[PS4_NUM_GLSLOTS];
static uint32_t s_glCalls[PS4_NUM_GLSLOTS];
static uint64_t s_glBytes;	// glBufferData / BufferSubData sizes
static uint64_t s_periodStart;
static uint32_t s_frames;
static double s_gpuMs, s_gpuWorst;	// the GPU's frame times read back this period
static uint32_t s_gpuFrames;

extern "C" void
PS4_PerfGPU(double ms)
{
	s_gpuMs += ms;
	s_gpuFrames++;
	if(ms > s_gpuWorst)
		s_gpuWorst = ms;
}
static uint64_t s_worstFrame, s_lastFrame;
extern uint32 gPS4TinyCulled;	// Renderer.cpp
static uint64_t s_prevPhase[PS4_NUM_PHASES], s_prevSwap;	// at the last frame's end

extern "C" void
PS4_PhaseBegin(int phase)
{
	s_phaseStart[phase] = Ticks();
}

extern "C" void
PS4_PhaseEnd(int phase)
{
	s_phaseTicks[phase] += Ticks() - s_phaseStart[phase];
}

extern "C" uint64_t
PS4_PerfGLBegin(void)
{
	return Ticks();
}

extern "C" void
PS4_PerfGLEnd(int slot, uint64_t start, uint64_t bytes)
{
	s_glTicks[slot] += Ticks() - start;
	s_glCalls[slot]++;
	s_glBytes += bytes;
}

// once per frame, from the swap
extern "C" void
PS4_PerfFrame(void)
{
	uint64_t now = Ticks();
	if(s_periodStart == 0){
		s_periodStart = s_lastFrame = now;
		return;
	}
	if(now - s_lastFrame > s_worstFrame)
		s_worstFrame = now - s_lastFrame;
	{
		// a slow frame (the first 10): where its time went. If its parts
		// don't add up, the time was outside the game's frame (or the clock)
		static int slowLogged;
		double frameMs = (now - s_lastFrame) / TicksPerMs();
		if(frameMs > 200.0 && slowLogged < 10 && s_frames > 0){
			slowLogged++;
			char line[512];
			int n = snprintf(line, sizeof(line), "[perf] slow frame %.0f ms:", frameMs);
			double sum = 0.0;
			for(int i = 0; i < PS4_NUM_PHASES; i++){
				double p = (s_phaseTicks[i] - s_prevPhase[i]) / TicksPerMs();
				sum += p;
				if(p >= 1.0)
					n += snprintf(line+n, sizeof(line)-n, " %s %.0f", s_phaseNames[i], p);
			}
			double swap = (s_glTicks[PS4_GL_SWAP] - s_prevSwap) / TicksPerMs();
			snprintf(line+n, sizeof(line)-n, " swap %.0f | unaccounted %.0f", swap, frameMs - sum - swap);
			PS4_Log("%s", line);
		}
		memcpy(s_prevPhase, s_phaseTicks, sizeof(s_prevPhase));
		s_prevSwap = s_glTicks[PS4_GL_SWAP];
	}
	s_lastFrame = now;
	s_frames++;
	double ms = (now - s_periodStart) / TicksPerMs();
	if(ms < 2000.0)
		return;
	PS4GL_ConfirmConfig();

	char line[1024];
	int n = snprintf(line, sizeof(line), "[perf] %.1f fps (worst frame %.0f ms)",
		s_frames * 1000.0 / ms, s_worstFrame / TicksPerMs());
	if(s_gpuFrames)
		n += snprintf(line+n, sizeof(line)-n, " | GPU %.1f ms a frame (worst %.0f)",
			s_gpuMs / s_gpuFrames, s_gpuWorst);
	n += snprintf(line+n, sizeof(line)-n, " | draw distance %.3f", CRenderer::ms_lodDistScale);
	n += snprintf(line+n, sizeof(line)-n, " | small objects culled %.0f", (double)gPS4TinyCulled / s_frames);
	gPS4TinyCulled = 0;
	n += snprintf(line+n, sizeof(line)-n, " | per frame ms:");
	for(int i = 0; i < PS4_NUM_PHASES; i++)
		if(s_phaseTicks[i])
			n += snprintf(line+n, sizeof(line)-n, " %s %.1f", s_phaseNames[i],
				s_phaseTicks[i] / TicksPerMs() / s_frames);
	PS4_Log("%s", line);

	n = snprintf(line, sizeof(line), "[perf] GL per frame (calls/ms):");
	for(int i = 0; i < PS4_NUM_GLSLOTS; i++)
		if(s_glCalls[i])
			n += snprintf(line+n, sizeof(line)-n, " %s %.1f/%.2f", s_glNames[i],
				(double)s_glCalls[i] / s_frames, s_glTicks[i] / TicksPerMs() / s_frames);
	n += snprintf(line+n, sizeof(line)-n, " | buffer data %.0f KB/frame",
		s_glBytes / 1024.0 / s_frames);
	PS4_Log("%s", line);

	// the heap and GL error only every 30 s: glGetError can make Piglet wait
	// for the GPU (a 650-700 ms frame every 2 s while it was here)
	static int reports;
	if(++reports % 15 == 1){
		uint64_t t0 = Ticks();
		size_t total = 0, used = 0;
		PS4_MemStats(&total, &used);
		unsigned err = PS4GL_PollError();
		PS4_Log("[perf] streamed models %zu KB, %d requested | heap %zu MB used | GL error 0x%x (checking took %.1f ms)",
			(size_t)CStreaming::ms_memoryUsed >> 10, (int)CStreaming::ms_numModelsRequested,
			used >> 20, err, (Ticks() - t0) / TicksPerMs());
	}else
		PS4_Log("[perf] streamed models %zu KB, %d requested",
			(size_t)CStreaming::ms_memoryUsed >> 10, (int)CStreaming::ms_numModelsRequested);

	memset(s_phaseTicks, 0, sizeof(s_phaseTicks));
	memset(s_glTicks, 0, sizeof(s_glTicks));
	memset(s_prevPhase, 0, sizeof(s_prevPhase));
	s_prevSwap = 0;
	memset(s_glCalls, 0, sizeof(s_glCalls));
	s_glBytes = 0;
	s_frames = 0;
	s_gpuMs = s_gpuWorst = 0.0;
	s_gpuFrames = 0;
	s_worstFrame = 0;
	s_periodStart = Ticks();
	// the report's own time isn't the game's: the next frame starts now
	s_lastFrame = s_periodStart;
}
