#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/Enums.h>
#include <Glacier/ZMath.h>

#include "PlayerGrapple.h"

namespace {

// HITMAN3.exe 3.290.1.0 (Steam). These offsets are from the player movement selector and its concrete types.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr size_t ActiveMovementOffset = 0xAA0;
constexpr size_t FiberWireMovementOffset = 0xAE8;
constexpr size_t DragBodyMovementOffset = 0xB68;
constexpr size_t PostureFlagsOffset = 0xE28;
constexpr uint8_t CrouchPostureMask = 0x10;
constexpr size_t DragGripOffset = 0x131;
constexpr size_t TakeDownStateOffset = 0x8F90;
constexpr size_t ChokeInputOffset = 0x9094;
constexpr size_t SilentTakeDownModeOffset = 0x49;
constexpr size_t SilentTakeDownProgressOffset = 0x84;
constexpr uintptr_t DragBodyVtable = 0x1E34AD8;
constexpr uintptr_t TakeDownVtable = 0x1E353F0;
constexpr uintptr_t SilentTakeDownVtable = 0x1E3B488;
constexpr uintptr_t FiberWireVtable = 0x1E3BEA8;
constexpr uintptr_t ActorInterfaceVtable = 0x1D67ED0;
constexpr uintptr_t VrDragBodyVtable = 0x1E0AE08;
constexpr uintptr_t VrDragBodyCallback = 0x525FE0;
constexpr uintptr_t VrDragAnimationCallback = 0x529200;
constexpr size_t VrAnimationControllerOffset = 0xEC8;
constexpr size_t VrAnimationDelegatesOffset = 0x160;
constexpr uintptr_t LinkedGeometryVtable = 0x1F54848;
constexpr uintptr_t ReadWorldBonePoseRva = 0x11C4070;
constexpr uintptr_t LeftTrackedHandTransformRva = 0x3160010;
constexpr uintptr_t RightTrackedHandTransformRva = 0x3160090;
constexpr size_t TrackedHandTranslationOffset = 0x10;
constexpr size_t DragBodyDelegatesOffset = 0xA78;
constexpr size_t ActorLinkedGeometryOffset = 0xD0;
constexpr size_t ReadWorldBonePoseSlot = 0x300;
constexpr float BodyGripReach = 0.20f; // metres between the tracked controller and the head bone
constexpr size_t ContainerGripFlagsOffset = 0xE40;
constexpr size_t LidPullItemsOffset = 0xFC0;
constexpr uint32_t ContainerGripMask = 0x100;
constexpr uint32_t LidPullArmKeyword = 0xC1178C8A; // FNV-1a for VR_LID_PULL_ARM
constexpr uint64_t ArrayInlineFlag = uint64_t{1} << 62;

struct MovementHeader {
    uintptr_t vtable;
    std::byte beforeActive[4];
    uint8_t active;
    std::byte beforeOwner[0x2B];
    uintptr_t owner;
};

struct TakeDownPhase {
    ETakeDownState state;
    ETakeDownAnim animation;
};

struct ChokeInput {
    uint32_t presses;
    uint32_t required;
};

struct NativeArray {
    uintptr_t begin;
    uintptr_t end;
    uint64_t flags;
};

struct NativeItemRef {
    uintptr_t entity;
    uintptr_t item;
};

struct DelegateEntry {
    uintptr_t callback;
    uint64_t adjustment;
    uintptr_t dispatch;
    uintptr_t object;
};

enum class VrDragPhase : uint32_t {
    Idle,
    Yank,
    Dragging,
};

struct VrDragGrip {
    EHeroHand hand;
    uint32_t flags;
    VrDragPhase phase;
    uint32_t padding;
    uintptr_t bodyEntity;
    uintptr_t body;
};

static_assert(offsetof(MovementHeader, active) == 0xC && offsetof(MovementHeader, owner) == 0x38);
static_assert(sizeof(TakeDownPhase) == 8 && sizeof(ChokeInput) == 8);
static_assert(sizeof(NativeArray) == 0x18 && sizeof(NativeItemRef) == 0x10);
static_assert(sizeof(DelegateEntry) == 0x20 && offsetof(DelegateEntry, object) == 0x18);
static_assert(sizeof(VrDragGrip) == 0x20 && offsetof(VrDragGrip, phase) == 0x08 && offsetof(VrDragGrip, body) == 0x18);
static_assert(static_cast<int>(EHeroHand::Left) == 0 && static_cast<int>(EHeroHand::Right) == 1);
static_assert(sizeof(SMatrix43) == 0x30 && offsetof(SMatrix43, Trans) == 0x24);

std::atomic<uintptr_t> gameBase = 0;
std::atomic<bool> crouchLayoutVerified = false;
std::atomic<bool> vrDragLayoutVerified = false;
std::atomic<bool> vrDragAnimationLayoutVerified = false;
std::atomic<bool> vrDragReachLayoutVerified = false;
std::atomic<bool> dragBodyMovementLayoutVerified = false;
std::atomic<bool> fiberWireLayoutVerified = false;
std::atomic<bool> vrContainerGripLayoutVerified = false;

template<class T>
bool ReadMemory(uintptr_t base, size_t offset, T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (base < 0x10000 || base > std::numeric_limits<uintptr_t>::max() - offset - sizeof(T)) {
        return false;
    }
    const auto address = base + offset;
    if (address % alignof(T) != 0) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
        &value, sizeof(T), &bytesRead) && bytesRead == sizeof(T);
}

