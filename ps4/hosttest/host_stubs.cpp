// host_stubs.cpp -- the Sony functions the PS4 layer calls, for the Linux
// test build of the PS4 code (ps4/hosttest). Declared by the toolchain's own
// orbis/ headers, so the signatures are the PS4 build's.
//
// The pad is scripted: HOST_PAD="from-to:mask,from-to:mask,..." (seconds
// since start, button mask in hex, e.g. 0x4000 = CROSS).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <malloc.h>

#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include <orbis/SystemService.h>
#include <orbis/AudioOut.h>
#include <orbis/Sysmodule.h>
#include <orbis/CommonDialog.h>
#include <orbis/MsgDialog.h>

#include "ps4_platform.h"

#define NOT_FOUND 0x80020002u

static uint64_t
NowUs(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}
static uint64_t s_start = NowUs();

extern "C" {

// libkernel
const char *sceKernelGetFsSandboxRandomWord(void) { return NULL; }
uint64_t sceKernelGetProcessTime(void) { return NowUs() - s_start; }
uint32_t sceKernelLoadStartModule(const char *path, size_t, const void *, uint32_t, void *, void *)
{
	return NOT_FOUND;	// no Sony modules on the host (the UI uses its own shader)
}
int sceKernelUsleep(unsigned int us) { return usleep(us); }
int32_t sceKernelDlsym(int32_t, const char *, void **) { return (int32_t)NOT_FOUND; }

// system/user service
int32_t sceSystemServiceHideSplashScreen(void) { return 0; }
int32_t sceSystemServiceParamGetInt(int32_t, int32_t *value) { *value = 1; return 0; }	// English (US)
int32_t sceSystemServiceLoadExec(const char *path, const char *args[])
{
	fprintf(stderr, "[host] sceSystemServiceLoadExec(%s)\n", path);
	return 0;
}
int32_t sceUserServiceInitialize(void *) { return 0; }
int32_t sceUserServiceGetInitialUser(int32_t *user) { *user = 1000; return 0; }
int32_t sceSysmoduleLoadModule(enum OrbisSysModule) { return 0; }
uint32_t sceSysmoduleLoadModuleInternal(enum OrbisSysModuleInternal) { return 0; }

// pad
int32_t scePadInit(void) { return 0; }
int32_t scePadOpen(int32_t, int32_t, int32_t, void *) { return 1; }
int32_t scePadSetVibration(int32_t, const OrbisPadVibeParam *) { return 0; }
int32_t scePadReadState(int32_t, OrbisPadData *data)
{
	memset(data, 0, sizeof(*data));
	data->leftStick.x = data->leftStick.y = 128;
	data->rightStick.x = data->rightStick.y = 128;
	data->connected = 1;
	data->timestamp = NowUs();
	const char *s = getenv("HOST_PAD");
	double t = (NowUs() - s_start) / 1e6;
	while(s && *s){
		double a, b;
		unsigned mask;
		int n = 0;
		if(sscanf(s, "%lf-%lf:%x%n", &a, &b, &mask, &n) != 3)
			break;
		if(t >= a && t < b)
			data->buttons |= mask;
		s += n;
		if(*s == ',')
			s++;
	}
	return 0;
}

// message dialog: printed, then "OK" at once
static int s_dialogOpen;
int32_t sceCommonDialogInitialize() { return 0; }
int32_t sceMsgDialogInitialize(void) { return 0; }
int32_t sceMsgDialogOpen(const OrbisMsgDialogParam *param)
{
	fprintf(stderr, "[host] ===== system dialog =====\n%s\n[host] =========================\n",
		param && param->userMsgParam && param->userMsgParam->msg ? param->userMsgParam->msg : "(null)");
	s_dialogOpen = 1;
	if(getenv("HOST_DIALOG_EXIT")){
		PS4_LogFlush();
		_exit(3);	// the test ends at the first dialog
	}
	return 0;
}
OrbisCommonDialogStatus sceMsgDialogUpdateStatus(void) { return ORBIS_COMMON_DIALOG_STATUS_FINISHED; }
int32_t sceMsgDialogClose(void) { s_dialogOpen = 0; return 0; }
int32_t sceMsgDialogTerminate(void) { return 0; }

// ps4_mem.c's API, on the host's malloc
int PS4_MemInit(void) { return 0; }
size_t PS4_MemSize(void) { return 0; }
int PS4_MemLastError(void) { return 0; }
int PS4_MemIsFallback(void) { return 0; }
int PS4_MemIsDirect(void) { return 0; }
void PS4_MemFree(size_t *direct, size_t *flexible) { if(direct) *direct = 0; if(flexible) *flexible = 0; }
// ASan's allocator (it replaces glibc's: mallinfo2 says 0): the bytes the
// game has allocated, what the PS4 heap must hold
extern "C" size_t __sanitizer_get_current_allocated_bytes(void);
static size_t s_peak;
void PS4_MemStats(size_t *total, size_t *used)
{
	size_t u = __sanitizer_get_current_allocated_bytes();
	if(u > s_peak) s_peak = u;
	if(total) *total = s_peak;	// "heap" = the peak so far
	if(used) *used = u;
}

} // extern "C"

// sceAudioOut (the intro video's sound; the game's own sound is OpenAL):
// float stereo written to <data>/intro_audio.f32 at the real pace
static FILE *s_audioOutFile;
static uint32_t s_audioOutLen = 256;
extern "C" int32_t sceAudioOutInit(void) { return 0; }
extern "C" int32_t sceAudioOutOpen(OrbisUserServiceUserId, enum OrbisAudioOutPort, int32_t, uint32_t length,
	uint32_t, uint32_t)
{
	s_audioOutLen = length;
	s_audioOutFile = fopen(PS4_DATA_DIR "/../intro_audio.f32", "wb");
	return 0x20000000;
}
extern "C" int32_t sceAudioOutOutput(int32_t, const void *buf)
{
	if(buf && s_audioOutFile)
		fwrite(buf, sizeof(float)*2, s_audioOutLen, s_audioOutFile);
	usleep(s_audioOutLen * 1000000ull / 48000);
	return 0;
}
extern "C" int32_t sceAudioOutClose(int32_t)
{
	if(s_audioOutFile) fclose(s_audioOutFile);
	s_audioOutFile = NULL;
	return 0;
}
