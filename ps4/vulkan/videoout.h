#ifndef REVC_PS4_VIDEOOUT_H
#define REVC_PS4_VIDEOOUT_H

#include <stdint.h>

namespace ps4 {
namespace videoout {

// Single-threaded presenter for two caller-owned linear RGBA8 sRGB scanouts.
// Load the VideoOut system module before opening and link with libSceVideoOut.
// Keep both allocations alive until Close() succeeds.
class Presenter {
public:
    static constexpr int BufferCount = 2;

    Presenter() = default;
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    // Buffers must meet the SDK scanout requirements. Pitch is in pixels.
    // All operations return zero on success or a negative SDK error.
    int Open(void* const (&buffers)[BufferCount], uint32_t width,
             uint32_t height, uint32_t pitch);

    // Acquire the next writable buffer. Repeated waits before a successful
    // Flip return the same index. The output is only set on success.
    int WaitForBuffer(int& index);

    // Submit the acquired buffer at vsync after its rendering has completed.
    // A failed submission keeps the buffer acquired for retry.
    int Flip();

    // Wait for the outstanding flip, then close the port and event queue.
    int Close();

private:
    int WaitForFlip();

    int handle_ = -1;
    uint64_t flipQueue_ = 0;
    int nextBuffer_ = -1;
    int pendingBuffer_ = -1;
    bool acquired_ = false;
};

} // namespace videoout
} // namespace ps4

#endif
