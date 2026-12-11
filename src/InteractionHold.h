#pragma once

#include "PlayerItemUse.h"

bool InitializeInteractionHold();
PlayerItemUseState ReadInteractionHold(const ZEntityRef& player, bool vrMotionOnly = false);