template<size_t Size>
bool MatchesBytes(uintptr_t base, size_t rva, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(base, rva, actual) && actual == expected;
}

bool IsActor(uintptr_t base, uintptr_t victim) {
    uintptr_t vtable = 0;
    return ReadMemory(victim, 0x2E8, vtable) && vtable == base + ActorInterfaceVtable;
}

std::string_view ReadActorBodyState(uintptr_t victim) {
    uint32_t deathState = 0;
    if (!ReadMemory(victim, 0x1188, deathState)) {
        return "unknown";
    }
    if (deathState == 3) {
        return "dead";
    }

    uintptr_t pacification = 0;
    uint32_t pacificationState = 0;
    if (ReadMemory(victim, 0x11B0, pacification) &&
        ReadMemory(pacification, 0x78, pacificationState) && pacificationState == 3) {
        return "unconscious";
    }
    return "unknown";
}

void ReadMovementBodyGrip(uintptr_t base, uintptr_t player, uintptr_t movement, PlayerGrappleState& result) {
    MovementHeader header{};
    uint8_t grip = 0;
    uintptr_t victim = 0;
    if (!ReadMemory(movement, 0, header) || header.vtable != base + DragBodyVtable ||
        header.owner != player || header.active != 1 || !ReadMemory(movement, DragGripOffset, grip) || grip != 1) {
        return;
    }
    result.dragging = true;
    if (ReadMemory(movement, 0x70, victim) && IsActor(base, victim)) {
        result.movementDraggedBody = victim;
        result.bodyState = ReadActorBodyState(victim);
    }
}

bool ReadOwnedFiberWireMovement(uintptr_t base, uintptr_t player, uintptr_t& movement, MovementHeader& header) {
    return base && fiberWireLayoutVerified.load(std::memory_order_relaxed) &&
        ReadMemory(player, FiberWireMovementOffset, movement) && ReadMemory(movement, 0, header) &&
        header.vtable == base + FiberWireVtable && header.owner == player;
}

std::optional<FiberWireMotion> ReadFiberWireMotion(uintptr_t base, uintptr_t player, uintptr_t activeMovement) {
    uintptr_t movement = 0;
    MovementHeader header{};
    if (!ReadOwnedFiberWireMovement(base, player, movement, header)) {
        return std::nullopt;
    }

    const bool active = movement == activeMovement && header.active == 1;
    std::array<uint8_t, 2> primingInput{};
    if (!active && (!ReadMemory(movement, 0x298, primingInput) || primingInput[0] != 1)) {
        return std::nullopt;
    }
    std::array<uintptr_t, 2> target{};
    if (!ReadMemory(movement, 0x48, target) || !target[0] || !IsActor(base, target[1]) ||
        ReadActorBodyState(target[1]) == "dead") {
        return std::nullopt;
    }

    if (active) {
        float progress = 0.f;
        if (ReadMemory(movement, 0x7C, progress) && std::isfinite(progress) && progress >= 0.f && progress < 1.f) {
            return FiberWireMotion{target[1], progress, 0, false};
        }
        return std::nullopt;
    }

    // The VR priming object is updated before it becomes the active movement.
    uint32_t stage = 0;
    if (!ReadMemory(movement, 0x320, stage) || stage < 1 || stage > 5) {
        return std::nullopt;
    }
    float progress = 1.f;
    if (stage < 5) {
        std::array<float, 2> timing{};
        if (!ReadMemory(movement, 0x314, timing) || !std::isfinite(timing[0]) || !std::isfinite(timing[1]) ||
            timing[0] < 0.f || timing[1] <= 0.f) {
            return std::nullopt;
        }
        progress = std::min(timing[0] / timing[1], 1.f);
    }
    return FiberWireMotion{target[1], progress, stage, primingInput[1] != 0 && stage >= 4};
}

