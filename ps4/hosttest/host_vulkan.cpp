#include <stdlib.h>
#include <SDL3/SDL.h>

#include "ps4_platform.h"

void HostSaveTest();
extern "C" uint64_t sceKernelGetProcessTime(void);

// The native Vulkan renderer owns the host window. The setup UI uses the
// existing system-dialog fallback before that window has been created.
extern "C" int PS4GL_Init(int *, int *) { return 0; }
extern "C" int PS4GL_HaveShaderCompiler(void) { return 1; }
extern "C" void PS4GL_SwapBuffers(void) {}
extern "C" unsigned PS4GL_PollError(void) { return 0; }
extern "C" void PS4GL_ConfirmConfig(void) {}
const char *PS4GL_GetShaccPathsTried(void) { return ""; }

void
HostVulkanFrame()
{
	const double seconds = sceKernelGetProcessTime() / 1e6;
	const char *saveAt = getenv("HOST_SAVEAT");
	static bool saved;
	if(saveAt && !saved && seconds >= atof(saveAt)){
		saved = true;
		HostSaveTest();
	}
	SDL_Event event;
	while(SDL_PollEvent(&event))
		if(event.type == SDL_EVENT_QUIT)
			PS4_Exit(0);
	PS4_PerfFrame();
	const char *maxSeconds = getenv("HOST_SECONDS");
	if(maxSeconds && seconds >= atof(maxSeconds)){
		PS4_Log("[host] native Vulkan test completed at %.1f s", seconds);
		PS4_Exit(0);
	}
}
