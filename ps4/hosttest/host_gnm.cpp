// host_gnm.cpp -- the GNM build's graphics on the host (make -C ps4/hosttest
// HOST_GNM=1 -> build/revc-host-gnm): the real driver (ps4/gnm/src/ps4gl.cpp)
// and the real platform file (src/skel/ps4/ps4_gnm.cpp, with its precompiled
// shaders), over stand-ins for VideoOut and the GNM driver. Nothing is drawn:
// a "GPU" thread walks every submitted command buffer and
//   - executes what the driver relies on: end-of-pipe label writes (the frame
//     and wait fences) and DMA_DATA fills;
//   - checks every draw's targets and shaders against the driver's live video
//     memory (ps4glHostCheckRange): colour target (base + slice), depth
//     target, scissor inside both, shader code. The driver itself checks each
//     T#, V# and index buffer when built with PS4GL_HOSTCHECK (this build);
//   - reports packets it doesn't know.
// So the game runs through the driver's CPU side (upload arenas, command
// buffers, texture layouts, fences, frame splits) under ASan, as on a PS4.
//
//   HOST_SECONDS=N     exit after N seconds (as host_gl.cpp)
//   HOST_FRAMES=N      exit after N frames
//   HOST_GPU_US=N      how long the "GPU" takes per submission (default 3000):
//                      the CPU really waits on the fences
// Problems are logged as "[gnmcheck] ..." in revc.log; the totals at exit.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/mman.h>
#include <deque>
#include <vector>

#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/GnmDriver.h>

#include "ps4_platform.h"
#include "ps4gl.h"

extern "C" int ps4glHostCheckRange(uint64_t addr, uint64_t bytes);	// ps4gl.cpp, PS4GL_HOSTCHECK
extern "C" uint64_t sceKernelGetProcessTime(void);

// ---------------------------------------------------------------------------
// direct memory: one mapping below 2^40 (as the GPU's 40-bit addresses)
// ---------------------------------------------------------------------------
static off_t s_dmemNext;

extern "C" size_t sceKernelGetDirectMemorySize() { return (size_t)5 << 30; }

extern "C" int32_t
sceKernelAllocateDirectMemory(off_t, off_t, size_t len, size_t, int32_t, off_t *physOut)
{
	*physOut = s_dmemNext;
	s_dmemNext += (off_t)len;
	return 0;
}

extern "C" int32_t
sceKernelMapDirectMemory(void **addr, size_t len, int32_t, int32_t, off_t, size_t)
{
	// The GPU sees 40-bit addresses (the driver encodes them so); under ASan the
	// only free room below 2^40 is its "low memory", under 0x7fff8000
	static uintptr_t hint = 0x10000000ull;
	void *p = mmap((void*)hint, len, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE|MAP_FIXED_NOREPLACE, -1, 0);
	if(p == MAP_FAILED || (uintptr_t)p + len > (1ull << 40)){
		PS4_Log("[gnmcheck] can't map %zu MB of 'direct memory' below 2^40 at 0x%llx", len >> 20, (unsigned long long)hint);
		return -1;
	}
	hint = (uintptr_t)p + ((len + 0xFFFFFFull) & ~0xFFFFFFull);
	*addr = p;
	return 0;
}

extern "C" int32_t sceKernelIsNeoMode(void) { return 0; }
extern "C" int32_t sceKernelCreateEqueue(OrbisKernelEqueue *q, const char *) { *q = 1; return 0; }

// ---------------------------------------------------------------------------
// video out: flips "happen" when the GPU thread reaches them
// ---------------------------------------------------------------------------
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cond = PTHREAD_COND_INITIALIZER;
static int s_flipsDone;

