#include "DamageDirection.h"

#include <cmath>
#include <numbers>

#include <Glacier/ZCameraEntity.h>
#include <Functions.h>

namespace {
std::optional<float> HorizontalAzimuth(double forwardX, double forwardY, const HitDirection& towardSource) {
    if (!std::isfinite(forwardX) || !std::isfinite(forwardY) ||
        !std::isfinite(towardSource.x) || !std::isfinite(towardSource.y) ||
        std::hypot(forwardX, forwardY) < 0.0001 ||
        std::hypot(towardSource.x, towardSource.y) < 0.0001) {
        return std::nullopt;
    }

    const double forward = forwardX * towardSource.x + forwardY * towardSource.y;
    const double left = forwardX * towardSource.y - forwardY * towardSource.x;
    double degrees = std::atan2(left, forward) * 180.0 / std::numbers::pi;
    if (degrees < 0.0) {
        degrees += 360.0;
    }
    const double rounded = std::round(degrees * 10.0) / 10.0;
    return static_cast<float>(rounded >= 360.0 ? 0.0 : rounded + 0.0);
}
}

std::optional<float> CameraDamageAzimuth(const HitDirection& towardSource) {
    auto* getter = Functions::GetCurrentCamera;
    const auto* camera = getter ? getter->Call() : nullptr;
    if (!camera) {
        return std::nullopt;
    }

    const auto world = camera->GetObjectToWorldMatrix();
    double forwardX = -world.CameraBackward.x;
    double forwardY = -world.CameraBackward.y;
    if (std::hypot(forwardX, forwardY) < 0.0001) {
        // The camera's right axis still gives a horizontal heading when looking straight up or down.
        forwardX = -world.CameraRight.y;
        forwardY = world.CameraRight.x;
    }
    return HorizontalAzimuth(forwardX, forwardY, towardSource);
}
