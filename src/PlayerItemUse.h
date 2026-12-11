#pragma once

#include <cstdint>
#include <optional>

#include <Glacier/ZEntity.h>
#include <Glacier/ZPrimitives.h>

class ZHitman5;
enum class EHeroHand : int32_t;

enum class PlayerItemUsePhase {
    Idle,
    Active,
    Settling,
    Cancelled,
    Completed,
};

struct PlayerItemUseState {
    bool valid = false;
    PlayerItemUsePhase phase = PlayerItemUsePhase::Idle;
    uintptr_t action = 0;
    float progress = 0.f;
    ZEntityRef item;
    std::optional<ZRepositoryID> requiredItem;
    std::optional<EHeroHand> hand;
};

bool InitializePlayerItemUse();
PlayerItemUseState ReadPlayerItemUse(const ZHitman5* player);
