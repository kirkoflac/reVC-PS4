#ifndef BACKENDS_PS4_H
#define BACKENDS_PS4_H

#include "base.h"

/* PS4 (OpenOrbis) playback through sceAudioOut: float stereo, 48 kHz. */
struct PS4BackendFactory final : public BackendFactory {
public:
    bool init() override;

    bool querySupport(BackendType type) override;

    std::string probe(BackendType type) override;

    BackendPtr createBackend(DeviceBase *device, BackendType type) override;

    static BackendFactory &getFactory();
};

#endif /* BACKENDS_PS4_H */
