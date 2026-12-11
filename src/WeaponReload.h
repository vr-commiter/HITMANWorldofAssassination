#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

#include <Glacier/ZEntity.h>

class ZHitman5;
class ZObjectRef;
class ZHM5ItemWeapon;
struct HeldItemSlots;

enum class WeaponReloadSignal { MagazineEjected, MagazineInserted, WeaponRacked };

struct WeaponReloadPin {
    WeaponReloadSignal signal;
    std::string_view name;
    bool weaponEmitter = false;
};

struct VrReloadMotion {
    WeaponReloadSignal signal;
    ZEntityRef weapon;
    std::string_view pinName;
};

struct VrAmmoSlotTake {
    ZEntityRef weapon;
    ZEntityRef item;
};

bool InitializeWeaponReload();
ZEntityRef GetReloadWeaponRef(const ZHM5ItemWeapon& weapon);
std::optional<WeaponReloadPin> ReadWeaponReloadSignal(uint32_t pinId);
bool MatchesWeaponReloadEmitter(const WeaponReloadPin& pin, const ZEntityRef& item, const ZEntityRef& emitter,
    const ZEntityRef& player);
bool IsVrReloadMotionSupported();
bool IsVrReloadMotionPin(uint32_t pin);
std::optional<VrReloadMotion> ReadVrReloadMotion(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZHitman5* player);
bool IsVrAmmoSlotPin(uint32_t pin);
std::optional<VrAmmoSlotTake> ReadVrAmmoSlot(const ZEntityRef& emitter, uint32_t pin, const ZObjectRef& data,
    const ZHitman5* player, const HeldItemSlots& held);
bool IsVrAmmoSlotReturnSupported();
bool IsVrAmmoSlotReturnPin(uint32_t pin);
ZEntityRef ReadVrAmmoSlotReturn(const ZEntityRef& emitter, const ZHitman5* player);
