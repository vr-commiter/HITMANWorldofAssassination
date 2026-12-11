#pragma once

#include <optional>

struct HitDirection {
    float x;
    float y;
    float z;
};

std::optional<float> CameraDamageAzimuth(const HitDirection& towardSource);