bool VrDragBodyInReach(uintptr_t base, const VrDragGrip& grip) {
    const auto handTransformRva = grip.hand == EHeroHand::Left ? LeftTrackedHandTransformRva : RightTrackedHandTransformRva;
    SVector3 handPosition{};
    uintptr_t geometry = 0;
    uintptr_t vtable = 0;
    uintptr_t readWorldBonePose = 0;
    if (!ReadMemory(base, handTransformRva + TrackedHandTranslationOffset, handPosition) ||
        !ReadMemory(grip.body, ActorLinkedGeometryOffset, geometry) ||
        !ReadMemory(geometry, 0, vtable) || vtable != base + LinkedGeometryVtable ||
        !ReadMemory(vtable, ReadWorldBonePoseSlot, readWorldBonePose) || readWorldBonePose != base + ReadWorldBonePoseRva) {
        return false;
    }

    // The native yank update measures this same world-space head and tracked hand pair.
    using ReadBonePose = SMatrix43* (*)(uintptr_t, SMatrix43*, BoneId_Enum);
    alignas(16) SMatrix43 pose;
    if (reinterpret_cast<ReadBonePose>(readWorldBonePose)(geometry, &pose, BoneId_Enum::HEAD) != &pose) {
        return false;
    }
    const auto dx = handPosition.x - pose.Trans.x;
    const auto dy = handPosition.y - pose.Trans.y;
    const auto dz = handPosition.z - pose.Trans.z;
    const auto distanceSquared = dx * dx + dy * dy + dz * dz;
    return distanceSquared <= BodyGripReach * BodyGripReach;
}

void ReadVrDragBody(uintptr_t base, uintptr_t player, const PlayerGrappleState& previous, PlayerGrappleState& result) {
    constexpr size_t MaxDelegates = 128;
    std::array<uintptr_t, 2> held{};
    std::array<bool, 2> ambiguous{};
    const std::array previouslyHeld{previous.leftDraggedBody, previous.rightDraggedBody};
    const auto scan = [&](uintptr_t address, uintptr_t callback) {
        NativeArray delegates{};
        if (!ReadMemory(address, 0, delegates)) {
            return;
        }
        const bool inlined = (delegates.flags & ArrayInlineFlag) != 0;
        const auto begin = inlined ? address : delegates.begin;
        if (!inlined && (begin < 0x10000 || delegates.end < begin)) {
            return;
        }
        const auto bytes = inlined ? (delegates.flags & 0xFF) * sizeof(DelegateEntry) : delegates.end - begin;
        if (bytes % sizeof(DelegateEntry) != 0 || bytes / sizeof(DelegateEntry) > (inlined ? 1 : MaxDelegates)) {
            return;
        }
        for (uintptr_t offset = 0; offset < bytes; offset += sizeof(DelegateEntry)) {
            DelegateEntry delegate{};
            if (!ReadMemory(begin, offset, delegate) || delegate.callback != base + callback || delegate.adjustment != 0) {
                continue;
            }
            uintptr_t vtable = 0;
            uintptr_t owner = 0;
            VrDragGrip grip{};
            if (!ReadMemory(delegate.object, 0, vtable) || vtable != base + VrDragBodyVtable ||
                !ReadMemory(delegate.object, 0x20, owner) || owner != player ||
                !ReadMemory(delegate.object, 0x58, grip) || grip.phase > VrDragPhase::Dragging ||
                (grip.hand != EHeroHand::Left && grip.hand != EHeroHand::Right)) {
                continue;
            }
            result.vrDragValid = true;
            if (grip.phase == VrDragPhase::Idle || !grip.bodyEntity || !IsActor(base, grip.body)) {
                continue;
            }
            const auto hand = static_cast<size_t>(grip.hand);
            if (grip.phase == VrDragPhase::Yank && previouslyHeld[hand] != grip.body) {
                float closest = 0.f;
                if (!vrDragReachLayoutVerified.load(std::memory_order_relaxed) ||
                    !ReadMemory(delegate.object, 0x7C, closest) || !std::isfinite(closest) ||
                    closest < 0.f || closest > BodyGripReach || !VrDragBodyInReach(base, grip)) {
                    result.vrDragApproaching[hand] = grip.body;
                    continue;
                }
            }
            // Phase 2 is set only after the game's native accept call succeeds.
            ambiguous[hand] |= held[hand] != 0 && held[hand] != grip.body;
            held[hand] = grip.body;
        }
    };
    if (vrDragLayoutVerified.load(std::memory_order_relaxed)) {
        scan(player + DragBodyDelegatesOffset, VrDragBodyCallback);
    }
    uintptr_t animation = 0;
    if (vrDragAnimationLayoutVerified.load(std::memory_order_relaxed) &&
        ReadMemory(player, VrAnimationControllerOffset, animation) && animation >= 0x10000) {
        scan(animation + VrAnimationDelegatesOffset, VrDragAnimationCallback);
    }
    for (size_t hand = 0; hand < held.size(); ++hand) {
        if (ambiguous[hand]) {
            held[hand] = 0;
        } else if (held[hand] == result.vrDragApproaching[hand]) {
            result.vrDragApproaching[hand] = 0;
        }
    }
    result.leftDraggedBody = held[0];
    result.rightDraggedBody = held[1];
    if (held[0]) {
        result.leftDraggedBodyState = ReadActorBodyState(held[0]);
    }
    if (held[1]) {
        result.rightDraggedBodyState = ReadActorBodyState(held[1]);
    }
}

