#pragma once

#include "WeaponReload.h"

bool InitializeWeaponReloadFallback();
bool IsWeaponStartReloadPin(uint32_t pin);
bool IsNativeMagazineEject();
std::optional<WeaponReloadSignal> ReadNativeMagazineChange(int oldCount, int newCount);
