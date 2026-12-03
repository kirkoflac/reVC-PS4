/**
 * OpenAL cross platform audio library: PS4 (OpenOrbis) backend.
 *
 * The mixer thread renders UpdateSize frames of float stereo at 48 kHz and
 * hands them to sceAudioOutOutput, which blocks until the port has room for
 * them: the port paces the mixer, as the hardware's clock.
 *
 * This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Library General Public
 *  License as published by the Free Software Foundation; either
 *  version 2 of the License, or (at your option) any later version.
 */

#include "config.h"

#include "ps4.h"

#include <atomic>
#include <cstring>
#include <pthread.h>

#include "core/device.h"
#include "core/logging.h"
#include "almalloc.h"

extern "C" {
int32_t sceAudioOutInit(void);
int32_t sceAudioOutOpen(int32_t userId, int32_t type, int32_t index, uint32_t len,
    uint32_t freq, uint32_t param);
int32_t sceAudioOutOutput(int32_t handle, const void *ptr);
int32_t sceAudioOutClose(int32_t handle);
int32_t sceUserServiceGetInitialUser(int32_t *userId);
void PS4_Log(const char *fmt, ...);	/* reVC's log (src/skel/ps4) */
}

namespace {

constexpr char ps4Device[] = "PS4 Audio Out";

constexpr uint32_t kPortMain{0};
constexpr uint32_t kParamFloatStereo{4};
constexpr uint32_t kFrequency{48000};
/* sceAudioOut takes 256, 512, 768, ... 2048 frames per output. */
constexpr uint32_t kGranularity{256};
constexpr int32_t kAlreadyInit{static_cast<int32_t>(0x8026000E)};

int32_t OpenPort()
{
    int32_t ret{sceAudioOutInit()};
    PS4_Log("[audio] sceAudioOutInit: 0x%08x", static_cast<uint32_t>(ret));
    if(ret < 0 && ret != kAlreadyInit)
        WARN("sceAudioOutInit failed: 0x%08x\n", static_cast<uint32_t>(ret));

    /* The "everybody" id 0xFF first, as ioQuake3-PS4 and sm64-port's PS4
     * branch (on hardware the logged-in user's id gave 0x809b0001), then the
     * logged-in user. (the user service is initialised by the game at
     * start-up) */
    int32_t handle{sceAudioOutOpen(0xFF, kPortMain, 0, kGranularity, kFrequency,
        kParamFloatStereo)};
    PS4_Log("[audio] sceAudioOutOpen(0xFF): 0x%08x", static_cast<uint32_t>(handle));
    if(handle >= 0) return handle;
    WARN("sceAudioOutOpen(0xFF) failed: 0x%08x\n", static_cast<uint32_t>(handle));

    int32_t user{-1};
    if(sceUserServiceGetInitialUser(&user) == 0 && user >= 0)
    {
        handle = sceAudioOutOpen(user, kPortMain, 0, kGranularity, kFrequency,
            kParamFloatStereo);
        PS4_Log("[audio] sceAudioOutOpen(user %d): 0x%08x", user, static_cast<uint32_t>(handle));
        if(handle < 0)
            ERR("sceAudioOutOpen(user %d) failed: 0x%08x\n", user, static_cast<uint32_t>(handle));
    }
    return handle;
}


struct PS4Backend final : public BackendBase {
    PS4Backend(DeviceBase *device) noexcept : BackendBase{device} { }
    ~PS4Backend() override;

    static void *mixerProc(void *arg);

    void open(const char *name) override;
    bool reset() override;
    void start() override;
    void stop() override;

    int32_t mHandle{-1};
    std::atomic<bool> mKillNow{true};
    bool mThreadRunning{false};
    pthread_t mThread{};
    alignas(64) float mBuffer[kGranularity*2]{};