std::optional<bool> IsLidPullArm(uintptr_t base, uintptr_t item) {
    constexpr uintptr_t GetItemConfigRva = 0x702250;
    constexpr size_t DescriptorKeywordsOffset = 0x50 + 0xB8;
    uintptr_t vtable = 0;
    uintptr_t getConfig = 0;
    uintptr_t descriptor = 0;
    uint8_t initialized = 0;
    NativeArray keywords{};
    if (!ReadMemory(item, 0, vtable) || !ReadMemory(vtable, 0x88, getConfig) || getConfig != base + GetItemConfigRva ||
        !ReadMemory(item, 0x78, descriptor) || !ReadMemory(descriptor, 0x30, initialized) || initialized != 1 ||
        !ReadMemory(descriptor, DescriptorKeywordsOffset, keywords)) {
        return std::nullopt;
    }

    uintptr_t data = keywords.begin;
    size_t count = 0;
    if (keywords.flags & ArrayInlineFlag) {
        data = descriptor + DescriptorKeywordsOffset;
        count = keywords.flags & 0xFF;
        if (count > offsetof(NativeArray, flags) / sizeof(uint32_t)) {
            return std::nullopt;
        }
    } else {
        if (keywords.end < keywords.begin || (keywords.end - keywords.begin) % sizeof(uint32_t) != 0) {
            return std::nullopt;
        }
        count = (keywords.end - keywords.begin) / sizeof(uint32_t);
        if (count > 128) {
            return std::nullopt;
        }
    }
    for (size_t index = 0; index < count; ++index) {
        uint32_t keyword = 0;
        if (!ReadMemory(data, index * sizeof(keyword), keyword)) {
            return std::nullopt;
        }
        if (keyword == LidPullArmKeyword) {
            return true;
        }
    }
    return false;
}

void ReadVrContainerGrip(uintptr_t base, uintptr_t player, PlayerGrappleState& result) {
    std::array<uint32_t, 2> flags{};
    if (!vrContainerGripLayoutVerified.load(std::memory_order_relaxed) ||
        !ReadMemory(player, ContainerGripFlagsOffset, flags)) {
        return;
    }
    if (((flags[0] | flags[1]) & ContainerGripMask) == 0) {
        result.vrContainerGripValid = true;
        return;
    }

    std::array<NativeItemRef, 2> lidItems{};
    uintptr_t inventory = 0;
    if (!ReadMemory(player, LidPullItemsOffset, lidItems) || !ReadMemory(player, 0x60, inventory)) {
        return;
    }
    constexpr std::array<size_t, 2> handOffsets{0x28, 0x20};
    std::array<uintptr_t, 2> grip{};
    for (size_t index = 0; index < handOffsets.size(); ++index) {
        if ((flags[index] & ContainerGripMask) == 0) {
            continue;
        }
        uintptr_t slot = 0;
        NativeItemRef held{};
        if (!ReadMemory(inventory, handOffsets[index], slot) || !ReadMemory(slot, 0, held)) {
            return;
        }
        if (!held.entity || !held.item || (held.entity != lidItems[0].entity && held.entity != lidItems[1].entity)) {
            continue;
        }
        const auto lidArm = IsLidPullArm(base, held.item);
        if (!lidArm) {
            return;
        }
        if (*lidArm) {
            grip[index] = held.entity;
        }
    }
    result.vrContainerGripValid = true;
    result.leftContainerGrip = grip[0];
    result.rightContainerGrip = grip[1];
}

void ReadTakeDownPhase(uintptr_t movement, PlayerGrappleState& result) {
    TakeDownPhase phase{};
    if (!ReadMemory(movement, TakeDownStateOffset, phase)) {
        return;
    }
    result.chokeLoop = phase.state == ETakeDownState::eTD_ChokeLoop;
    if (phase.state == ETakeDownState::eTD_ChokeFinish) {
        switch (phase.animation) {
            case ETakeDownAnim::eChokeGroundEndPacify:
            case ETakeDownAnim::eChokeGroundFallBackEndPacify:
            case ETakeDownAnim::eChokeChairEndPacify:
                result.chokePacify = true;
                break;
            case ETakeDownAnim::eChokeGroundEndKill:
            case ETakeDownAnim::eChokeGroundFallBackEndKill:
            case ETakeDownAnim::eChokeChairEndKill:
                result.chokeKill = true;
                break;
            default:
                break;
        }
    }
    ChokeInput input{};
    if ((result.chokeLoop || phase.state == ETakeDownState::eTD_ChokeFinish) &&
        ReadMemory(movement, ChokeInputOffset, input) && input.required > 0 && input.presses <= input.required) {
        result.chokePresses = input.presses;
        result.chokeRequired = input.required;
    }
}

} // namespace

