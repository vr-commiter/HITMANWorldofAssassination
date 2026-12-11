#pragma once

#include <optional>
#include <string_view>

#include "PlayerGrapple.h"

class ZHitman5;
class ZHM5Health;
class ZEntityType;

class PlayerObservation {
public:
    using EventWriter = void (*)(void*, std::string_view, std::string_view);

    void Reset();
    void Sample(const ZHitman5* player, void* context, EventWriter write);

private:
    void ObserveGrapple(const ZHitman5* player, void* context, EventWriter write);
    void ObserveChokeMotion(const std::optional<ChokeMotionProgress>& before,
        const std::optional<ChokeMotionProgress>& current, void* context, EventWriter write);
    void ObserveFiberWireMotion(const std::optional<FiberWireMotion>& before,
        const std::optional<FiberWireMotion>& current, void* context, EventWriter write);

    const ZHitman5* player_ = nullptr;
    const ZHM5Health* health_ = nullptr;
    std::optional<float> previousHealth_;
    std::optional<uint32_t> previousHitIndex_;
    std::optional<bool> previousCrouching_;
    ZEntityType** outfitKit_ = nullptr;
    int outfitCharset_ = 0;
    int outfitVariation_ = 0;
    PlayerGrappleState grapple_;
    float pendingChokeMotion_ = 0.f;
    uint64_t nextChokeMotionLog_ = 0;
    uint64_t nextFiberWireMotionLog_ = 0;
};
