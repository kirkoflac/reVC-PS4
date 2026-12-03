// Audio self-test (make AUDIO_SELFTEST=1): runs OpenAL the way the game's
// sample manager does, step by step with log lines, before the graphics, so
// the PS4 audio path can be checked on an emulator that has no Piglet.
#if PS4_AUDIO_SELFTEST
#include <math.h>
#include <unistd.h>
#include "AL/al.h"
#include "AL/alc.h"
#include "ps4_platform.h"
#include "common.h"
#include "aldlist.h"

extern "C" void PS4_AudioSelfTest(void)
{
	{
		// as the game's add_providers(): open, query and close each device
		PS4_Log("[atest] ALDeviceList");
		static ALDeviceList list;
		PS4_Log("[atest] devices %u, default %d, sources %u", list.GetNumDevices(),
			list.GetDefaultDevice(), list.GetMaxNumSources(0));
	}
	PS4_Log("[atest] alcOpenDevice");
	ALCdevice *dev = alcOpenDevice(NULL);
	PS4_Log("[atest] device %p", (void*)dev);
	if(!dev) return;
	ALCint attr[] = { ALC_FREQUENCY, 48000, 0 };
	PS4_Log("[atest] alcCreateContext");
	ALCcontext *ctx = alcCreateContext(dev, attr);
	PS4_Log("[atest] context %p", (void*)ctx);
	if(!ctx){ alcCloseDevice(dev); return; }
	PS4_Log("[atest] alcMakeContextCurrent: %d", alcMakeContextCurrent(ctx));
	const char *ext = (const char*)alGetString(AL_EXTENSIONS);
	PS4_Log("[atest] extensions: %s", ext ? ext : "(null)");

	static short tone[48000];
	for(int i = 0; i < 48000; i++)
		tone[i] = (short)(8000.0*sin(i*2.0*M_PI*440.0/48000.0));
	ALuint buf = 0, src = 0;
	alGenBuffers(1, &buf);
	alBufferData(buf, AL_FORMAT_MONO16, tone, sizeof(tone), 48000);
	alGenSources(1, &src);
	alSourcei(src, AL_BUFFER, buf);
	alSourcePlay(src);
	PS4_Log("[atest] playing (AL error 0x%x)", alGetError());
	usleep(1200*1000);
	ALint state = 0;
	alGetSourcei(src, AL_SOURCE_STATE, &state);
	PS4_Log("[atest] source state 0x%x", state);
	alDeleteSources(1, &src);
	alDeleteBuffers(1, &buf);
	alcMakeContextCurrent(NULL);
	alcDestroyContext(ctx);
	PS4_Log("[atest] context destroyed");
	alcCloseDevice(dev);
	PS4_Log("[atest] device closed: done");
}
#endif
