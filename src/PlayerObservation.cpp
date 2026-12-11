#include <Windows.h>

#include <cmath>
#include <cstdio>
#include <utility>

#include <Glacier/ZHitman5.h>

#include "DamageDirection.h"
#include "PlayerHitSource.h"
#include "PlayerObservation.h"

void PlayerObservation::Reset() {
    *this = {};
}

void PlayerObservation::Sample(
    const ZHitman5* player, void* context, EventWriter write
) {
    if (player != player_) {
        Reset();
        player_ = player;
    }
    if (!player) {
        return;
    }

    ObserveGrapple(player, context, write);

    const auto crouching = ReadPlayerCrouching(player);
    if (crouching && previousCrouching_ && *crouching != *previousCrouching_) {
        write(context, "Crouch", *crouching ? "phase=start source=posture" : "phase=end source=posture");
    }
    previousCrouching_ = crouching;

    const auto outfitKit = player->m_rOutfitKit.m_entityRef.m_pObj;
    const auto charset = player->m_nOutfitCharset;
    const auto variation = player->m_nOutfitVariation;
    if (outfitKit && outfitKit_ &&
        (outfitKit != outfitKit_ || charset != outfitCharset_ || variation != outfitVariation_)) {
        char detail[96];
        std::snprintf(detail, sizeof(detail), "charset=%d variation=%d source=outfit", charset, variation);
        write(context, "ChangeOutfit", detail);
    }
    outfitKit_ = outfitKit;
    outfitCharset_ = charset;
    outfitVariation_ = variation;

    const auto health = player->m_pHealth;
    if (health != health_) {
        health_ = health;
        previousHealth_.reset();
        previousHitIndex_.reset();
    }
    if (!health) {
        return;
    }

    const float rawHealth = health->m_fHitPoints.Get();
    const float maxHealth = health->m_fMaxHitPoints.Get();
    if (!std::isfinite(rawHealth) || !std::isfinite(maxHealth) || maxHealth <= 0.f) {
        previousHealth_.reset();
        previousHitIndex_.reset();
        return;
    }

    const auto hitSource = ReadPlayerHitSource(player, previousHitIndex_);
    const float currentHealth = rawHealth > 0.f ? rawHealth : 0.f;
    if (previousHealth_ && currentHealth < *previousHealth_) {
        std::optional<float> direction;
        if (hitSource && hitSource->towardSource) {
            direction = CameraDamageAzimuth(*hitSource->towardSource);
        }
        char angle[24] = "unknown";
        if (direction) {
            std::snprintf(angle, sizeof(angle), "%.1f", *direction);
        }
        char detail[192];
        std::snprintf(detail, sizeof(detail), "delta=%.3f current=%.3f max=%.3f direction_deg=%s source=health",
            *previousHealth_ - currentHealth, currentHealth, maxHealth, angle);
        write(context, "TakeDamage", detail);
        if (currentHealth == 0.f) {
            write(context, "PlayerDeath", detail);
        }
    }
    previousHealth_ = currentHealth;
    previousHitIndex_ = hitSource ? std::optional(hitSource->index) : std::nullopt;
}

