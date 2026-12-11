#pragma once

#include "AcceptedPropAction.h"

struct AuthoredPropActionTarget {
    ZEntityRef target;
    PropActionKind kind;
};

std::optional<AuthoredPropActionTarget> FindAuthoredPropActionTarget(const ZEntityRef& emitter, const ZEntityRef& target);
