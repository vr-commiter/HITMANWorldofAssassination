#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include <Glacier/ZEntity.h>

class IItem;
class ZHitman5;
enum class EVRHolsterPosition : int32_t;

struct ObservedHolster {
    const ZEntityImpl* attacher = nullptr;
    ZEntityRef item;
    std::optional<EVRHolsterPosition> position;
};

struct VrHolsterAttachment {
    std::array<ObservedHolster, 2> slots{};
    bool transferDestination = false;
};

struct HeldItemSlots {
    static constexpr std::size_t HolsterCount = 10;

    const IItem* left = nullptr;
    const IItem* right = nullptr;
    ZEntityRef leftEntity;
    ZEntityRef rightEntity;
    bool valid = false;
    std::array<ObservedHolster, HolsterCount> holsters{};
    std::vector<ZEntityRef> backpackItems;
    bool backpackValid = false;
};

bool InitializeHeldItems();
HeldItemSlots ReadHeldItems(const ZHitman5* player, bool includeHolsters = false, bool includeBackpack = false);
bool IsVrHolsterAttachPin(uint32_t pin);
VrHolsterAttachment ReadVrHolsterAttachment(const ZEntityRef& emitter, const ZHitman5* player);
bool HasVrWeaponSupportGrip(const ZHitman5* player);
bool IsVrFiberWireItem(const IItem* item);