void PlayerObservation::ObserveGrapple(const ZHitman5* player, void* context, EventWriter write) {
    const auto current = ReadPlayerGrapple(player, grapple_);
    if (!current.valid) {
        return;
    }

    const auto previous = std::exchange(grapple_, current);
    if (!previous.valid) {
        return;
    }

    ObserveChokeMotion(previous.chokeMotion, current.chokeMotion, context, write);
    ObserveFiberWireMotion(previous.fiberWireMotion, current.fiberWireMotion, context, write);

    const bool grabbing = current.takedown || current.silentTakedown;
    const bool wasGrabbing = previous.takedown || previous.silentTakedown;
    if (grabbing && !wasGrabbing) {
        write(context, "Grab", current.chokeLoop ? "target=npc action=choke_hold hand=unknown source=movement"
            : "target=npc action=takedown hand=unknown source=movement");
    }
    const bool choking = current.chokeLoop || current.chokePacify || current.chokeKill;
    const bool wasChoking = previous.chokeLoop || previous.chokePacify || previous.chokeKill;
    const auto previousPresses = wasChoking ? previous.chokePresses : 0;
    if (choking && current.chokePresses > previousPresses) {
        char detail[128];
        std::snprintf(detail, sizeof(detail), "presses=%u required=%u hand=unknown source=movement",
            current.chokePresses, current.chokeRequired);
        write(context, "ChokeSqueeze", detail);
    }

    if (current.vrDragValid) {
        const bool left = current.leftDraggedBody && current.leftDraggedBody != previous.leftDraggedBody;
        const bool right = current.rightDraggedBody && current.rightDraggedBody != previous.rightDraggedBody;
        const auto emit = [context, write](std::string_view state, std::string_view hand, std::string_view name) {
            char detail[128];
            std::snprintf(detail, sizeof(detail), "target=body body=%.*s hand=%.*s source=vr_drag",
                static_cast<int>(state.size()), state.data(), static_cast<int>(hand.size()), hand.data());
            write(context, name, detail);
        };
        if (left && right && current.leftDraggedBody == current.rightDraggedBody) {
            emit(current.leftDraggedBodyState, "both", "BothHandsGrab");
        } else {
            if (left) {
                emit(current.leftDraggedBodyState, "left", "LeftHandGrab");
            }
            if (right) {
                emit(current.rightDraggedBodyState, "right", "RightHandGrab");
            }
        }
    }
    const auto sameBody = [target = current.movementDraggedBody](uintptr_t actor) {
        return actor && (!target || actor == target);
    };
    const bool vrGripped = sameBody(current.leftDraggedBody) || sameBody(current.rightDraggedBody) ||
        sameBody(previous.leftDraggedBody) || sameBody(previous.rightDraggedBody);
    const bool approaching = sameBody(current.vrDragApproaching[0]) || sameBody(current.vrDragApproaching[1]);
    const bool wasApproaching = sameBody(previous.vrDragApproaching[0]) || sameBody(previous.vrDragApproaching[1]);
    if (current.dragging && !vrGripped && !approaching &&
        (!previous.dragging || wasApproaching || current.movementDraggedBody != previous.movementDraggedBody)) {
        const auto body = current.bodyState;
        char detail[128];
        std::snprintf(detail, sizeof(detail), "target=body body=%.*s hand=unknown source=movement",
            static_cast<int>(body.size()), body.data());
        write(context, "Grab", detail);
    }
    if (current.vrContainerGripValid) {
        const bool left = current.leftContainerGrip && current.leftContainerGrip != previous.leftContainerGrip;
        const bool right = current.rightContainerGrip && current.rightContainerGrip != previous.rightContainerGrip;
        if (left && right && current.leftContainerGrip == current.rightContainerGrip) {
            write(context, "BothHandsGrab", "target=container_handle hand=both source=vr_lid_grip");
        } else {
            if (left) {
                write(context, "LeftHandGrab", "target=container_handle hand=left source=vr_lid_grip");
            }
            if (right) {
                write(context, "RightHandGrab", "target=container_handle hand=right source=vr_lid_grip");
            }
        }
    }
}

void PlayerObservation::ObserveFiberWireMotion(const std::optional<FiberWireMotion>& before,
    const std::optional<FiberWireMotion>& current, void* context, EventWriter write) {
    if (!current) {
        nextFiberWireMotionLog_ = 0;
        return;
    }

    const bool sameTarget = before && before->target == current->target;
    if (!sameTarget) {
        nextFiberWireMotionLog_ = 0;
    }
    const bool contact = current->contact && (!sameTarget || !before->contact);
    const bool advanced = !sameTarget || before->primingStage != current->primingStage || current->progress > before->progress;
    const auto now = GetTickCount64();
    if (!contact && (!advanced || now < nextFiberWireMotionLog_)) {
        return;
    }

    char detail[128];
    if (current->primingStage) {
        std::snprintf(detail, sizeof(detail), "phase=%s stage=%u progress=%.3f hand=both source=vr_fiberwire",
            contact ? "contact" : "priming", current->primingStage, current->progress);
    } else {
        std::snprintf(detail, sizeof(detail), "phase=action progress=%.3f hand=both source=movement", current->progress);
    }
    write(context, "BothHandsFiberWireProgress", detail);
    nextFiberWireMotionLog_ = now + 150;
}

void PlayerObservation::ObserveChokeMotion(const std::optional<ChokeMotionProgress>& before,
    const std::optional<ChokeMotionProgress>& current, void* context, EventWriter write) {
    if (!before && !current) {
        return;
    }

    constexpr float motionEpsilon = 0.0001f;
    constexpr uint64_t logIntervalMs = 100;
    if (current) {
        const auto last = before.value_or(ChokeMotionProgress{});
        if (current->actual < last.actual || current->timed < last.timed) {
            pendingChokeMotion_ = 0.f;
            nextChokeMotionLog_ = 0;
            return;
        }
        // Both counters include elapsed time. Their difference isolates progress from accepted movement.
        const float motion = (current->actual - last.actual) - (current->timed - last.timed);
        if (motion > 0.f) {
            pendingChokeMotion_ += motion;
        }
    }

    const auto now = GetTickCount64();
    const auto progress = current ? current : before;
    if (progress && pendingChokeMotion_ >= motionEpsilon &&
        (!current || current->actual == 1.f || now >= nextChokeMotionLog_)) {
        char detail[128];
        std::snprintf(detail, sizeof(detail), "progress=%.4f motion_delta=%.4f hand=unknown source=vr_motion",
            progress->actual, pendingChokeMotion_);
        write(context, "ChokeShake", detail);
        pendingChokeMotion_ = 0.f;
        nextChokeMotionLog_ = now + logIntervalMs;
    }
    if (!current) {
        pendingChokeMotion_ = 0.f;
        nextChokeMotionLog_ = 0;
    }
}