extern "C" int32_t sceVideoOutOpen(OrbisUserServiceUserId, int32_t, int32_t, const void *) { return 1; }
extern "C" int32_t sceVideoOutAddFlipEvent(OrbisKernelEqueue, int32_t, void *) { return 0; }
extern "C" void sceVideoOutSetBufferAttribute(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) {}
extern "C" int32_t sceVideoOutRegisterBuffers(int32_t, int32_t, void * const *, int32_t n, const OrbisVideoOutBufferAttribute *) { return 0; }
extern "C" int32_t sceVideoOutSetFlipRate(int32_t, int32_t) { return 0; }

extern "C" int32_t
sceKernelWaitEqueue(OrbisKernelEqueue, OrbisKernelEvent *, int32_t, int32_t *out, OrbisKernelUseconds *timeout)
{
	pthread_mutex_lock(&s_lock);
	struct timespec until;
	clock_gettime(CLOCK_REALTIME, &until);
	uint64_t us = timeout ? *timeout : 1000000;
	until.tv_sec += us / 1000000;
	until.tv_nsec += (us % 1000000) * 1000;
	if(until.tv_nsec >= 1000000000){ until.tv_sec++; until.tv_nsec -= 1000000000; }
	int r = 0;
	while(s_flipsDone == 0 && r == 0)
		r = pthread_cond_timedwait(&s_cond, &s_lock, &until);
	int n = s_flipsDone > 0;
	if(n) s_flipsDone--;
	pthread_mutex_unlock(&s_lock);
	*out = n;
	return n ? 0 : (int32_t)0x80020000 | 60;	// ETIMEDOUT
}

// ---------------------------------------------------------------------------
// the "GPU"
// ---------------------------------------------------------------------------
struct Submission { std::vector<std::pair<uint32_t*, uint32_t>> bufs; bool flip; };
static std::deque<Submission> s_queue;
static pthread_t s_gpu;
static bool s_gpuStarted;
static long s_problems, s_draws, s_submits;
static uint32_t s_ctx[0x400], s_sh[0x100];

#define PROBLEM(...) do{ if(s_problems++ < 200) PS4_Log("[gnmcheck] " __VA_ARGS__); }while(0)

static void
CheckRange(const char *what, uint64_t addr, uint64_t bytes)
{
	if(!ps4glHostCheckRange(addr, bytes))
		PROBLEM("%s: 0x%llx + %llu bytes is not inside live video memory", what,
			(unsigned long long)addr, (unsigned long long)bytes);
}

static int
CbBytesPerPixel(uint32_t format)
{
	switch(format){
	case 0x1: return 1;			// 8
	case 0x2: case 0x3: return 2;	// 16, 8_8
	case 0x4: case 0x5: case 0xA: return 4;	// 32, 16_16, 8_8_8_8
	case 0xB: case 0xC: return 8;	// 32_32, 16_16_16_16
	case 0xE: return 16;		// 32_32_32_32
	}
	return 0;
}

