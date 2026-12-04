#include "videoout.h"

#include <orbis/VideoOut.h>
#include <orbis/libkernel.h>
#include <orbis/_types/errors.h>

namespace ps4 {
namespace videoout {

Presenter::~Presenter()
{
    Close();
}

int Presenter::Open(void* const (&buffers)[BufferCount], uint32_t width,
                    uint32_t height, uint32_t pitch)
{
    if (handle_ >= 0 || flipQueue_ != 0)
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY);
    if (!buffers[0] || !buffers[1] || buffers[0] == buffers[1])
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_INVALID_ADDRESS);
    if (!width || !height)
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_INVALID_RESOLUTION);
    if (pitch < width)
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH);

    const int handle = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN,
                                       ORBIS_VIDEO_OUT_BUS_MAIN, 0, nullptr);
    if (handle < 0)
        return handle;
    handle_ = handle;

    OrbisKernelEqueue queue = 0;
    int result = sceKernelCreateEqueue(&queue, "reVC VideoOut flip");
    if (result == 0) {
        flipQueue_ = queue;
        result = sceVideoOutAddFlipEvent(flipQueue_, handle_, nullptr);
    }
    if (result == 0) {
        OrbisVideoOutBufferAttribute attribute{};
        sceVideoOutSetBufferAttribute(&attribute, ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB,
                                      ORBIS_VIDEO_OUT_TILING_MODE_LINEAR,
                                      ORBIS_VIDEO_OUT_ASPECT_RATIO_16_9, width, height, pitch);
        result = sceVideoOutRegisterBuffers(handle_, 0, buffers, BufferCount, &attribute);
    }
    if (result < 0) {
        Close();
        return result;
    }
    nextBuffer_ = 0;
    return 0;
}

int Presenter::WaitForFlip()
{
    if (pendingBuffer_ < 0)
        return 0;

    const uint64_t deadline = sceKernelGetProcessTime() + 2000000;
    for (;;) {
        OrbisVideoOutFlipStatus status{};
        const int result = sceVideoOutGetFlipStatus(handle_, &status);
        if (result < 0)
            return result;
        // Events can be left over from an earlier flip. Check the displayed
        // buffer and its tag before releasing the other buffer for rendering.
        if (status.currentBuffer == pendingBuffer_ && status.flipArg == pendingBuffer_ + 1) {
            pendingBuffer_ = -1;
            return 0;
        }

        OrbisKernelEvent event{};
        int count = 0;
        const uint64_t now = sceKernelGetProcessTime();
        if (now >= deadline)
            return static_cast<int32_t>(ORBIS_KERNEL_ERROR_ETIMEDOUT);
        OrbisKernelUseconds timeout = static_cast<OrbisKernelUseconds>(deadline - now);
        const int waitResult = sceKernelWaitEqueue(flipQueue_, &event, 1, &count, &timeout);
        if (waitResult < 0)
            return waitResult;
    }
}

int Presenter::WaitForBuffer(int& index)
{
    if (nextBuffer_ < 0)
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_INVALID_HANDLE);

    const int result = WaitForFlip();
    if (result < 0)
        return result;

    index = nextBuffer_;
    acquired_ = true;
    return 0;
}

int Presenter::Flip()
{
    if (nextBuffer_ < 0)
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_INVALID_HANDLE);
    if (!acquired_)
        return static_cast<int32_t>(ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE);

    // There is at most one pending flip, and its tag differs from that of
    // the preceding flip. Tag zero is reserved for the initial status.
    const int result = sceVideoOutSubmitFlip(handle_, nextBuffer_,
                                             ORBIS_VIDEO_OUT_FLIP_VSYNC, nextBuffer_ + 1);
    if (result < 0)
        return result;

    pendingBuffer_ = nextBuffer_;
    nextBuffer_ = (nextBuffer_ + 1) % BufferCount;
    acquired_ = false;
    return 0;
}

int Presenter::Close()
{
    if (handle_ >= 0) {
        const int waitResult = WaitForFlip();
        if (waitResult < 0)
            return waitResult;

        const int result = sceVideoOutClose(handle_);
        if (result < 0)
            return result;

        handle_ = -1;
        nextBuffer_ = -1;
        acquired_ = false;
    }
    if (flipQueue_ != 0) {
        const int result = sceKernelDeleteEqueue(flipQueue_);
        if (result < 0)
            return result;
        flipQueue_ = 0;
    }
    return 0;
}

} // namespace videoout
} // namespace ps4
