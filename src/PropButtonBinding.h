#pragma once

#include <cstdint>
#include <optional>

#include <Glacier/ZEntity.h>

enum class EHeroHand : int32_t;

struct PropButtonBinding {
    ZEntityRef adapter;
    ZEntityRef owner;
    std::optional<EHeroHand> hand;
    bool active = false;
};

bool InitializePropButtonBinding();
std::optional<PropButtonBinding> ReadPropButtonBinding(const ZEntityRef& emitter, uint32_t pin);