    DEF_NEWDEL(PS4Backend)
};

PS4Backend::~PS4Backend()
{
    stop();
    if(mHandle >= 0)
    {
        int32_t ret{sceAudioOutClose(mHandle)};
        PS4_Log("[audio] sceAudioOutClose: 0x%08x", static_cast<uint32_t>(ret));
    }
    mHandle = -1;
}

void *PS4Backend::mixerProc(void *arg)
{
    auto *self = static_cast<PS4Backend*>(arg);
    DeviceBase *device{self->mDevice};

    PS4_Log("[audio] mixer thread running (handle 0x%08x, buffer %p)",
        static_cast<uint32_t>(self->mHandle), static_cast<void*>(self->mBuffer));
    unsigned rounds{0};
    while(!self->mKillNow.load(std::memory_order_acquire))
    {
        const bool logIt{rounds < 2};
        if(logIt) PS4_Log("[audio] mixer: render %u", rounds);
        if(device->Connected.load(std::memory_order_acquire))
            device->renderSamples(self->mBuffer, kGranularity, 2);
        else
            std::memset(self->mBuffer, 0, sizeof(self->mBuffer));
        if(logIt) PS4_Log("[audio] mixer: output %u", rounds);
        /* blocks until the previous buffer has been taken */
        int32_t ret{sceAudioOutOutput(self->mHandle, self->mBuffer)};
        if(logIt) PS4_Log("[audio] mixer: output %u: 0x%08x", rounds, static_cast<uint32_t>(ret));
        ++rounds;
        if(ret < 0)
        {
            device->handleDisconnect("sceAudioOutOutput failed: 0x%08x",
                static_cast<uint32_t>(ret));
            break;
        }
    }
    PS4_Log("[audio] mixer thread stopping");
    /* let the last buffer play out before the port can be closed */
    sceAudioOutOutput(self->mHandle, nullptr);
    PS4_Log("[audio] mixer thread stopped after %u buffers", rounds);
    return nullptr;
}


void PS4Backend::open(const char *name)
{
    if(!name)
        name = ps4Device;
    else if(strcmp(name, ps4Device) != 0)
        throw al::backend_exception{al::backend_error::NoDevice, "Device name \"%s\" not found",
            name};

    if(mHandle < 0)
        mHandle = OpenPort();
    if(mHandle < 0)
        throw al::backend_exception{al::backend_error::DeviceError,
            "Could not open the PS4 audio port (0x%08x)", static_cast<uint32_t>(mHandle)};

    mDevice->DeviceName = name;
}

bool PS4Backend::reset()
{
    /* the port is opened for exactly this format */
    mDevice->Frequency = kFrequency;
    mDevice->FmtChans = DevFmtStereo;
    mDevice->FmtType = DevFmtFloat;
    mDevice->UpdateSize = kGranularity;
    mDevice->BufferSize = kGranularity*2;
    setDefaultWFXChannelOrder();
    return true;
}

void PS4Backend::start()
{
    if(mThreadRunning)
        return;
    mKillNow.store(false, std::memory_order_release);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    /* the mixer's effects (reverb, ...) use a fair amount of stack; the PS4's
     * default thread stack is small */
    pthread_attr_setstacksize(&attr, 512*1024);
    int ret{pthread_create(&mThread, &attr, &PS4Backend::mixerProc, this)};
    PS4_Log("[audio] mixer thread: %d", ret);
    pthread_attr_destroy(&attr);
    if(ret != 0)
    {
        mKillNow.store(true, std::memory_order_release);
        throw al::backend_exception{al::backend_error::DeviceError,
            "Failed to start the mixing thread (%d)", ret};
    }
    mThreadRunning = true;
}

void PS4Backend::stop()
{
    if(!mThreadRunning)
        return;
    PS4_Log("[audio] stopping the mixer thread");
    mKillNow.store(true, std::memory_order_release);
    pthread_join(mThread, nullptr);
    mThreadRunning = false;
    PS4_Log("[audio] mixer thread joined");
}

} // namespace


bool PS4BackendFactory::init()
{ return true; }

bool PS4BackendFactory::querySupport(BackendType type)
{ return (type == BackendType::Playback); }

std::string PS4BackendFactory::probe(BackendType type)
{
    std::string outnames;
    switch(type)
    {
    case BackendType::Playback:
        /* Includes null char. */
        outnames.append(ps4Device, sizeof(ps4Device));
        break;
    case BackendType::Capture:
        break;
    }
    return outnames;
}

BackendPtr PS4BackendFactory::createBackend(DeviceBase *device, BackendType type)
{
    if(type == BackendType::Playback)
        return BackendPtr{new PS4Backend{device}};
    return nullptr;
}

BackendFactory &PS4BackendFactory::getFactory()
{
    static PS4BackendFactory factory{};
    return factory;
}