bool InitializePlayerGrapple() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!ReadMemory(base, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < sizeof(dos) || dos.e_lfanew > 0x1000 ||
        !ReadMemory(base, dos.e_lfanew, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.FileHeader.TimeDateStamp != GameTimestamp ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.SizeOfImage != GameImageSize || nt.OptionalHeader.CheckSum != GameChecksum) {
        return false;
    }

    // The native crouch duration and sound updater tests this player posture bit.
    constexpr auto testCrouchPosture = std::to_array<uint8_t>({ 0xF6, 0x85, 0x28, 0x0E, 0x00, 0x00, 0x10 });
    crouchLayoutVerified.store(MatchesBytes(base, 0x1D9537, testCrouchPosture), std::memory_order_release);

    constexpr auto selectMovement = std::to_array<uint8_t>({
        0x48, 0x89, 0x83, 0x98, 0x0A, 0x00, 0x00, 0x4C, 0x89, 0xB3, 0xA0, 0x0A, 0x00, 0x00,
    });
    constexpr auto enterChokeLoop = std::to_array<uint8_t>({
        0xC7, 0x83, 0x90, 0x8F, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
    });
    constexpr auto enterChokeFinish = std::to_array<uint8_t>({
        0xC7, 0x83, 0x90, 0x8F, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00,
    });
    constexpr auto acceptChokeInput = std::to_array<uint8_t>({
        0xFF, 0x83, 0x94, 0x90, 0x00, 0x00, 0x8B, 0x83, 0x94, 0x90, 0x00, 0x00, 0x3B, 0x83, 0x98, 0x90, 0x00, 0x00,
    });
    constexpr auto actorIsDead = std::to_array<uint8_t>({
        0x83, 0xB9, 0x88, 0x11, 0x00, 0x00, 0x03, 0x0F, 0x94, 0xC0, 0xC3,
    });
    constexpr auto actorIsPacified = std::to_array<uint8_t>({
        0x48, 0x8B, 0x81, 0xC8, 0x0E, 0x00, 0x00, 0x83, 0x78, 0x78, 0x03, 0x0F, 0x94, 0xC0, 0xC3,
    });
    constexpr auto grabBody = std::to_array<uint8_t>({ 0xC6, 0x83, 0x31, 0x01, 0x00, 0x00, 0x01 });
    constexpr auto releaseBody = std::to_array<uint8_t>({ 0xC6, 0x83, 0x31, 0x01, 0x00, 0x00, 0x00 });
    constexpr auto selectVrMotion = std::to_array<uint8_t>({ 0x80, 0x79, 0x49, 0x00 });
    constexpr auto writeVrProgress = std::to_array<uint8_t>({
        0xF3, 0x0F, 0x11, 0x93, 0x88, 0x00, 0x00, 0x00,
        0xF3, 0x0F, 0x11, 0x83, 0x84, 0x00, 0x00, 0x00,
    });
    if (!MatchesBytes(base, 0x2EB484, selectMovement) || !MatchesBytes(base, 0x667819, enterChokeLoop) ||
        !MatchesBytes(base, 0x66E334, enterChokeFinish) || !MatchesBytes(base, 0x667F2A, acceptChokeInput) ||
        !MatchesBytes(base, 0x12EB80, actorIsDead) || !MatchesBytes(base, 0x12EBA0, actorIsPacified) ||
        !MatchesBytes(base, 0x67B945, grabBody) || !MatchesBytes(base, 0x67C6AC, releaseBody) ||
        !MatchesBytes(base, 0x6D9FB3, selectVrMotion) || !MatchesBytes(base, 0x6DA23D, writeVrProgress)) {
        return false;
    }

    constexpr auto registerDragBodyDelegate = std::to_array<uint8_t>({
        0x48, 0x8D, 0x05, 0x89, 0x00, 0x00, 0x00, 0x48, 0x89, 0x45, 0xE0, 0x48, 0x8D,
        0x55, 0xE0, 0x0F, 0x28, 0x45, 0xE0, 0x48, 0x8D, 0x8B, 0x78, 0x0A, 0x00, 0x00,
    });
    constexpr auto enumerateDragBodyDelegates = std::to_array<uint8_t>({
        0x48, 0x0F, 0xBF, 0xC2, 0x48, 0xC1, 0xE0, 0x05, 0x0F, 0x10, 0x4C, 0x08, 0x10, 0x0F, 0x10, 0x04, 0x08,
    });
    constexpr auto readDragBodyHand = std::to_array<uint8_t>({
        0x8B, 0x57, 0x58, 0x48, 0x8B, 0x41, 0x60, 0x83, 0xFA, 0x01, 0x75, 0x06, 0x48, 0x8B, 0x40, 0x20,
    });
    constexpr auto readDragBodyTarget = std::to_array<uint8_t>({
        0x48, 0x8B, 0x02, 0x48, 0x8B, 0xF9, 0x48, 0x89, 0x41, 0x68, 0x41, 0x8B, 0xD8, 0x48, 0x8B, 0x42,
        0x08, 0x33, 0xD2, 0x48, 0x89, 0x41, 0x70,
    });
    constexpr auto approachVrDrag = std::to_array<uint8_t>({ 0xC7, 0x47, 0x60, 0x01, 0x00, 0x00, 0x00 });
    constexpr auto acceptVrDrag = std::to_array<uint8_t>({
        0xE8, 0x44, 0x03, 0x00, 0x00, 0x84, 0xC0, 0x0F, 0x84, 0x02, 0x02, 0x00, 0x00,
    });
    constexpr auto enterVrDragging = std::to_array<uint8_t>({ 0xC7, 0x46, 0x60, 0x02, 0x00, 0x00, 0x00 });
    constexpr auto finishVrDrag = std::to_array<uint8_t>({ 0x89, 0x7B, 0x60, 0x48, 0x8B, 0x5C });
    constexpr auto readTrackedHandPositions = std::to_array<uint8_t>({
        0x48, 0x8D, 0x05, 0x19, 0x7C, 0xC3, 0x02, 0xEB, 0x19, 0x48, 0x8D, 0x05, 0x90, 0x7C, 0xC3, 0x02, 0xEB, 0x10,
    });
    constexpr auto readTrackedHandTranslation = std::to_array<uint8_t>({
        0x0F, 0x10, 0x00, 0x48, 0x8D, 0x54, 0x24, 0x20, 0x0F, 0x10, 0x48, 0x10,
    });
    constexpr auto readVictimHeadPose = std::to_array<uint8_t>({
        0x48, 0x8B, 0x43, 0x70, 0x48, 0x8D, 0x54, 0x24, 0x20, 0x41, 0xB8, 0x07, 0x00, 0x00, 0x00, 0x48,
        0x8B, 0x88, 0xD0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0x00, 0x03, 0x00, 0x00,
    });
    const bool vrDragStateVerified = MatchesBytes(base, 0x526107, readDragBodyHand) &&
        MatchesBytes(base, 0x52793A, readDragBodyTarget) && MatchesBytes(base, 0x527984, approachVrDrag) &&
        MatchesBytes(base, 0x5263F7, acceptVrDrag) && MatchesBytes(base, 0x5265F2, enterVrDragging) &&
        MatchesBytes(base, 0x52856A, finishVrDrag);
    vrDragLayoutVerified.store(vrDragStateVerified && MatchesBytes(base, 0x525F50, registerDragBodyDelegate) &&
        MatchesBytes(base, 0x3056B2, enumerateDragBodyDelegates), std::memory_order_relaxed);
    constexpr auto registerDragAnimation = std::to_array<uint8_t>({
        0x4C, 0x8B, 0x82, 0xC8, 0x0E, 0x00, 0x00, 0x48, 0x8D, 0x05, 0x7E, 0x17, 0x00, 0x00,
        0x89, 0x5C, 0x24, 0x28, 0x49, 0x81, 0xC0, 0x60, 0x01, 0x00, 0x00,
    });
    constexpr auto storeDragAnimationOwner = std::to_array<uint8_t>({
        0x49, 0x8B, 0x58, 0x10, 0x4C, 0x8B, 0xDB, 0x48, 0x89, 0x7C, 0x24, 0x48, 0x49, 0xC1, 0xEB, 0x3E,
    });
    vrDragAnimationLayoutVerified.store(vrDragStateVerified && MatchesBytes(base, 0x527A74, registerDragAnimation) &&
        MatchesBytes(base, 0x527AAB, storeDragAnimationOwner), std::memory_order_relaxed);
    constexpr auto trackClosestDragDistance = std::to_array<uint8_t>({
        0xF3, 0x0F, 0x10, 0x4B, 0x7C, 0x0F, 0x2F, 0xC8, 0x72, 0x03, 0x0F, 0x28, 0xC8,
        0xF3, 0x0F, 0x5C, 0xC1, 0xF3, 0x0F, 0x11, 0x4B, 0x7C,
    });
    vrDragReachLayoutVerified.store(MatchesBytes(base, 0x5283E0, readTrackedHandPositions) &&
        MatchesBytes(base, 0x528402, readTrackedHandTranslation) && MatchesBytes(base, 0x528422, readVictimHeadPose) &&
        MatchesBytes(base, 0x528471, trackClosestDragDistance), std::memory_order_relaxed);
    constexpr auto storeDragMovement = std::to_array<uint8_t>({0x48, 0x89, 0xBB, 0x68, 0x0B, 0x00, 0x00});
    dragBodyMovementLayoutVerified.store(MatchesBytes(base, 0x2E9F95, storeDragMovement), std::memory_order_relaxed);

    constexpr auto constructFiberWire = std::to_array<uint8_t>({
        0x48, 0x89, 0x47, 0x38, 0x48, 0x8D, 0x05, 0xA3, 0x30, 0xB5, 0x01, 0x48, 0x89, 0x77, 0x30, 0x48, 0x89, 0x07,
    });
    constexpr auto storeFiberWire = std::to_array<uint8_t>({0x48, 0x89, 0xBB, 0xE8, 0x0A, 0x00, 0x00});
    constexpr auto storeFiberWireTarget = std::to_array<uint8_t>({
        0x48, 0x8B, 0x08, 0x48, 0x89, 0x4F, 0x48, 0x48, 0x8B, 0x40, 0x08, 0x48, 0x89, 0x47, 0x50,
    });
    constexpr auto setFiberWirePriming = std::to_array<uint8_t>({0x40, 0x88, 0xB9, 0x98, 0x02, 0x00, 0x00});
    constexpr auto setFiberWireContact = std::to_array<uint8_t>({0x88, 0x9F, 0x99, 0x02, 0x00, 0x00});
    constexpr auto startFiberWirePriming = std::to_array<uint8_t>({
        0x48, 0xC7, 0x83, 0x20, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xCB, 0x89, 0xBB,
        0x14, 0x03, 0x00, 0x00, 0xC7, 0x83, 0x18, 0x03, 0x00, 0x00, 0xCD, 0xCC, 0x4C, 0x3D,
    });
    constexpr auto storeFiberWirePrimingElapsed = std::to_array<uint8_t>({0xF3, 0x0F, 0x11, 0x93, 0x14, 0x03, 0x00, 0x00});
    constexpr auto attachFiberWireSupportHand = std::to_array<uint8_t>({0xC7, 0x83, 0x20, 0x03, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00});
    constexpr auto advanceFiberWire = std::to_array<uint8_t>({
        0xF3, 0x0F, 0x59, 0xB3, 0x80, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x58, 0x73, 0x7C, 0xF3, 0x0F, 0x11, 0x73, 0x7C,
    });
    constexpr auto activateFiberWire = std::to_array<uint8_t>({0xC6, 0x43, 0x0C, 0x01});
    fiberWireLayoutVerified.store(MatchesBytes(base, 0x2E8DFA, constructFiberWire) &&
        MatchesBytes(base, 0x2E8F48, storeFiberWire) && MatchesBytes(base, 0x6C5EDB, storeFiberWireTarget) &&
        MatchesBytes(base, 0x6C910D, setFiberWirePriming) && MatchesBytes(base, 0x6C6B74, setFiberWireContact) &&
        MatchesBytes(base, 0x6C93F7, startFiberWirePriming) && MatchesBytes(base, 0x6C96DD, storeFiberWirePrimingElapsed) &&
        MatchesBytes(base, 0x6C9743, attachFiberWireSupportHand) &&
        MatchesBytes(base, 0x6C780A, advanceFiberWire) && MatchesBytes(base, 0x6C7647, activateFiberWire),
        std::memory_order_relaxed);

    constexpr auto readGripHand = std::to_array<uint8_t>({
        0x48, 0x8B, 0x50, 0x60, 0x83, 0xFE, 0x01, 0x75, 0x06, 0x48, 0x8B, 0x52, 0x20, 0xEB, 0x04, 0x48, 0x8B, 0x52, 0x28,
    });
    constexpr auto checkLidPullItems = std::to_array<uint8_t>({
        0x48, 0x05, 0xC0, 0x0F, 0x00, 0x00, 0x48, 0x8D, 0x48, 0x20, 0x48, 0x3B, 0xC1, 0x74, 0x36, 0x48, 0x8B,
        0x13, 0x0F, 0x1F, 0x00, 0x48, 0x39, 0x10, 0x74, 0x0B,
    });
    constexpr auto setLeftGrip = std::to_array<uint8_t>({ 0x81, 0x88, 0x40, 0x0E, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00 });
    constexpr auto setRightGrip = std::to_array<uint8_t>({ 0x81, 0x88, 0x44, 0x0E, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00 });
    constexpr auto clearLeftGrip = std::to_array<uint8_t>({ 0x81, 0xA0, 0x40, 0x0E, 0x00, 0x00, 0xFF, 0xFE, 0xFF, 0xFF });
    constexpr auto clearRightGrip = std::to_array<uint8_t>({ 0x81, 0xA0, 0x44, 0x0E, 0x00, 0x00, 0xFF, 0xFE, 0xFF, 0xFF });
    constexpr auto readItemDescriptor = std::to_array<uint8_t>({ 0x48, 0x8B, 0x59, 0x78, 0x80, 0x7B, 0x30, 0x00 });
    constexpr auto readItemConfig = std::to_array<uint8_t>({ 0x48, 0x8D, 0x43, 0x50 });
    constexpr auto readItemKeywords = std::to_array<uint8_t>({
        0x4D, 0x8B, 0x98, 0xC8, 0x00, 0x00, 0x00, 0x4D, 0x8D, 0x90, 0xB8, 0x00, 0x00, 0x00,
    });
    constexpr auto lidPullArm = std::to_array<uint8_t>({
        'V', 'R', '_', 'L', 'I', 'D', '_', 'P', 'U', 'L', 'L', '_', 'A', 'R', 'M', 0,
    });
    vrContainerGripLayoutVerified.store(MatchesBytes(base, 0x344388, readGripHand) &&
        MatchesBytes(base, 0x34429B, checkLidPullItems) && MatchesBytes(base, 0x345770, setLeftGrip) &&
        MatchesBytes(base, 0x345730, setRightGrip) && MatchesBytes(base, 0x345515, clearLeftGrip) &&
        MatchesBytes(base, 0x34558B, clearRightGrip) && MatchesBytes(base, 0x702256, readItemDescriptor) &&
        MatchesBytes(base, 0x702279, readItemConfig) && MatchesBytes(base, 0xDDC846, readItemKeywords) &&
        MatchesBytes(base, 0x1EEFD50, lidPullArm), std::memory_order_relaxed);

    gameBase.store(base, std::memory_order_release);
    return true;
}

