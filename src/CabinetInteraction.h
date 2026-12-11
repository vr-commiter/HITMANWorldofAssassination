#pragma once

#include <cstdint>
#include <optional>

#include <Glacier/Enums.h>
#include <Glacier/ZEntity.h>

class ZHitman5;

enum class CabinetInteractionKind { HandleStarted, HandleEnded, Interpolation, HandleCompleted };
enum class CabinetTargetKind { Closet, Crate, Winch, OtherProp };

struct CabinetInteraction {
    ZEntityRef source;
    CabinetInteractionKind kind;
    CabinetTargetKind targetKind;
    std::optional<EHeroHand> hand;
    std::optional<float> interpolation;
    ZEntityRef target;
};

bool InitializeCabinetInteraction();
bool IsCabinetInteractionPin(uint32_t pin);
std::optional<CabinetInteraction> ReadCabinetInteraction(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZHitman5* player);
std::optional<CabinetInteraction> ReadActiveCabinetInteraction(const ZHitman5* player);
