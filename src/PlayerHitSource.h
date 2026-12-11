#pragma once

#include <cstdint>
#include <optional>

#include "DamageDirection.h"

class ZHitman5;

struct PlayerHitSource {
    uint32_t index;
    std::optional<HitDirection> towardSource;
};

bool InitializePlayerHitSource();
std::optional<PlayerHitSource> ReadPlayerHitSource(const ZHitman5* player,
    std::optional<uint32_t> previousIndex = std::nullopt);
