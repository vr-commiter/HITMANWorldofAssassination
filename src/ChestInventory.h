#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include <Glacier/ZEntity.h>

class ZHitman5;
class ZObjectRef;
enum class EHeroHand : int32_t;

struct ChestInventoryState {
    bool valid = false;
    std::optional<EHeroHand> activeHand;
    bool reachValid = false;
    bool leftInReach = false;
    bool rightInReach = false;
    bool vrActive = false;
    std::optional<std::array<ZEntityRef, 2>> hands;
};

bool InitializeChestInventory();
ChestInventoryState ReadChestInventory(const ZHitman5* player);
bool IsVrChestStorePin(uint32_t pin);
bool IsVrChestStoreItemPin(uint32_t pin);
std::optional<int32_t> ReadVrChestHandState(uint32_t pin, const ZObjectRef& data);
bool MatchesVrChestItem(const ZEntityRef& item, const ZEntityRef& other);
std::array<bool, 2> ReadVrChestRumbleRequests(const ZEntityRef& emitter, const ZHitman5* player);