static void
CheckDraw(void)
{
	s_draws++;
	// the region drawn: the screen scissor (PA_SC_SCREEN_SCISSOR_BR)
	uint32_t br = s_ctx[0x00D];
	int sw = br & 0xFFFF, sh = br >> 16;
	uint32_t info = s_ctx[0x31C];
	int bpp = CbBytesPerPixel((info >> 2) & 0x1F);
	if(s_ctx[0x08E] & 0xF){	// CB_TARGET_MASK
		if(bpp == 0)
			PROBLEM("draw %ld: colour format 0x%x unknown", s_draws, (info >> 2) & 0x1F);
		uint64_t base = (uint64_t)s_ctx[0x318] << 8;
		uint64_t pitch = ((uint64_t)s_ctx[0x319] + 1) * 8, slice = ((uint64_t)s_ctx[0x31A] + 1) * 64;
		CheckRange("colour target", base, slice * (bpp ? bpp : 4));
		if((uint64_t)sw > pitch || (uint64_t)sh * pitch > slice)
			PROBLEM("draw %ld: scissor %dx%d outside the colour target (pitch %llu, %llu rows)", s_draws, sw, sh,
				(unsigned long long)pitch, (unsigned long long)(slice / pitch));
	}
	if(s_ctx[0x010] & 3){	// DB_Z_INFO format: depth on
		uint64_t rbase = (uint64_t)s_ctx[0x012] << 8, wbase = (uint64_t)s_ctx[0x014] << 8;
		uint64_t slice = ((uint64_t)s_ctx[0x017] + 1) * 64;
		uint32_t size = s_ctx[0x016];
		uint64_t pitch = ((size & 0x7FF) + 1) * 8, rows = (((size >> 11) & 0x7FF) + 1) * 8;
		CheckRange("depth target (read)", rbase, slice * 4);
		CheckRange("depth target (write)", wbase, slice * 4);
		if((uint64_t)sw > pitch || (uint64_t)sh > rows || pitch * rows > slice)
			PROBLEM("draw %ld: scissor %dx%d outside the depth target (%llux%llu, slice %llu)", s_draws, sw, sh,
				(unsigned long long)pitch, (unsigned long long)rows, (unsigned long long)slice);
	}
	// shader code (SPI_SHADER_PGM_LO/HI_VS, _PS)
	CheckRange("vertex shader code", ((uint64_t)s_sh[0x48] << 8) | ((uint64_t)(s_sh[0x49] & 0xFF) << 40), 256);
	CheckRange("pixel shader code", ((uint64_t)s_sh[0x08] << 8) | ((uint64_t)(s_sh[0x09] & 0xFF) << 40), 256);
}

// check: at submission, on the driver's thread (the driver's memory map is only
// consistent there); run: later, on the GPU thread (label writes and fills)
static void
Execute(uint32_t *cmd, uint32_t bytes, bool check, bool run)
{
	static bool unknownSaid[256];
	uint32_t *p = cmd, *end = cmd + bytes / 4;
	while(p < end){
		uint32_t h = *p;
		uint32_t type = h >> 30;
		if(type == 2){ p++; continue; }	// type-2 filler
		if(type != 3){
			if(check) PROBLEM("packet type %u (0x%08x) at dword %ld", type, h, (long)(p - cmd));
			return;
		}
		uint32_t op = (h >> 8) & 0xFF, n = ((h >> 16) & 0x3FFF) + 1;
		uint32_t *b = p + 1;
		if(b + n > end){
			if(check) PROBLEM("packet 0x%02x runs past the end of the command buffer", op);
			return;
		}
		switch(op){
		case 0x10:	// NOP (and the driver's flip marker)
			break;
		case 0x69:	// SET_CONTEXT_REG
			if(check)
				for(uint32_t i = 1; i < n; i++)
					if(b[0] + i - 1 < 0x400) s_ctx[b[0] + i - 1] = b[i];
					else PROBLEM("context register 0x%x", 0xA000 + b[0] + i - 1);
			break;
		case 0x76:	// SET_SH_REG
			if(check)
				for(uint32_t i = 1; i < n; i++)
					if(b[0] + i - 1 < 0x100) s_sh[b[0] + i - 1] = b[i];
			break;
		case 0x79:	// SET_UCONFIG_REG
			break;
		case 0x2F:	// NUM_INSTANCES
			break;
		case 0x2D:	// DRAW_INDEX_AUTO
			if(check) CheckDraw();
			break;
		case 0x46:	// EVENT_WRITE
		case 0x43:	// SURFACE_SYNC
			break;
		case 0x47: {	// EVENT_WRITE_EOP
			uint64_t a = b[1] | ((uint64_t)(b[2] & 0xFFFF) << 32);
			uint32_t sel = (b[2] >> 29) & 7;
			if(check){
				CheckRange("end-of-pipe label", a, 4);
				if(sel != 1) PROBLEM("EVENT_WRITE_EOP data select %u", sel);
			}
			if(run && sel == 1){
				__sync_synchronize();
				*(volatile uint32_t*)(uintptr_t)a = b[3];
			}
			break;
		}
		case 0x50: {	// DMA_DATA: the driver only fills
			uint64_t dst = b[3] | ((uint64_t)b[4] << 32);
			uint32_t count = b[5] & 0x1FFFFF;
			if(check) CheckRange("DMA fill", dst, count);
			if(run){
				uint32_t *d = (uint32_t*)(uintptr_t)dst;
				for(uint32_t i = 0; i < count / 4; i++) d[i] = b[1];
			}
			break;
		}
		default:
			if(check && !unknownSaid[op]){
				unknownSaid[op] = true;
				PROBLEM("packet 0x%02x not known to the host GPU", op);
			}
		}
		p = b + n;
	}
}