PlayerGrappleState ReadPlayerGrapple(const ZHitman5* player, const PlayerGrappleState& previous) {
    const auto base = gameBase.load(std::memory_order_acquire);
    const auto playerAddress = reinterpret_cast<uintptr_t>(player);
    uintptr_t movement = 0;
    if (!base || !ReadMemory(playerAddress, ActiveMovementOffset, movement)) {
        return {};
    }

    PlayerGrappleState result;
    result.valid = true;
    ReadVrDragBody(base, playerAddress, previous, result);
    ReadVrContainerGrip(base, playerAddress, result);
    result.fiberWireMotion = ReadFiberWireMotion(base, playerAddress, movement);
    uintptr_t dragMovement = 0;
    if (dragBodyMovementLayoutVerified.load(std::memory_order_relaxed) &&
        ReadMemory(playerAddress, DragBodyMovementOffset, dragMovement) && dragMovement != movement) {
        ReadMovementBodyGrip(base, playerAddress, dragMovement, result);
    }
    if (!movement) {
        return result;
    }

    MovementHeader header{};
    if (!ReadMemory(movement, 0, header) || header.vtable < base || header.vtable >= base + GameImageSize) {
        return result;
    }
    if (header.owner != playerAddress || header.active != 1) {
        return result;
    }

    switch (header.vtable - base) {
        case DragBodyVtable:
            ReadMovementBodyGrip(base, playerAddress, movement, result);
            break;
        case TakeDownVtable:
            result.takedown = true;
            ReadTakeDownPhase(movement, result);
            break;
        case SilentTakeDownVtable: {
            result.silentTakedown = true;
            uint8_t mode = 0;
            ChokeMotionProgress progress{};
            if (ReadMemory(movement, SilentTakeDownModeOffset, mode) && mode == 0 &&
                ReadMemory(movement, SilentTakeDownProgressOffset, progress) &&
                std::isfinite(progress.actual) && std::isfinite(progress.timed) &&
                progress.actual >= 0.f && progress.actual <= 1.f &&
                progress.timed >= 0.f && progress.timed <= 1.f) {
                result.chokeMotion = progress;
            }
            break;
        }
        default:
            break;
    }
    return result;
}

bool HasVrFiberWireGrip(const ZHitman5* player) {
    const auto base = gameBase.load(std::memory_order_acquire);
    uintptr_t movement = 0;
    MovementHeader header{};
    uint8_t priming = 0;
    uint32_t stage = 0;
    return ReadOwnedFiberWireMovement(base, reinterpret_cast<uintptr_t>(player), movement, header) &&
        ReadMemory(movement, 0x298, priming) && priming == 1 && ReadMemory(movement, 0x320, stage) &&
        stage >= 4 && stage <= 7;
}

std::optional<bool> ReadPlayerCrouching(const ZHitman5* player) {
    uint8_t flags = 0;
    if (!crouchLayoutVerified.load(std::memory_order_acquire) ||
        !ReadMemory(reinterpret_cast<uintptr_t>(player), PostureFlagsOffset, flags)) {
        return {};
    }
    return (flags & CrouchPostureMask) != 0;
}

