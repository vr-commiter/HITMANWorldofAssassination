#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

class ZHitman5;

struct ChokeMotionProgress {
    float actual;
    float timed;
};

struct FiberWireMotion {
    uintptr_t target;
    float progress;
    uint32_t primingStage;
    bool contact;
};

struct PlayerGrappleState {
    bool valid = false;
    bool dragging = false;
    uintptr_t movementDraggedBody = 0;
    bool vrDragValid = false;
    std::array<uintptr_t, 2> vrDragApproaching{};
    uintptr_t leftDraggedBody = 0;
    uintptr_t rightDraggedBody = 0;
    std::string_view leftDraggedBodyState = "unknown";
    std::string_view rightDraggedBodyState = "unknown";
    bool vrContainerGripValid = false;
    uintptr_t leftContainerGrip = 0;
    uintptr_t rightContainerGrip = 0;
    bool silentTakedown = false;
    bool takedown = false;
    bool chokeLoop = false;
    bool chokePacify = false;
    bool chokeKill = false;
    uint32_t chokePresses = 0;
    uint32_t chokeRequired = 0;
    std::optional<ChokeMotionProgress> chokeMotion;
    std::optional<FiberWireMotion> fiberWireMotion;
    std::string_view bodyState = "unknown";
};

bool InitializePlayerGrapple();
bool HasVrFiberWireGrip(const ZHitman5* player);
PlayerGrappleState ReadPlayerGrapple(const ZHitman5* player, const PlayerGrappleState& previous);
std::optional<bool> ReadPlayerCrouching(const ZHitman5* player);
