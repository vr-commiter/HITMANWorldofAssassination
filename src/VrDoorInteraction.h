#pragma once

#include <array>
#include <cstdint>
#include <mutex>
#include <optional>

#include <Glacier/ZEntity.h>

enum class EHeroHand : int32_t;
class ZObjectRef;

enum class VrDoorAction { Open, Close };

struct VrDoorInteraction {
    VrDoorAction action;
    EHeroHand hand;
};

bool InitializeVrDoorInteraction();
bool IsVrDoorInteractionPin(uint32_t pin);

class VrDoorObservation {
public:
    std::optional<VrDoorInteraction> Observe(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
        const ZEntityRef& localPlayer);
    void Reset();

private:
    struct DoorSignal {
        ZEntityRef door;
        ZEntityRef player;
        uint64_t time = 0;
        uint32_t thread = 0;
        uintptr_t doorObject = 0;
        VrDoorAction action = VrDoorAction::Open;
    };

    std::mutex mutex_;
    std::array<DoorSignal, 8> motions_{};
};
