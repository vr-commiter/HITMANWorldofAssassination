#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include "AcceptedPropAction.h"

enum class PropButtonSignal { HandEntered, Pressed };

struct PropButtonInteraction {
    PropButtonSignal signal;
    ZEntityRef touch;
    ZEntityRef target;
    std::optional<EHeroHand> hand;
    PropActionKind kind;
    std::string_view targetName;
};

bool InitializePropButtonInteraction();
bool IsPropButtonInteractionPin(uint32_t pin);
std::optional<PropButtonInteraction> ReadPropButtonInteraction(
    const ZEntityRef& emitter, uint32_t pin, const ZEntityRef& localPlayer);
