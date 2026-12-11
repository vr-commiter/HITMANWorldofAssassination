#pragma once

#include <cstdint>
#include <optional>

#include <Glacier/Enums.h>
#include <Glacier/ZEntity.h>

struct PropButtonExtra {
    ZEntityRef target;
    EHeroHand hand;
};

bool IsPropButtonExtraPin(uint32_t pin);
std::optional<PropButtonExtra> ReadPropButtonExtra(const ZEntityRef& emitter, uint32_t pin);
