#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <vector>

#include <Glacier/EUpdateMode.h>
#include <Glacier/ZDelegate.h>
#include <Glacier/ZEntity.h>

class SGameUpdateEvent;

struct NearbyExplosion {
    float distance;
    float radius;
};

bool InitializeNearbyExplosion();

class NearbyExplosionTracker {
public:
    using UpdateDelegate = ZDelegate<void(const SGameUpdateEvent&)>;
    using Writer = void (*)(void*, const NearbyExplosion&);

    void OnRegistration(const UpdateDelegate& delegate, int priority, EUpdateMode mode);
    void OnRemoval(const UpdateDelegate& delegate, int priority, EUpdateMode mode);
    void Sample(const ZEntityRef& localPlayer, void* context, Writer write);
    void Reset();

private:
    struct Pending {
        uintptr_t impulse;
        int32_t remaining;
        int32_t configuredCount;
    };

    struct Detonation {
        float x;
        float y;
        float z;
        float radius;
    };

    bool CaptureExecuted(uintptr_t base, uintptr_t splash, Pending& pending);

    std::mutex mutex_;
    std::unordered_map<uintptr_t, Pending> pending_;
    std::vector<Detonation> detonations_;
};