static void*
GpuThread(void*)
{
	const char *us = getenv("HOST_GPU_US");
	unsigned delay = us ? (unsigned)atoi(us) : 3000;
	pthread_mutex_lock(&s_lock);
	for(;;){
		while(s_queue.empty())
			pthread_cond_wait(&s_cond, &s_lock);
		Submission s = s_queue.front();
		pthread_mutex_unlock(&s_lock);
		if(delay) usleep(delay);
		for(auto &b : s.bufs)
			Execute(b.first, b.second, false, true);
		pthread_mutex_lock(&s_lock);
		s_queue.pop_front();
		if(s.flip) s_flipsDone++;
		pthread_cond_broadcast(&s_cond);
	}
	return NULL;
}

static int32_t
Submit(uint32_t count, void *dcb[], uint32_t *sizes, bool flip)
{
	Submission s;
	s.flip = flip;
	for(uint32_t i = 0; i < count; i++){
		if(sizes[i] & 3 || sizes[i] == 0)
			PROBLEM("command buffer of %u bytes", sizes[i]);
		CheckRange("command buffer", (uintptr_t)dcb[i], sizes[i]);
		Execute((uint32_t*)dcb[i], sizes[i], true, false);
		s.bufs.push_back({ (uint32_t*)dcb[i], sizes[i] });
	}
	pthread_mutex_lock(&s_lock);
	if(!s_gpuStarted){
		s_gpuStarted = true;
		pthread_create(&s_gpu, NULL, GpuThread, NULL);
	}
	s_submits++;
	s_queue.push_back(s);
	pthread_cond_broadcast(&s_cond);
	pthread_mutex_unlock(&s_lock);
	return 0;
}

extern "C" int32_t
sceGnmSubmitCommandBuffers(uint32_t count, void *dcb[], uint32_t *sizes, void *[], uint32_t *)
{
	return Submit(count, dcb, sizes, false);
}

extern "C" int32_t
sceGnmSubmitAndFlipCommandBuffers(uint32_t count, void *dcb[], uint32_t *sizes, void *[], uint32_t *,
	uint32_t, uint32_t, uint32_t, uint64_t)
{
	int32_t r = Submit(count, dcb, sizes, true);
	static long frames;
	frames++;
	double now = sceKernelGetProcessTime() / 1e6;
	const char *maxT = getenv("HOST_SECONDS"), *maxF = getenv("HOST_FRAMES");
	if((maxT && now >= atof(maxT)) || (maxF && frames >= atol(maxF))){
		PS4_Log("[gnmcheck] %.1f s, %ld frames, %ld submissions, %ld draws checked: %ld problems", now, frames,
			s_submits, s_draws, s_problems);
		PS4_Log("[host] %.1f s, %ld frames: done", now, frames);
		PS4_LogFlush();
		_exit(s_problems ? 3 : 0);
	}
	return r;
}

extern "C" int32_t sceGnmSubmitDone(void) { return 0; }

// What the console's function writes isn't known here: a NOP of the full size
// it may use (the driver accounts for 256 dwords)
extern "C" int32_t
sceGnmDrawInitDefaultHardwareState350(uint32_t *cmd, uint32_t numdwords)
{
	cmd[0] = 0xC0001000u | ((numdwords - 2) << 16);
	for(uint32_t i = 1; i < numdwords; i++) cmd[i] = 0;
	return (int32_t)numdwords;
}

