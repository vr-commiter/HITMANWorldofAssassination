#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <Glacier/ZEntity.h>

enum class EActionType : int32_t;
enum class EHeroHand : int32_t;
class ZObjectRef;

enum class PropActionKind { Generic, Vacuum, Winch };

struct AcceptedPropAction {
    EActionType type;
    ZEntityRef target;
    std::optional<EHeroHand> hand;
    std::string label;
    PropActionKind kind = PropActionKind::Generic;
};

bool InitializeAcceptedPropAction();
bool IsAcceptedPropActionPin(uint32_t pin);
std::optional<AcceptedPropAction> ReadAcceptedPropAction(
    const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data, const ZEntityRef& localPlayer);
